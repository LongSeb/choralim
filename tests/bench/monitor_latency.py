#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Offline monitor latency estimator and quiet transient probe generator.

Estimates end-to-end delay from a bounded (<= 30 s) stereo 16/24-bit signed PCM
WAV containing a direct reference and simultaneous monitor return on the same
recorder clock. Uses only the Python standard library and no live audio I/O.
"""

from __future__ import annotations

import argparse
import json
import math
import operator
import sys
import wave
from array import array
from pathlib import Path

REPORT_FORMAT, REPORT_VERSION = "choralim-monitor-latency-report", 1
ACCEPT_TIGHT_MS, ACCEPT_STANDARD_MS = 2.5, 5.0
DEFAULT_MAX_DELAY_MS, MAX_DURATION_SEC, MAX_PROBE_PEAK_DBFS = 100.0, 30.0, -6.0
_SUMPROD = getattr(math, "sumprod", None)


def _dot(a: list[float], b: list[float]) -> float:
    return _SUMPROD(a, b) if _SUMPROD is not None else sum(map(operator.mul, a, b))


class InvalidInput(ValueError):
    """Raised on invalid WAV format, bounds, or CLI arguments."""


def read_stereo_pcm_wav(path: Path) -> tuple[int, list[float], list[float], dict[str, object]]:
    """Read a bounded 16/24-bit signed PCM stereo WAV via wave."""
    try:
        with wave.open(str(path), "rb") as wav:
            ch, width, rate, frames, comp, _ = wav.getparams()
            if comp != "NONE" or ch != 2 or width not in (2, 3):
                raise InvalidInput(
                    f"Expected uncompressed stereo 16/24-bit PCM WAV, got {ch}ch {width * 8}-bit ({comp})."
                )
            if not (8000 <= rate <= 192000) or frames <= 0 or frames > int(rate * MAX_DURATION_SEC):
                raise InvalidInput(f"WAV must be 8-192 kHz and 0 < duration <= {MAX_DURATION_SEC:g} s.")
            raw = wav.readframes(frames)
    except (OSError, wave.Error, EOFError) as exc:
        raise InvalidInput(f"Cannot read WAV '{path}': {exc}") from exc
    if len(raw) != frames * ch * width:
        raise InvalidInput(f"Truncated PCM data in '{path}'.")
    if width == 2:
        pcm = array("h")
        pcm.frombytes(raw)
        if sys.byteorder != "little":
            pcm.byteswap()
        inter = [v / 32768.0 for v in pcm]
    else:
        inter = [
            int.from_bytes(raw[i : i + 3], "little", signed=True) / 8388608.0 for i in range(0, len(raw), 3)
        ]
    meta = {
        "path": str(path),
        "sampleRateHz": rate,
        "bitDepth": width * 8,
        "frames": frames,
        "durationSec": round(frames / rate, 4),
    }
    return rate, inter[0::2], inter[1::2], meta


def write_pcm_wav(path: Path, rate: int, channels: list[list[float]], bit_depth: int = 16) -> None:
    """Write normalized samples to a 16-bit or 24-bit signed PCM WAV."""
    if (
        bit_depth not in (16, 24)
        or len(channels) not in (1, 2)
        or any(len(c) != len(channels[0]) for c in channels)
    ):
        raise InvalidInput("Supported output: 1-2 equal-length channels, 16-bit or 24-bit PCM.")
    path.parent.mkdir(parents=True, exist_ok=True)
    frames, width, lim = len(channels[0]), bit_depth // 8, (1 << (bit_depth - 1)) - 1
    quant = (
        max(-lim - 1, min(lim, round(max(-1.0, min(1.0, c[i])) * lim)))
        for i in range(frames)
        for c in channels
    )
    if width == 2:
        pcm = array("h", quant)
        if sys.byteorder != "little":
            pcm.byteswap()
        raw = pcm.tobytes()
    else:
        raw = b"".join(q.to_bytes(3, "little", signed=True) for q in quant)
    with wave.open(str(path), "wb") as wav:
        wav.setparams((len(channels), width, rate, 0, "NONE", ""))
        wav.writeframes(raw)


def generate_probe_burst(
    rate: int = 48000,
    probe_ms: float = 6.0,
    peak_dbfs: float = -24.0,
    f_start_hz: float = 400.0,
    f_end_hz: float = 4800.0,
) -> list[float]:
    """Generate one quiet band-limited Tukey-windowed log-chirp transient."""
    if (
        peak_dbfs > MAX_PROBE_PEAK_DBFS
        or probe_ms <= 0.0
        or not (20.0 <= f_start_hz < f_end_hz < rate * 0.45)
    ):
        raise InvalidInput(f"Invalid probe parameters (peak_dbfs must be <= {MAX_PROBE_PEAK_DBFS}).")
    n = max(16, round(probe_ms * rate / 1000.0))
    dur, amp, ratio, taper = n / rate, 10.0 ** (peak_dbfs / 20.0), f_end_hz / f_start_hz, max(2, n // 6)
    k_phase = math.tau * f_start_hz * dur / math.log(ratio)
    return [
        amp
        * (
            0.5 * (1.0 - math.cos(math.pi * min(i, n - 1 - i) / taper))
            if min(i, n - 1 - i) < taper
            else 1.0
        )
        * math.sin(k_phase * (ratio ** ((i / rate) / dur) - 1.0))
        for i in range(n)
    ]


def generate_probe_train(
    rate: int = 48000,
    probes: int = 10,
    interval_ms: float = 250.0,
    probe_ms: float = 6.0,
    lead_in_ms: float = 150.0,
    tail_ms: float = 200.0,
    peak_dbfs: float = -24.0,
) -> tuple[list[float], list[int]]:
    """Generate a bounded quiet periodic probe train."""
    if probes < 1 or interval_ms <= probe_ms + 40.0:
        raise InvalidInput("Invalid probe count or interval.")
    burst = generate_probe_burst(rate, probe_ms, peak_dbfs)
    lead_n, step_n, tail_n = (
        round(lead_in_ms * rate / 1000.0),
        round(interval_ms * rate / 1000.0),
        round(tail_ms * rate / 1000.0),
    )
    total = lead_n + (probes - 1) * step_n + len(burst) + tail_n
    if total > int(rate * MAX_DURATION_SEC):
        raise InvalidInput(f"Generated probe exceeds {MAX_DURATION_SEC:g} s limit.")
    out, starts = [0.0] * total, [lead_n + i * step_n for i in range(probes)]
    for s in starts:
        out[s : s + len(burst)] = burst
    return out, starts


def percentile(values: list[float], p: float) -> float | None:
    if not values:
        return None
    s = sorted(values)
    rank = (p / 100.0) * (len(s) - 1)
    lo = int(rank)
    return s[lo] + (s[min(lo + 1, len(s) - 1)] - s[lo]) * (rank - lo)


def detect_probes(ref: list[float], rate: int, max_window_ms: float = 20.0) -> list[tuple[int, int]]:
    """Locate transient probe windows on the reference channel."""
    win = max(16, round(0.002 * rate))
    if len(ref) < win:
        return []
    rms = [
        math.sqrt(_dot(ref[i : i + win], ref[i : i + win]) / win) for i in range(0, len(ref) - win + 1, win)
    ]
    peak_rms = max(rms, default=0.0)
    if peak_rms < 1e-4:
        return []
    thresh, merge_blocks = max(1e-4, peak_rms * 0.20), max(1, round(0.040 / 0.002))
    regions: list[tuple[int, int]] = []
    for idx, val in enumerate(rms):
        if val >= thresh:
            if regions and idx - regions[-1][1] <= merge_blocks:
                regions[-1] = (regions[-1][0], idx)
            else:
                regions.append((idx, idx))
    max_len = max(win, round(max_window_ms * rate / 1000.0))
    events: list[tuple[int, int]] = []
    for b0, b1 in regions:
        s0, e0 = b0 * win, min(len(ref), (b1 + 1) * win)
        ev_peak = max((abs(v) for v in ref[s0:e0]), default=0.0)
        active = [i for i in range(s0, e0) if abs(ref[i]) >= ev_peak * 0.05]
        if active and min(len(ref), active[0] + max_len, active[-1] + 1) - active[0] >= 8:
            events.append((active[0], min(len(ref), active[0] + max_len, active[-1] + 1)))
    return events


def _is_duplicated_stereo(ref: list[float], ret: list[float]) -> bool:
    """Detect duplicated L=R channels (exact or scaled/inverted zero-lag copy)."""
    if ref == ret:
        return True
    n = len(ref)
    mx, my = sum(ref) / n, sum(ret) / n
    x_zm, y_zm = [v - mx for v in ref], [v - my for v in ret]
    ex, ey = _dot(x_zm, x_zm), _dot(y_zm, y_zm)
    return ex > 1e-12 and ey > 1e-12 and abs(_dot(x_zm, y_zm)) / math.sqrt(ex * ey) >= 0.995


def _correlate_probe(
    ref_win: list[float], ret_slice: list[float], lag_lo: int, rate: int
) -> tuple[float, float, int] | None:
    """Normalized cross-correlation with parabolic peak refinement and zero-run check."""
    m, l = len(ref_win), len(ret_slice)
    mx = sum(ref_win) / m
    x_zm = [v - mx for v in ref_win]
    ex = _dot(x_zm, x_zm)
    if ex <= 1e-18 or l < m:
        return None
    my = sum(ret_slice) / l
    y_c = [v - my for v in ret_slice]
    ps, ps2 = [0.0] * (l + 1), [0.0] * (l + 1)
    acc = acc2 = 0.0
    for i, v in enumerate(y_c):
        acc += v
        acc2 += v * v
        ps[i + 1], ps2[i + 1] = acc, acc2
    inv_m, floor_var, n_lags = 1.0 / m, max(1e-10, ex * 1e-6), l - m + 1
    corrs, best_i, best_abs = [0.0] * n_lags, -1, -1.0
    for i in range(n_lags):
        sy = ps[i + m] - ps[i]
        var_y = (ps2[i + m] - ps2[i]) - sy * sy * inv_m
        if var_y >= floor_var:
            r = max(-1.0, min(1.0, _dot(x_zm, y_c[i : i + m]) / math.sqrt(ex * var_y)))
            corrs[i] = r
            if abs(r) > best_abs:
                best_abs, best_i = abs(r), i
    if best_i < 0:
        return None
    best_r, delay_s, sign = corrs[best_i], float(lag_lo + best_i), (-1.0 if corrs[best_i] < 0.0 else 1.0)
    if 0 < best_i < n_lags - 1:
        ym, y0, yp = sign * corrs[best_i - 1], sign * corrs[best_i], sign * corrs[best_i + 1]
        if ym - 2.0 * y0 + yp < -1e-12:
            delay_s += max(-0.5, min(0.5, 0.5 * (ym - yp) / (ym - 2.0 * y0 + yp)))
    margin, max_run, cur = max(4, round(0.0005 * rate)), 0, 0
    for v in ret_slice[best_i + margin : best_i + m - margin] if m > 2 * margin + 16 else ():
        cur = cur + 1 if abs(v) <= 1e-5 else 0
        max_run = max(max_run, cur)
    return delay_s, best_r, max_run


def measure_arrays(
    rate: int,
    ref: list[float],
    ret: list[float],
    *,
    min_delay_ms: float = -5.0,
    max_delay_ms: float = DEFAULT_MAX_DELAY_MS,
    min_correlation: float = 0.45,
    expected_probes: int | None = None,
    probe_interval_ms: float | None = None,
    min_probes: int = 3,
    accept_ms: float = ACCEPT_STANDARD_MS,
    ref_channel: str = "left",
    file_meta: dict[str, object] | None = None,
) -> dict[str, object]:
    """Measure per-probe latency, flags, median/p95, and 2.5/5 ms acceptance."""
    if (
        len(ref) != len(ret)
        or not ref
        or min_delay_ms >= max_delay_ms
        or not (0.05 <= min_correlation <= 0.99)
        or accept_ms <= 0.0
        or (expected_probes is not None and expected_probes < 1)
    ):
        raise InvalidInput("Invalid measurement inputs or thresholds.")
    duplicated, events = _is_duplicated_stereo(ref, ret), detect_probes(ref, rate)
    min_lag, max_lag, zero_limit = (
        math.floor(min_delay_ms * rate / 1000.0),
        math.ceil(max_delay_ms * rate / 1000.0),
        max(16, round(0.001 * rate)),
    )
    probes, delays, corrs = [], [], []
    counts = {
        "detected": len(events),
        "valid": 0,
        "poorCorrelation": 0,
        "missingReturn": 0,
        "dropout": 0,
        "negativeDelay": 0,
        "inverted": 0,
    }
    for idx, (s, e) in enumerate(events, start=1):
        m = e - s
        lag_lo, lag_hi = max(min_lag, -s), min(max_lag, len(ret) - s - m)
        item: dict[str, object] = {"index": idx, "refStartMs": round(s * 1000.0 / rate, 3)}
        res = (
            None
            if lag_hi < lag_lo
            else _correlate_probe(ref[s:e], ret[s + lag_lo : s + lag_hi + m], lag_lo, rate)
        )
        if res is None:
            counts["missingReturn"] += 1
            item["status"] = "missing_return"
        else:
            delay_s, best_r, zero_run = res
            delay_ms = delay_s * 1000.0 / rate
            item.update(delayMs=round(delay_ms, 4), correlation=round(best_r, 4), inverted=best_r < 0.0)
            status = (
                "poor_correlation"
                if abs(best_r) < min_correlation
                else (
                    "dropout"
                    if zero_run >= zero_limit
                    else ("negative_delay" if delay_ms < -0.25 else "ok")
                )
            )
            item["status"] = status
            if status == "ok":
                counts["valid"] += 1
                counts["inverted"] += int(best_r < 0.0)
                delays.append(max(0.0, delay_ms))
                corrs.append(abs(best_r))
            else:
                counts[
                    {
                        "poor_correlation": "poorCorrelation",
                        "dropout": "dropout",
                        "negative_delay": "negativeDelay",
                    }[status]
                ] += 1
        probes.append(item)

    starts_ms = [s * 1000.0 / rate for s, _ in events]
    gaps = [starts_ms[i + 1] - starts_ms[i] for i in range(len(starts_ms) - 1)]
    base = probe_interval_ms
    if (
        base is None
        and len(gaps) >= 3
        and min(gaps) >= 50.0
        and sum(1 for g in gaps if abs(g - min(gaps)) <= max(min(gaps) * 0.10, 10.0)) >= 2
    ):
        base = min(gaps)
    cadence_missing = sum(max(1, round(g / base) - 1) for g in gaps if base and g >= 1.65 * base)
    counts["missingProbes"] = max(
        cadence_missing, max(0, expected_probes - len(events)) if expected_probes is not None else 0
    )
    required = expected_probes if expected_probes is not None else min_probes
    issues = [
        msg
        for cond, msg in (
            (
                duplicated,
                "Duplicated L=R channels detected (false 0 ms loopback; e.g. unrouted probe WAV).",
            ),
            (counts["detected"] == 0, "No reference probes detected."),
            (
                counts["valid"] < required,
                f"Only {counts['valid']} valid probe(s); need at least {required}.",
            ),
            (
                counts["poorCorrelation"] > 0,
                f"{counts['poorCorrelation']} probe(s) had poor correlation (< {min_correlation:.2f}).",
            ),
            (counts["missingReturn"] > 0, f"{counts['missingReturn']} probe(s) missing on return channel."),
            (counts["dropout"] > 0, f"{counts['dropout']} probe(s) had return zero-run dropouts."),
            (counts["missingProbes"] > 0, f"{counts['missingProbes']} probe(s) missing from capture."),
            (
                counts["negativeDelay"] > 0,
                f"{counts['negativeDelay']} probe(s) had negative delay (channels may be swapped).",
            ),
        )
        if cond
    ]
    med, p95, reliable = percentile(delays, 50.0), percentile(delays, 95.0), not issues

    def ok_for(lim):
        return bool(reliable and med is not None and p95 is not None and med <= lim and p95 <= lim)

    polarity = (
        "unknown"
        if not counts["valid"]
        else (
            "inverted"
            if counts["inverted"] == counts["valid"]
            else ("normal" if counts["inverted"] == 0 else "mixed")
        )
    )
    return {
        "format": REPORT_FORMAT,
        "version": REPORT_VERSION,
        "refChannel": ref_channel,
        "counts": counts,
        "file": file_meta
        or {"sampleRateHz": rate, "frames": len(ref), "durationSec": round(len(ref) / rate, 4)},
        "summary": {
            "polarity": polarity,
            "duplicatedChannels": duplicated,
            "medianMs": round(med, 4) if med is not None else None,
            "p95Ms": round(p95, 4) if p95 is not None else None,
            "minAbsCorrelation": round(min(corrs), 4) if corrs else None,
        },
        "acceptance": {
            "reliable": reliable,
            "pass2_5ms": ok_for(ACCEPT_TIGHT_MS),
            "pass5_0ms": ok_for(ACCEPT_STANDARD_MS),
            "passed": ok_for(accept_ms),
            "acceptMs": accept_ms,
            "issues": issues,
        },
        "probes": probes,
    }


def measure_wav(wav_path: Path, *, ref_channel: str = "left", **kwargs: object) -> dict[str, object]:
    if ref_channel not in ("left", "right"):
        raise InvalidInput("ref_channel must be 'left' or 'right'.")
    rate, left, right, meta = read_stereo_pcm_wav(wav_path)
    return measure_arrays(
        rate,
        *((left, right) if ref_channel == "left" else (right, left)),
        ref_channel=ref_channel,
        file_meta=meta,
        **kwargs,
    )


def format_report(report: dict[str, object]) -> str:
    s, c, a, f = report["summary"], report["counts"], report["acceptance"], report["file"]
    lines = [
        f"File: {f.get('path', '<memory>')} ({f['sampleRateHz']} Hz, {f['durationSec']} s) | ref={report['refChannel']} polarity={s['polarity']}",
        f"Probes: {c['valid']}/{c['detected']} valid (poor-corr={c['poorCorrelation']}, missing-ret={c['missingReturn']}, dropout={c['dropout']}, missing-ref={c['missingProbes']})",
        f"Delay: median={s['medianMs']} ms  p95={s['p95Ms']} ms  min|r|={s['minAbsCorrelation']}"
        if s["medianMs"] is not None
        else "Delay: n/a",
        f"Acceptance: 2.5ms={'PASS' if a['pass2_5ms'] else 'FAIL'}  5.0ms={'PASS' if a['pass5_0ms'] else 'FAIL'}  reliable={'YES' if a['reliable'] else 'NO'}",
    ]
    return "\n".join(lines + [f"Issue: {msg}" for msg in a["issues"]])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Offline stereo PCM monitor latency estimator.")
    sub = parser.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("generate", help="Generate a quiet known transient probe WAV.")
    for name, kw in (
        ("--out", {"type": Path, "required": True}),
        ("--sample-rate", {"type": int, "default": 48000}),
        ("--probes", {"type": int, "default": 10}),
        ("--interval-ms", {"type": float, "default": 250.0}),
        ("--peak-dbfs", {"type": float, "default": -24.0}),
        ("--channels", {"type": int, "choices": (1, 2), "default": 2}),
        ("--bit-depth", {"type": int, "choices": (16, 24), "default": 16}),
    ):
        g.add_argument(name, **kw)
    m = sub.add_parser("measure", help="Measure delay from a stereo 16/24-bit PCM WAV.")
    m.add_argument("wav", type=Path)
    for name, kw in (
        ("--ref-channel", {"choices": ("left", "right"), "default": "left"}),
        ("--max-delay-ms", {"type": float, "default": DEFAULT_MAX_DELAY_MS}),
        ("--min-correlation", {"type": float, "default": 0.45}),
        ("--expected-probes", {"type": int, "default": None}),
        ("--probe-interval-ms", {"type": float, "default": None}),
        ("--accept-ms", {"type": float, "default": ACCEPT_STANDARD_MS}),
        ("--json-out", {"type": Path, "default": None}),
    ):
        m.add_argument(name, **kw)
    args = parser.parse_args(argv)
    try:
        if args.cmd == "generate":
            sig, starts = generate_probe_train(
                args.sample_rate, args.probes, args.interval_ms, peak_dbfs=args.peak_dbfs
            )
            write_pcm_wav(args.out, args.sample_rate, [sig] * args.channels, args.bit_depth)
            print(
                f"Generated {args.out} ({args.sample_rate} Hz, {args.bit_depth}-bit, {args.channels}ch, {len(starts)} probes, {args.peak_dbfs:g} dBFS)"
            )
            return 0
        report = measure_wav(
            args.wav,
            ref_channel=args.ref_channel,
            max_delay_ms=args.max_delay_ms,
            min_correlation=args.min_correlation,
            expected_probes=args.expected_probes,
            probe_interval_ms=args.probe_interval_ms,
            accept_ms=args.accept_ms,
        )
    except InvalidInput as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 2
    print(format_report(report))
    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0 if report["acceptance"]["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
