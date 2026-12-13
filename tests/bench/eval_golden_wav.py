#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the M1.3 offline golden WAV accuracy gates against choralim-cli."""
from __future__ import annotations

import argparse
from array import array
from bisect import bisect_left, bisect_right
from dataclasses import dataclass
import hashlib
import heapq
import json
import math
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import NamedTemporaryFile

SUITE_FORMAT = "choralim-golden-suite"
REFERENCE_FORMAT = "choralim-golden-reference"
REPORT_FORMAT = "choralim-golden-report"
VERSION = 1
EPSILON = 1e-9
ONSET_TOLERANCE = 0.050
PITCH_TOLERANCE = 50.0
REVIEW_THRESHOLD = 0.85
GATES = {"onsetF1": 0.95, "pitchF1": 0.96, "positionAccuracy": 0.92}
LABELS = {"onsetF1": "Note onset F1", "pitchF1": "Pitch F1",
          "positionAccuracy": "String+fret accuracy"}
DEFAULT_DROPS = {"onsetF1": 0.3, "pitchF1": 0.3, "positionAccuracy": 0.5}
PRESET_STRINGS = {
    "e-standard": 6, "drop-d": 6, "eb-standard": 6, "dadgad": 6,
    "open-g": 6, "drop-c": 6, "b-standard-7": 7, "drop-a-7": 7,
}


class InvalidInput(ValueError):
    """The suite or its inputs could not be validated."""


class CliError(RuntimeError):
    """A case could not be transcribed and scored."""


def number(value):
    return type(value) in (int, float) and abs(value) <= sys.float_info.max


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def invalid_constant(token):
    raise ValueError(f"invalid JSON constant {token!r}")


def decode_json(data):
    return json.loads(data.decode("utf-8"), object_pairs_hook=unique_keys,
                      parse_constant=invalid_constant)


def read_json(path):
    try:
        return decode_json(path.read_bytes())
    except (OSError, ValueError) as error:
        raise InvalidInput(f"{path}: {error}") from error


def has_format(doc, expected):
    return (isinstance(doc, dict) and doc.get("format") == expected
            and type(doc.get("version")) is int and doc["version"] == VERSION)


def midi_to_hz(midi, a4=440.0):
    return a4 * 2 ** ((midi - 69) / 12)


def inspect_wav(path, allow_silence):
    return validate_wav(path, allow_silence).duration


@dataclass(frozen=True)
class WavLayout:
    tag: int
    rate: int
    sample_bytes: int
    start: int
    size: int
    duration: float


def validate_wav(path, allow_silence):
    """Check RIFF and data lengths before a decoder can pad a short read."""
    with path.open("rb") as stream:
        header = stream.read(12)
        if len(header) != 12 or header[:4] != b"RIFF" or header[8:] != b"WAVE":
            raise InvalidInput(f"{path}: expected a RIFF/WAVE header")
        end = 8 + int.from_bytes(header[4:8], "little")
        if not 12 <= end <= path.stat().st_size:
            raise InvalidInput(f"{path}: invalid or truncated RIFF container")

        layout = data = None
        while stream.tell() < end:
            if end - stream.tell() < 8:
                raise InvalidInput(f"{path}: truncated WAV chunk header")
            chunk_id, size = struct.unpack("<4sI", stream.read(8))
            start = stream.tell()
            stop = start + size
            if stop > end:
                raise InvalidInput(f"{path}: truncated {chunk_id!r} chunk")
            if chunk_id == b"fmt ":
                if layout is not None or size < 16:
                    raise InvalidInput(f"{path}: invalid fmt chunk")
                fmt = stream.read(min(size, 40))
                tag, channels, rate, _, align, bits = struct.unpack_from("<HHIIHH", fmt)
                if tag == 0xFFFE and fmt[26:] == bytes.fromhex("000000001000800000aa00389b71"):
                    tag = int.from_bytes(fmt[24:26], "little")
                if not (channels == 1 and 44100 <= rate <= 192000 and align * 8 == bits
                        and ((tag == 1 and bits in (8, 16, 24, 32))
                             or (tag == 3 and bits == 32))):
                    raise InvalidInput(f"{path}: expected mono PCM or float WAV at 44.1–192 kHz")
                layout = tag, rate, align
            elif chunk_id == b"data":
                if data is not None or layout is None:
                    raise InvalidInput(f"{path}: expected one data chunk following fmt")
                data = start, size
            # Some writers omit padding on an odd-length final chunk.
            stream.seek(min(end, stop + size % 2))

        if data is None:
            raise InvalidInput(f"{path}: missing WAV data chunk")
        tag, rate, align = layout
        start, size = data
        if size == 0 or size % align:
            raise InvalidInput(f"{path}: empty WAV data or partial sample")
        duration = size / align / rate
        if duration > 600:
            raise InvalidInput(f"{path}: split recordings longer than 10 minutes")

        stream.seek(start)
        remaining, has_signal = size, False
        while remaining:
            requested = min(remaining, 1 << 20)
            block = stream.read(requested)
            if len(block) != requested:
                raise InvalidInput(f"{path}: truncated WAV data")
            remaining -= len(block)
            if tag == 3:
                samples = array("f")
                samples.frombytes(block)
                if sys.byteorder != "little":
                    samples.byteswap()
                if not all(map(math.isfinite, samples)):
                    raise InvalidInput(f"{path}: WAV contains non-finite samples")
                has_signal = has_signal or any(samples)
            elif not has_signal:
                silence = 128 if align == 1 else 0
                has_signal = block.count(silence) != len(block)
        if not has_signal and not allow_silence:
            raise InvalidInput(f"{path}: WAV is digital silence but has reference notes")
    return WavLayout(tag, rate, align, start, size, duration)


@dataclass(frozen=True)
class Note:
    onset: float
    offset: float
    pitch_hz: float
    position: tuple[int, int]
    alternatives: tuple[tuple[int, int], ...] = ()
    confidence: float | None = None


@dataclass(frozen=True)
class Case:
    id: str
    audio: Path
    tuning_args: tuple[str, str]
    string_count: int
    calibrated: bool
    duration: float
    notes: list[Note]
    partition: str


def profile_calibration(path):
    doc = read_json(path)
    instrument = doc.get("instrument", {}) if isinstance(doc, dict) else None
    strings = doc.get("strings") if isinstance(doc, dict) else None
    count = instrument.get("string_count", 6) if isinstance(instrument, dict) else None
    if type(count) is not int or count not in (6, 7) or not isinstance(strings, list):
        raise InvalidInput(f"{path}: expected a six- or seven-string guitar profile")
    if len(strings) != count or any(
            not isinstance(item, dict) or type(item.get("string_index")) is not int
            or type(item.get("calibrated", False)) is not bool for item in strings
    ) or {item["string_index"] for item in strings} != set(range(1, count + 1)):
        raise InvalidInput(f"{path}: profile must identify each string exactly once with boolean calibration flags")
    return count, all(item.get("calibrated") is True for item in strings)


def parse_notes(rows, string_count, duration, reference_a4=None):
    if not isinstance(rows, list):
        raise InvalidInput("expected a 'notes' array")
    # At other sample rates the CLI rounds the resampled length up to a whole sample.
    end = duration + (EPSILON if reference_a4 is not None else 1 / 48000 + EPSILON)
    notes = []
    for index, raw in enumerate(rows, 1):
        if not isinstance(raw, dict):
            raise InvalidInput(f"note {index}: expected a JSON object")
        onset, offset, hz, string, fret = (
            raw.get(key) for key in ("onsetSec", "offsetSec", "pitchHz", "stringNumber", "fret")
        )
        onset_limit = duration if reference_a4 is not None else end
        if not (number(onset) and number(offset) and 0 <= onset < min(offset, onset_limit)
                and offset <= end):
            raise InvalidInput(f"note {index}: invalid onset or offset for {duration:g}s audio")
        if not (type(string) is int and 1 <= string <= string_count
                and type(fret) is int and 0 <= fret <= 24):
            raise InvalidInput(f"note {index}: invalid stringNumber or fret")
        if reference_a4 is not None and "midiPitch" in raw:
            midi, cents = raw["midiPitch"], raw.get("centsDeviation", 0)
            if not (type(midi) is int and 0 <= midi <= 127
                    and number(cents) and -1200 <= cents <= 1200):
                raise InvalidInput(f"note {index}: invalid midiPitch or centsDeviation")
            if "pitchHz" in raw:
                raise InvalidInput(f"note {index}: use either pitchHz or midiPitch")
            hz = midi_to_hz(midi + cents / 100, reference_a4)
        if not (number(hz) and hz > 0):
            raise InvalidInput(f"note {index}: expected a positive pitch")
        alternatives = raw.get("alternatives", []) if reference_a4 is None else []
        if not isinstance(alternatives, list) or len(alternatives) > 3:
            raise InvalidInput(f"note {index}: expected at most three alternate positions")
        positions = []
        for other in alternatives:
            if not isinstance(other, dict):
                raise InvalidInput(f"note {index}: expected an alternate position")
            s, f = other.get("stringNumber"), other.get("fret")
            if not (type(s) is int and 1 <= s <= string_count and type(f) is int and 0 <= f <= 24):
                raise InvalidInput(f"note {index}: invalid alternate string or fret")
            if (s, f) == (string, fret) or (s, f) in positions:
                raise InvalidInput(f"note {index}: repeated position")
            positions.append((s, f))
        confidence = None
        if reference_a4 is None and "confidence" in raw:
            confidence = raw["confidence"]
            if not number(confidence) or not 0 <= confidence <= 1:
                raise InvalidInput(f"note {index}: expected confidence in [0, 1]")
        notes.append(Note(onset, offset, hz, (string, fret), tuple(positions), confidence))
    if reference_a4 is not None and len({(n.onset, n.position[0]) for n in notes}) != len(notes):
        raise InvalidInput("reference has multiple notes on the same string at one onset")
    return sorted(notes, key=lambda n: (n.onset, n.pitch_hz, n.position, n.offset))


def path_field(obj, field, root):
    value = obj.get(field)
    if not isinstance(value, str) or not value.strip() or "\0" in value:
        raise InvalidInput(f"expected a path in '{field}'")
    return (root / value).resolve()


def read_case(raw, root, a4):
    if not (isinstance(raw, dict) and isinstance(raw.get("id"), str) and raw["id"].strip()):
        raise InvalidInput("each case needs a non-empty 'id'")
    audio = path_field(raw, "audio", root)
    if ("preset" in raw) == ("profile" in raw):
        raise InvalidInput("specify exactly one of 'preset' or 'profile'")
    if "profile" in raw:
        profile = path_field(raw, "profile", root)
        count, calibrated = profile_calibration(profile)
        tuning_args, tuning_digest = ("--profile", str(profile)), sha256_file(profile)
    else:
        preset = raw["preset"]
        if not isinstance(preset, str) or preset not in PRESET_STRINGS:
            raise InvalidInput(f"unknown preset {preset!r}")
        count, calibrated = PRESET_STRINGS[preset], False
        tuning_args, tuning_digest = ("--preset", preset), preset

    if ("reference" in raw) == ("notes" in raw):
        raise InvalidInput("specify exactly one of 'reference' or inline 'notes'")
    if "reference" in raw:
        ref = path_field(raw, "reference", root)
        doc = read_json(ref)
        if not has_format(doc, REFERENCE_FORMAT):
            raise InvalidInput(f"{ref}: expected {REFERENCE_FORMAT} v{VERSION}")
        rows = doc.get("notes")
    else:
        rows = raw["notes"]
    if not isinstance(rows, list):
        raise InvalidInput("reference needs a 'notes' array")
    allow_empty = raw.get("allowEmptyReference", False)
    if type(allow_empty) is not bool or (not rows and not allow_empty):
        raise InvalidInput("reference needs notes unless allowEmptyReference is true")
    partition = raw.get("partition", "")
    if not isinstance(partition, str):
        raise InvalidInput("partition must be a string")

    duration = inspect_wav(audio, allow_silence=not rows)
    audio_digest = sha256_file(audio)
    if "audioSha256" in raw:
        expected = raw["audioSha256"]
        if not isinstance(expected, str) or expected.lower() != audio_digest:
            raise InvalidInput(f"{audio}: SHA-256 mismatch (actual {audio_digest})")
    notes = parse_notes(rows, count, duration, a4)
    case = Case(raw["id"], audio, tuning_args, count, calibrated, duration, notes, partition)
    identity = [case.id, partition, audio_digest, tuning_digest,
                [[n.onset, n.offset, n.pitch_hz, *n.position] for n in notes]]
    return case, identity


def load_suite(path):
    if path.is_dir():
        path = path / "suite.json"
    doc = read_json(path)
    if not has_format(doc, SUITE_FORMAT):
        raise InvalidInput(f"{path}: expected {SUITE_FORMAT} v{VERSION}")
    name, kind, rows = doc.get("name"), doc.get("kind", "benchmark"), doc.get("cases")
    if not isinstance(name, str) or not name.strip():
        raise InvalidInput("suite needs a non-empty 'name'")
    if kind not in ("benchmark", "regression", "smoke"):
        raise InvalidInput("suite kind must be benchmark, regression, or smoke")
    if not isinstance(rows, list) or not rows:
        raise InvalidInput("suite must contain at least one case")
    a4 = doc.get("referenceA4Hz", 440)
    if not number(a4) or not 400 <= a4 <= 480:
        raise InvalidInput("referenceA4Hz must be in 400..480")
    cases, identities, ids = [], [], set()
    for raw in rows:
        try:
            case, identity = read_case(raw, path.parent, a4)
        except (InvalidInput, OSError) as error:
            label = raw.get("id") if isinstance(raw, dict) else None
            raise InvalidInput(f"case {label!r}: {error}") from error
        if case.id in ids:
            raise InvalidInput(f"duplicate case id {case.id!r}")
        cases.append(case)
        identities.append(identity)
        ids.add(case.id)
    reference_count = sum(len(case.notes) for case in cases)
    if not reference_count:
        raise InvalidInput("suite contains no reference notes")
    uncalibrated = [case.id for case in cases if not case.calibrated]
    if kind == "benchmark" and uncalibrated:
        raise InvalidInput("benchmark requires a fully calibrated profile in every case; "
                           f"uncalibrated cases: {', '.join(uncalibrated)}")
    identity = [kind, sorted(identities, key=lambda item: item[0])]
    fingerprint = hashlib.sha256(json.dumps(identity).encode()).hexdigest()
    return cases, {"name": name, "kind": kind, "fingerprint": fingerprint,
                   "caseCount": len(cases), "referenceNoteCount": reference_count,
                   "fullyCalibrated": not uncalibrated, "benchmarkClaim": kind == "benchmark"}


def resolve_cli(cli):
    path = Path(cli)
    resolved = str(path.resolve()) if path.is_file() else shutil.which(cli)
    if not resolved:
        raise InvalidInput(f"choralim-cli not found: {cli}")
    if resolved.lower().endswith(".py"):
        return [sys.executable, "-B", resolved]  # Portable test double, including Windows.
    return [resolved]


def transcribe(command, case, model, timeout):
    args = [*command, "transcribe", "--input", str(case.audio), *case.tuning_args]
    if model is not None:
        args += ["--model", str(model)]
    try:
        result = subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True,
                                timeout=timeout, check=False)
    except subprocess.TimeoutExpired as error:
        raise CliError(f"CLI timed out after {timeout:g}s") from error
    except OSError as error:
        raise CliError(f"could not start CLI: {error}") from error
    if result.returncode:
        detail = result.stderr.decode("utf-8", "replace").strip()[-600:]
        raise CliError(f"CLI exited with status {result.returncode}: {detail}")
    try:
        doc = decode_json(result.stdout)
        provider = doc.get("provider") if isinstance(doc, dict) else None
        if not isinstance(provider, str) or not provider.strip():
            raise InvalidInput("expected a non-empty provider")
        if model is not None and provider.strip().lower() == "dsp":
            raise InvalidInput("requested model fell back to DSP")
        notes = parse_notes(doc.get("notes"), case.string_count, case.duration)
        rejected = doc.get("rejectedCandidates", 0)
        if type(rejected) is not int or rejected < 0:
            raise InvalidInput("expected a nonnegative integer rejectedCandidates")
    except ValueError as error:
        raise CliError(f"invalid CLI output: {error}") from error
    return provider, notes, rejected


def max_weight_matching(adjacency, column_count):
    """Sparse assignment by shortest augmenting paths, with a dummy per row.

    A dummy has zero weight and represents an unmatched row. Potentials keep
    the reduced edge costs nonnegative after leaving each newly inserted row.
    """
    row_potential = [0] * len(adjacency)
    col_potential = {}
    col_row = {}
    row_col = [-1] * len(adjacency)

    def edges(row):
        yield column_count + row, 0
        for col, weight in adjacency[row]:
            yield col, -weight

    for new_row in range(len(adjacency)):
        dist, previous, heap, settled = {}, {}, [], set()

        def relax(row, start, distance):
            for col, cost in edges(row):
                if col in settled:
                    continue
                candidate = distance + cost - row_potential[row] - col_potential.get(col, 0)
                if candidate < dist.get(col, math.inf):
                    dist[col], previous[col] = candidate, start
                    heapq.heappush(heap, (candidate, col))

        relax(new_row, None, 0)
        while heap:
            distance, col = heapq.heappop(heap)
            if col in settled:
                continue
            settled.add(col)
            if col not in col_row:
                break
            relax(col_row[col], col, distance)
        # The new row's private dummy guarantees a reachable free column.
        for reached in settled:
            delta = distance - dist[reached]
            if delta:
                col_potential[reached] = col_potential.get(reached, 0) - delta
                if reached in col_row:
                    row_potential[col_row[reached]] += delta
        row_potential[new_row] += distance
        while previous[col] is not None:
            preceding = previous[col]
            row = col_row[preceding]
            col_row[col], row_col[row] = row, col
            col = preceding
        col_row[col], row_col[new_row] = new_row, col

    return [(row, col) for row, col in enumerate(row_col) if 0 <= col < column_count]


def match_notes(refs, estimates, onset_tolerance, pitch=False):
    # Any additional pitch hit outranks all exact string/fret bonuses combined.
    hit_weight = min(len(refs), len(estimates)) + 1
    estimate_onsets = [note.onset for note in estimates]
    adjacency = []
    window = onset_tolerance + EPSILON
    for ref in refs:
        start = bisect_left(estimate_onsets, ref.onset - window)
        stop = bisect_right(estimate_onsets, ref.onset + window)
        row = []
        for col in range(start, stop):
            est = estimates[col]
            if pitch:
                cents = 1200 * abs(math.log2(est.pitch_hz) - math.log2(ref.pitch_hz))
                if cents > PITCH_TOLERANCE + EPSILON:
                    continue
            row.append((col, hit_weight + int(pitch and ref.position == est.position)))
        adjacency.append(row)
    return max_weight_matching(adjacency, len(estimates))


@dataclass
class Counts:
    reference: int = 0
    estimate: int = 0
    onset: int = 0
    onset_25ms: int = 0
    pitch: int = 0
    position: int = 0
    alternate: int = 0
    confident_pitch: int = 0
    confident_position: int = 0
    scored_confidences: int = 0
    squared_error: float = 0.0
    release: int = 0
    early_release: int = 0
    late_release: int = 0
    position_and_release: int = 0

    def add(self, other):
        for field in vars(self):
            setattr(self, field, getattr(self, field) + getattr(other, field))

    def report(self):
        total = self.reference + self.estimate
        return {
            "referenceNotes": self.reference, "estimatedNotes": self.estimate,
            "onsetMatches": self.onset, "pitchMatches": self.pitch, "positionMatches": self.position,
            "onsetF1": 2 * self.onset / total if total else 0.0,
            "onsetF1At25ms": 2 * self.onset_25ms / total if total else 0.0,
            "pitchF1": 2 * self.pitch / total if total else 0.0,
            "pitchPrecision": self.pitch / self.estimate if self.estimate else None,
            "pitchRecall": self.pitch / self.reference if self.reference else None,
            "extraNotes": self.estimate - self.pitch,
            "missedNotes": self.reference - self.pitch,
            "positionAccuracy": self.position / self.pitch if self.pitch else None,
            "exactNoteRecall": self.position / self.reference if self.reference else None,
            "exactNotePrecision": self.position / self.estimate if self.estimate else None,
            "exactNoteF1": 2 * self.position / total if total else 0.0,
            "releaseMatches": self.release,
            "earlyReleases": self.early_release,
            "lateReleases": self.late_release,
            "releaseAccuracy": self.release / self.pitch if self.pitch else None,
            "exactNoteWithReleaseF1": 2 * self.position_and_release / total if total else 0.0,
            "alternateMatches": self.alternate,
            "highConfidencePitchMatches": self.confident_pitch,
            "highConfidencePositionMatches": self.confident_position,
            "highConfidencePositionAccuracy": (
                self.confident_position / self.confident_pitch if self.confident_pitch else None),
            "positionBrierScore": (
                self.squared_error / self.scored_confidences if self.scored_confidences else None),
        }


def evaluate_case(refs, estimates):
    onset = match_notes(refs, estimates, ONSET_TOLERANCE)
    onset_25ms = match_notes(refs, estimates, 0.025)
    pitch = match_notes(refs, estimates, ONSET_TOLERANCE, pitch=True)
    correct = sum(refs[i].position == estimates[j].position for i, j in pitch)
    # Calculate after the assignment so alternates cannot influence the gate.
    alternate = sum(refs[i].position in estimates[j].alternatives for i, j in pitch)
    # Confidence is conditional on the detected pitch. A false detection
    # reduces pitch precision separately, regardless of its fingering.
    counts = Counts(len(refs), len(estimates), len(onset), len(onset_25ms), len(pitch), correct, alternate)
    for i, j in pitch:
        # Score the actual release on the same matched pair. Re-matching here
        # would let a repeated note hide an incorrectly shortened sustain.
        ref, est = refs[i], estimates[j]
        tolerance = max(0.050, 0.20 * (ref.offset - ref.onset)) + EPSILON
        delta = est.offset - ref.offset
        if delta < -tolerance:
            counts.early_release += 1
        elif delta > tolerance:
            counts.late_release += 1
        else:
            counts.release += 1
            counts.position_and_release += ref.position == est.position
        probability = estimates[j].confidence
        if probability is None:
            continue
        hit = refs[i].position == estimates[j].position
        counts.scored_confidences += 1
        counts.squared_error += (probability - hit) ** 2
        if probability >= REVIEW_THRESHOLD:
            counts.confident_pitch += 1
            counts.confident_position += hit
    return counts


def read_baseline(path, suite):
    doc = read_json(path)
    if not has_format(doc, REPORT_FORMAT) or doc.get("verdict") not in ("PASS", "FAIL"):
        raise InvalidInput(f"{path}: expected a complete {REPORT_FORMAT} v{VERSION} report")
    source = doc.get("suite")
    if not isinstance(source, dict) or source.get("fingerprint") != suite["fingerprint"]:
        raise InvalidInput(f"{path}: baseline suite fingerprint does not match")
    metrics = doc.get("aggregate")
    if not isinstance(metrics, dict) or any(
            key not in metrics or not (number(metrics[key]) and 0 <= metrics[key] <= 1)
            for key in ("onsetF1", "pitchF1")
    ):
        raise InvalidInput(f"{path}: baseline onset or pitch F1 is missing or invalid")
    position = metrics.get("positionAccuracy")
    if "positionAccuracy" not in metrics or (
            position is not None and not (number(position) and 0 <= position <= 1)
    ):
        raise InvalidInput(f"{path}: baseline positionAccuracy is missing or invalid")
    return metrics


def percent(value):
    return "n/a" if value is None else f"{value:.2%}"


def write_report(path, report):
    path.parent.mkdir(parents=True, exist_ok=True)
    stream = NamedTemporaryFile(mode="w", dir=path.parent, encoding="utf-8", delete=False)
    temporary = Path(stream.name)
    try:
        with stream:
            json.dump(report, stream, indent=2)
            stream.write("\n")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def evaluate(args, report):
    command = resolve_cli(args.cli)
    model = args.model.resolve() if args.model is not None else None
    if model is not None and (not model.is_file() or model.stat().st_size == 0):
        raise InvalidInput(f"model file unavailable or empty: {model}")
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        raise InvalidInput("--timeout must be finite and positive")
    limits = {"onsetF1": args.max_onset_drop, "pitchF1": args.max_pitch_drop,
              "positionAccuracy": args.max_position_drop}
    if any(not 0 <= limit <= 100 for limit in limits.values()):
        raise InvalidInput("regression drop limits must be in 0..100 percentage points")
    cases, suite = load_suite(args.suite)
    baseline = read_baseline(args.baseline, suite) if args.baseline is not None else None
    report["suite"] = suite
    report["model"] = str(model) if model else None
    print(f"{suite['name']} ({suite['kind']}) - {len(cases)} WAV files")
    if not suite["benchmarkClaim"]:
        print("This run measures workflow and regression metrics only.")

    total, partitions = Counts(), {}
    for case in cases:
        try:
            provider, estimates, rejected = transcribe(command, case, model, args.timeout)
        except CliError as error:
            raise CliError(f"{case.id}: {error}") from error
        counts = evaluate_case(case.notes, estimates)
        total.add(counts)
        partitions.setdefault(case.partition, Counts()).add(counts)
        scores = counts.report()
        report["cases"].append({"id": case.id, "provider": provider, "partition": case.partition,
                                "rejectedCandidates": rejected,
                                "calibrated": case.calibrated, "metrics": scores})
        print(f"  {case.id} [{provider}] - {counts.reference} ref / {counts.estimate} est - "
              f"onset {percent(scores['onsetF1'])}, pitch {percent(scores['pitchF1'])}, "
              f"position {percent(scores['positionAccuracy'])} ({counts.position}/{counts.pitch})")

    scores = report["aggregate"] = total.report()
    print(f"  Unmatched notes by pitch and onset: {scores['extraNotes']} extra, "
          f"{scores['missedNotes']} missed. Exact tab F1 {scores['exactNoteF1']:.2%}")
    print(f"Exact tab F1 including release {scores['exactNoteWithReleaseF1']:.2%}. "
          f"Releases on matched pitches: {scores['earlyReleases']} early, {scores['lateReleases']} late.")
    report["partitions"] = {key: counts.report() for key, counts in partitions.items()}
    print(f"Pooled over {total.reference} reference notes and {total.estimate} estimates")
    print(f"  Pitch precision {percent(scores['pitchPrecision'])}, recall {percent(scores['pitchRecall'])}")
    print(f"  Correct pitch, string and fret for {total.position}/{total.reference} reference notes "
          f"({percent(scores['exactNoteRecall'])})")
    print(f"  Correct position available as an alternate for {total.alternate} additional notes")
    if total.confident_pitch:
        print(f"  Correct positions at confidence >= {REVIEW_THRESHOLD:.0%}: "
              f"{total.confident_position}/{total.confident_pitch} pitch matches "
              f"({percent(scores['highConfidencePositionAccuracy'])})")
    rejected_total = sum(case["rejectedCandidates"] for case in report["cases"])
    if rejected_total:
        print(f"  Excluded {rejected_total} detector candidates before solving")
    print(f"  Onset F1 within 25 ms  {percent(scores['onsetF1At25ms'])}")
    passed = True
    for key, threshold in GATES.items():
        value = scores[key]
        ok = value is not None and value >= threshold
        report["gates"][key] = {"threshold": threshold, "passed": ok}
        passed &= ok
        print(f"  {'PASS' if ok else 'FAIL'}  {LABELS[key]}  "
              f"{percent(value)} (requires {percent(threshold)})")
        if baseline is not None:
            original = baseline[key]
            delta = None if original is None or value is None else 100 * (value - original)
            ok = original is None or (delta is not None and delta + EPSILON >= -limits[key])
            report["regression"][key] = {"baseline": original, "deltaPp": delta,
                                         "maxDropPp": limits[key], "passed": ok}
            passed &= ok
            detail = (f"{delta:+.2f} pp" if delta is not None else
                      "no baseline pitch hits" if original is None else "no current pitch hits")
            print(f"    {'PASS' if ok else 'FAIL'}  vs baseline  {detail} "
                  f"(max drop {limits[key]:.2f} pp)")
    return ("PASS", 0) if passed else ("FAIL", 1)


def main(argv=None):
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(errors="replace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", required=True, help="path to choralim-cli or command on PATH")
    parser.add_argument("--suite", required=True, type=Path, help="suite directory or manifest path")
    parser.add_argument("--model", type=Path, help="ONNX model passed to choralim-cli")
    parser.add_argument("--baseline", type=Path, help="previous JSON report on the same suite")
    parser.add_argument("--json-out", type=Path, help="write a machine-readable report")
    parser.add_argument("--timeout", type=float, default=600, help="per-case CLI timeout in seconds")
    for flag, key in (("onset", "onsetF1"), ("pitch", "pitchF1"), ("position", "positionAccuracy")):
        parser.add_argument(f"--max-{flag}-drop", type=float, default=DEFAULT_DROPS[key],
                            metavar="PP", help=f"allowed regression in pp ({DEFAULT_DROPS[key]})")
    args = parser.parse_args(argv)

    report = {"format": REPORT_FORMAT, "version": VERSION, "cases": [], "gates": {},
              "regression": {}, "aggregate": None}
    try:
        verdict, code = evaluate(args, report)
    except (ValueError, OSError) as error:
        verdict, code = "INVALID", 2
        report["error"] = str(error)
    except CliError as error:
        verdict, code = "ERROR", 3
        report["error"] = str(error)
    report.update(verdict=verdict, exitCode=code)
    if args.json_out:
        try:
            write_report(args.json_out, report)
        except OSError as error:
            print(f"Could not write report: {error}", file=sys.stderr)
            if code == 0:
                verdict, code = "INVALID", 2
    if "error" in report:
        print(report["error"], file=sys.stderr)
    print(f"Verdict  {verdict} (exit {code})")
    return code


if __name__ == "__main__":
    sys.exit(main())
