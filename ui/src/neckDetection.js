// SPDX-License-Identifier: Apache-2.0
// Geometric fretboard detection. Runs on local luminance samples only.
(() => {
  "use strict";

  // Self-contained so the WebView can run this in a short-lived worker.
  window.ChoralimFitNeck = function (gray, width, height, strips) {
    const lerp = (a, b, t) => a + (b - a) * t;
    const mix = (a, b, t) => ({ x: lerp(a.x, b.x, t), y: lerp(a.y, b.y, t) });
    const distance = (a, b) => Math.hypot(a.x - b.x, a.y - b.y);
    const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
    const inside = p => p.x >= 0 && p.y >= 0 && p.x < width && p.y < height;
    const bilateral = (l, r) => l * r > 0 ? Math.sign(l) * Math.min(Math.abs(l), Math.abs(r)) : 0;
    function sample({ x, y }) {
      const i = Math.round(x),
        j = Math.round(y);
      return i >= 0 && i < width && j >= 0 && j < height ? gray[j * width + i] : 0;
    }
    const rows = 21;
    const results = [];
    const prior = [];
    for (let index = 0; index < Math.min(23, strips.length); ++index) {
      const [a, b, c, d] = strips[index].points;
      const A = mix(a, b, 0.5),
        B = mix(c, d, 0.5);
      const n = Math.round(distance(A, B)),
        w = (distance(a, b) + distance(c, d)) / 2;
      if (n < 85 || w < 14 || n < 3.15 * w || n > 16 * w) continue;
      if (prior.some(p => distance(p.A, A) < 7 && distance(p.B, B) < 7 && Math.abs(p.w - w) < 5)) continue;
      prior.push({ A, B, w });
      // Sample across the whole width. Strings run along the rectified
      // strip. A wire produces an aligned ridge across many strings.
      const pixels = new Uint8Array(n * rows);
      for (let j = 0; j < rows; j++) {
        const p = mix(a, b, (j + 1) / (rows + 1)),
          q = mix(c, d, (j + 1) / (rows + 1));
        for (let i = 0; i < n; i++) {
          const x = Math.round(lerp(p.x, q.x, i / n)),
            y = Math.round(lerp(p.y, q.y, i / n));
          if (x >= 0 && x < width && y >= 0 && y < height) pixels[j * n + i] = gray[y * width + x];
        }
      }
      const ridges = new Float32Array(n * rows);
      for (let j = 0; j < rows; j++) {
        for (let i = j * n + 3; i < (j + 1) * n - 3; i++) {
          const l = pixels[i] - (pixels[i - 2] + pixels[i - 3]) * 0.5;
          const r = pixels[i] - (pixels[i + 2] + pixels[i + 3]) * 0.5;
          // Reject a single step in brightness. Cap the contribution
          // from one row so a shiny string or inlay can't win alone.
          if (l * r > 0)
            ridges[i] = clamp(
              (l + r) * 0.25 + 0.5 * Math.sign(l) * Math.min(Math.abs(l), Math.abs(r)),
              -48,
              48
            );
        }
      }
      const sign = new Int8Array(n),
        profile = new Float32Array(n),
        tilt = new Float32Array(n);
      const shifts = new Int32Array(rows);
      const limit = Math.ceil(0.42 * w);
      for (let u = -limit; u <= limit; u += 2) {
        for (let j = 0; j < rows; j++) shifts[j] = j * n + Math.round(u * ((j + 1) / (rows + 1) - 0.5));
        for (let i = Math.ceil(Math.abs(u) / 2) + 2; i < n - Math.ceil(Math.abs(u) / 2) - 2; i++) {
          let sum = 0;
          for (let j = 0; j < rows; j++) sum += ridges[i + shifts[j]];
          const v = Math.abs(sum) / rows;
          if (v > profile[i]) {
            profile[i] = v;
            tilt[i] = u;
            sign[i] = Math.sign(sum);
          }
        }
      }
      let peaks = [];
      for (let i = 3; i < n - 3; i++) {
        if (profile[i] < 6 || profile[i] < profile[i - 1] || profile[i] <= profile[i + 1]) continue;
        peaks.push(i);
      }
      peaks.sort((i, j) => profile[j] - profile[i]);
      const keep = [];
      for (const p of peaks) {
        if (keep.every(q => Math.abs(q - p) > Math.max(3, w * 0.065))) keep.push(p);
        if (keep.length === 32) break;
      }
      if (keep.length < 7) continue;
      // A picket fence or a set of blinds has uniform intervals. Reject
      // these before the grid fit can skip alternate slats to fake taper.
      const main = keep.filter(i => profile[i] >= profile[keep[0]] * 0.65).sort((a, b) => a - b);
      if (main.length >= 7) {
        const gaps = main
          .slice(1)
          .map((v, i) => v - main[i])
          .sort((a, b) => a - b);
        const median = gaps[gaps.length >> 1];
        if (
          gaps.filter(g => Math.abs(g - median) <= Math.max(1, median * 0.055)).length >=
          gaps.length * 0.84
        )
          continue;
      }
      const nearby = new Int32Array(n + 1);
      for (let i = 0; i <= n; i++)
        nearby[i] = keep.reduce((best, k) => (Math.abs(k - i) < Math.abs(best - i) ? k : best));
      // Fit both directions. Successive spacings shrink by 2^(-1/12)
      // on a level neck. Allow the camera perspective to alter that ratio.
      let best = null;
      for (const direction of [1, -1]) {
        const ordered = keep
          .filter(i => profile[i] >= profile[keep[0]] * 0.47)
          .sort((a, b) => (a - b) * direction);
        const strong = [
          ...new Set([...keep.slice(0, 14), ...ordered.slice(0, 3), ...ordered.slice(-3)])
        ].sort((a, b) => (a - b) * direction);
        for (let i = 0; i < strong.length; i++)
          for (let j = i + 1; j < strong.length; j++) {
            if (sign[strong[i]] !== sign[strong[j]]) continue;
            const start = strong[i],
              span = strong[j] - start;
            if (Math.abs(span) < Math.max(w * 1.7, n * 0.25)) continue;
            for (let count = 5; count <= Math.min(24, Math.abs(span) / 5); count++) {
              const average = Math.abs(span) / count;
              if (average > w * 1.25 || average < w * 0.135) continue;
              for (let step = 0; step <= 10; step++) {
                const ratio = step === 10 ? 2 ** (-1 / 12) : 0.908 + step * 0.008;
                const delta = (span * (1 - ratio)) / (1 - ratio ** count);
                if (Math.abs(delta) > w * 1.5 || Math.abs(delta) * ratio ** (count - 1) < 4.6) continue;
                if (Math.abs(delta) < w * 0.35 * 2 ** (-(24 - count) / 12)) continue;
                let pos = start,
                  gap = delta,
                  score = 0,
                  matches = 0,
                  even = 0,
                  odd = 0;
                for (let k = 0; k <= count; k++) {
                  const p = nearby[Math.round(pos)],
                    err = Math.abs(pos - p) / Math.max(1.65, Math.abs(gap) * 0.145);
                  if (sign[p] === sign[start] && err <= 1 && Math.abs(p - pos) < Math.abs(gap) * 0.35) {
                    score += Math.min(1, profile[p] / 26) * (1 - 0.65 * err * err);
                    matches++;
                    if (k % 2) odd += profile[p];
                    else even += profile[p];
                  } else score -= 0.31;
                  pos += gap;
                  gap *= ratio;
                }
                if (matches < 6 || matches < (count + 1) * 0.58) continue;
                // Suppress half-period aliases from shadows between real wires.
                const balance = Math.min(even, odd) / Math.max(even, odd);
                score *= Math.min(1, balance / 0.68) * (1 - 2 * Math.abs(ratio - 0.944));
                if (!best || score > best.score) best = { start, delta, count, ratio, score, matches };
              }
            }
          }
      }
      if (!best) continue;
      const { start, delta, count, ratio, matches } = best;
      if (matches < 7 || matches < (count + 1) * 0.78 || ratio > 0.98) continue;
      const cols = [],
        observed = [],
        angles = [];
      for (let k = 0; k <= count; k++) {
        const pos = start + (delta * (1 - ratio ** k)) / (1 - ratio);
        const p = nearby[Math.round(pos)];
        const valid =
          sign[p] === sign[start] &&
          Math.abs(p - pos) <= Math.max(1.65, Math.abs(delta) * ratio ** k * 0.145);
        observed.push(valid);
        cols.push(valid ? p : pos);
        if (valid) angles.push([p, tilt[p]]);
      }
      // A perspective view makes the projected wires fan out. Estimate
      // their common vanishing direction with a robust linear fit.
      const median = arr => arr.sort((a, b) => a - b)[arr.length >> 1];
      const slopes = [];
      for (const [x, t] of angles)
        for (const [y, u] of angles)
          if (y - x > Math.abs(cols[count] - start) * 0.25) slopes.push((u - t) / (y - x));
      const slope = clamp(median(slopes) || 0, -0.16, 0.16);
      const intercept = median(angles.map(([x, t]) => t - x * slope));
      const skew = x => clamp(slope * x + intercept, -0.45 * w, 0.45 * w);
      const at = (x, t) => mix(mix(a, b, t), mix(c, d, t), (x + skew(x) * (t - 0.5)) / n);
      const high = a.y > b.y ? 0.065 : 0.935;
      // A projective view of equal-tempered spacing has one free parameter
      // once the endpoints are fixed. Estimate it from observed wires only,
      // so a covered cell doesn't distort the extrapolation toward the nut.
      const span = cols[count] - start;
      const fraction = k => (1 - 2 ** (-k / 12)) / (1 - 2 ** (-count / 12));
      const perspective = median(
        cols.flatMap((x, k) => {
          if (!k || k === count || !observed[k]) return [];
          const t = fraction(k);
          return [(span * t / (x - start) - 1) / (1 - t)];
        })
      );
      const projected = k => {
        const t = fraction(k);
        return start + (span * t) / (1 + perspective * (1 - t));
      };
      for (let k = 1; k < count; k++) {
        if (observed[k]) continue;
        const x = projected(k);
        if (Math.abs(x - cols[k]) < Math.abs(delta) * ratio ** k * 0.25) cols[k] = x;
      }

      // A nut can be wider than the wire filter or lie beyond the strip.
      // Integrate a two-sided ridge across its width, clipping highlights
      // so that a single bright, thin fret can't outweigh a broad nut.
      const nearWidth = distance(at(start, 0), at(start, 1));
      function ridge(x, gap) {
        const radius = Math.ceil(gap * 0.23);
        let peak = 0,
          area = 0,
          moment = 0;
        for (let d = -radius; d <= radius; d++) {
          const values = [];
          for (let j = 3; j <= 17; j++) {
            const t = j / 20;
            const c = sample(at(x + d, t));
            const l = c - sample(at(x + d - radius, t));
            const r = c - sample(at(x + d + radius, t));
            values.push(bilateral(l, r));
          }
          const contrast = Math.abs(median(values));
          const weight = clamp(contrast - 10, 0, 45);
          peak = Math.max(peak, contrast);
          area += weight;
          moment += d * weight;
        }
        return { area, peak, x: x + moment / (area || 1) };
      }
      // A slanted wire can round to two or three pixels. Compare against
      // the wider observed frets before treating a line as a nut.
      const areas = cols.slice(1, 8)
        .flatMap((x, i) => observed[i + 1] ? [ridge(x, Math.abs(x - cols[i])).area] : [])
        .sort((a, b) => a - b);
      const reference = areas[Math.floor(areas.length * 0.75)];
      const preceding = [];
      let nut = -1;
      for (let k = 0; k <= Math.min(6, 24 - count); k++) {
        const x = projected(-k);
        const gap = Math.abs(projected(1 - k) - x);
        if (gap < 6 || gap > nearWidth * 1.5) break;
        if (!inside(at(x, high)) || !inside(at(x, 1 - high))) break;
        const line = ridge(x, gap);
        if (k) preceding.push(line);
        if (gap > nearWidth * 0.5 && line.peak >= 35 && line.area > Math.max(90, 1.4 * reference)) {
          nut = k;
          break;
        }
      }
      // A low-contrast nut can look as narrow as an ordinary wire.
      // A run of ridges followed by a clear gap favours that numbering,
      // but isn't enough to extend the measured grid on its own.
      const terminal = preceding.findIndex(line => line.peak < 20 || line.area < reference * 0.4);

      // Look for compact inlays, either light or dark. A finger edge is
      // usually a step. A double dot has matching patches on both sides
      // of a relatively plain center, unlike a full-width shadow.
      const marks = [];
      for (let i = 1; i <= count; i++) {
        const contrast = [];
        for (let j = 2; j <= 18; j++) {
          const pick = f => sample(at(lerp(cols[i - 1], cols[i], f), j / 20));
          const mid = (pick(0.46) + 2 * pick(0.5) + pick(0.54)) / 4;
          contrast[j] = bilateral(mid - pick(0.25), mid - pick(0.75));
        }
        const patch = (from, to) => {
          let peak = 0;
          for (let j = from; j <= to; j++) {
            const value = (contrast[j - 1] + 2 * contrast[j] + contrast[j + 1]) / 4;
            if (Math.abs(value) > Math.abs(peak)) peak = value;
          }
          return peak;
        };
        const center = Math.abs(patch(9, 11));
        const pair = Math.abs(bilateral(patch(3, 7), patch(13, 17)));
        marks.push([clamp((center - pair - 12) / 22, 0, 1), clamp((pair - center - 12) / 22, 0, 1)]);
      }
      const estimate = -12 * Math.log2(Math.abs(delta) / (0.8 * nearWidth));
      let firstFret = 0,
        maxMark = -Infinity,
        rank = -Infinity;
      const singles = marks.filter(([center]) => center > 0.35).length;
      const rich = singles >= 3 || (singles >= 1 && marks.some(([, pair]) => pair > 0.5));
      for (let first = 0; first <= 24 - count; first++) {
        let confidence = 0;
        if (rich) {
          marks.forEach(([center, pair], i) => {
            const label = (i + 1 + first) % 12;
            const expected = [3, 5, 7, 9].includes(label);
            confidence += label === 0 ? Math.max(pair * 2, center) : (expected ? center : -center) - pair;
          });
        }
        confidence -= Math.abs(first - estimate) * 0.1;
        if (nut < 0 && terminal > 0 && first === terminal) confidence += 0.4;
        // A broad nut is a strong numbering clue. It cannot establish
        // the geometry on its own, so limit its weight in the strip score.
        const priority = confidence + (first === nut ? 5 : 0);
        if (priority > rank) {
          firstFret = first;
          rank = priority;
          maxMark = confidence + (first === nut ? 2 : 0);
        }
      }
      // Extend only along measured wires. If a hand covers the intervening
      // frets, keep the reliable endpoints and use the nut just for numbering.
      if (firstFret > 0 && firstFret === nut && preceding.every(line => line.peak >= 20)) {
        cols.unshift(...preceding.reverse().map(line => line.x));
        firstFret = 0;
      }
      const origin = cols[0];
      const end = cols.at(-1);
      const points = [at(origin, high), at(origin, 1 - high), at(end, high), at(end, 1 - high)];
      // Undo the grid renderer’s perspective scaling. The saved values
      // and all subsequent edits live in the native projector's coordinates.
      const length = end - origin;
      const taper = distance(points[0], points[1]) / distance(points[2], points[3]);
      const wires = cols.map(x => {
        if (x === origin) return 0;
        const t = (x - origin) / length;
        return t / (t + (1 - t) * taper);
      });
      if (
        !points.every(inside) ||
        wires.some((t, i) => !Number.isFinite(t) || (i && t <= wires[i - 1]))
      )
        continue;
      const deviation = median(angles.map(([x, t]) => Math.abs(t - skew(x))));
      const score =
        best.score *
        (1 + 0.04 * clamp(maxMark, 0, 6)) *
        (0.65 + 0.35 * Math.min(1, Math.abs(span) / (n * 0.75))) *
        Math.min(1, 3 / Math.max(0.1, deviation)) *
        (1 - (0.15 * index) / 23);
      // Do not silently apply a weak or nearly uniform grid. The UI
      // offers a fresh scan or manual mapping if all candidates fail.
      if (score >= 6.1)
        results.push({ score, points, firstFret, lastFret: firstFret + wires.length - 1, wires });
    }
    results.sort((a, b) => b.score - a.score);
    const found = results[0];
    if (!found) return null;
    const { points, firstFret, lastFret, wires } = found;
    return {
      score: found.score,
      points: points.map(p => ({ x: clamp(p.x / width, 0, 1), y: clamp(p.y / height, 0, 1) })),
      firstFret,
      lastFret,
      wires
    };
  };

  // Use a fresh decoder for automatic import scans. Seeking it never
  // moves the visible playhead or interferes with the user's scrubber.
  function waitFor(video, event, signal) {
    return new Promise(resolve => {
      const finish = () => {
        clearTimeout(timer);
        signal.removeEventListener("abort", finish);
        video.removeEventListener(event, finish);
        video.removeEventListener("error", finish);
        resolve();
      };
      const timer = setTimeout(finish, 1400);
      signal.addEventListener("abort", finish);
      video.addEventListener(event, finish);
      video.addEventListener("error", finish);
      if (signal.aborted) finish();
    });
  }

  function luminance(media) {
    const w = media.videoWidth || media.naturalWidth;
    const h = media.videoHeight || media.naturalHeight;
    if (!w || !h) return null;
    const scale = Math.min(1, 960 / Math.max(w, h));
    const canvas = document.createElement("canvas");
    const width = (canvas.width = Math.round(w * scale));
    const height = (canvas.height = Math.round(h * scale));
    const context = canvas.getContext("2d", { willReadFrequently: true });
    context.drawImage(media, 0, 0, width, height);
    const pixels = context.getImageData(0, 0, width, height).data;
    const gray = new Uint8Array(width * height);
    for (let i = 0, k = 0; i < gray.length; ++i, k += 4)
      gray[i] = (54 * pixels[k] + 183 * pixels[k + 1] + 19 * pixels[k + 2]) >> 8;
    return { gray, width, height };
  }

  function detector() {
    const program = `const locate = ${window.ChoralimNeckStrips};
      const fit = ${window.ChoralimFitNeck};
      onmessage = ({ data: { gray, width, height } }) =>
        postMessage(fit(gray, width, height, locate(gray, width, height)));`;
    const url = URL.createObjectURL(new Blob([program], { type: "text/javascript" }));
    try {
      return new Worker(url);
    } finally {
      URL.revokeObjectURL(url);
    }
  }

  function analyze(worker, frame, signal) {
    return new Promise(resolve => {
      const done = value => {
        worker.onmessage = worker.onerror = null;
        signal.removeEventListener("abort", cancel);
        resolve(value);
      };
      const cancel = () => done(null);
      if (signal.aborted) return cancel();
      signal.addEventListener("abort", cancel);
      worker.onerror = cancel;
      worker.onmessage = event => done(event.data);
      worker.postMessage(frame, [frame.gray.buffer]);
    });
  }

  // Compare the same numbered wires, even if a hand hides one end of
  // the neck in another sample. Work in pixels so portrait videos and
  // diagonally held guitars get the same allowance for player motion.
  function agrees(a, b, video) {
    const first = Math.max(a.firstFret, b.firstFret);
    const last = Math.min(a.lastFret, b.lastFret);
    if (last - first < 4) return false;
    const distance = (p, q) => Math.hypot((p.x - q.x) * video.videoWidth, (p.y - q.y) * video.videoHeight);
    function axis({ points: [p, q, r, s], wires, firstFret }) {
      const start = distance(p, q);
      const end = distance(r, s);
      function at(fret) {
        const w = wires[fret - firstFret];
        const t = (w * start) / (w * start + (1 - w) * end);
        return {
          x: ((p.x + q.x) * (1 - t) + (r.x + s.x) * t) / 2,
          y: ((p.y + q.y) * (1 - t) + (r.y + s.y) * t) / 2
        };
      }
      return { width: (start + end) / 2, first: at(first), last: at(last) };
    }
    const x = axis(a);
    const y = axis(b);
    const tolerance = Math.min(x.width, y.width) * 0.85;
    return (
      Math.abs(x.width - y.width) < tolerance &&
      distance(x.first, y.first) < tolerance &&
      distance(x.last, y.last) < tolerance
    );
  }

  function selectFrame(hits, video) {
    // A second view is worth a few strong wires. A fleeting or rapidly
    // moving instrument can still win on a clear individual frame.
    let best = null;
    for (const hit of hits) {
      const repeated = hits.some(other => other !== hit && agrees(hit, other, video));
      if (!repeated && hit.score < 10) continue;
      const rank = hit.score + (repeated ? 4 : 0);
      if (!best || rank > best.rank) best = { hit, rank, repeated };
    }
    return best;
  }

  window.ChoralimDetectNeck = async (media, { current = false, signal } = {}) => {
    if (signal?.aborted || !window.ChoralimNeckStrips) return null;
    const stop = new AbortController();
    const cancel = () => stop.abort();
    const timer = setTimeout(cancel, 5000);
    signal?.addEventListener("abort", cancel);
    let video, worker, selected;
    const hits = [];
    try {
      worker = detector();
      if (!current && media.src) {
        video = document.createElement("video");
        video.muted = true;
        video.playsInline = true;
        video.preload = "auto";
        const ready = waitFor(video, "loadedmetadata", stop.signal);
        video.src = media.src;
        await ready;
        if (!Number.isFinite(video.duration) || !video.duration) return null;
      }
      const times = video
        ? [
            Math.min(0.1, video.duration * 0.1),
            Math.min(2, video.duration * 0.25),
            Math.min(4, video.duration * 0.5)
          ]
        : [media.currentTime || 0];
      if (video) {
        // Only pay for later seeks if the opening samples are inconclusive.
        // Keep the existing deadline for the whole scan, including retries.
        const tail = (video.duration - times[2]) / 3;
        if (tail >= 0.1) times.push(times[2] + tail, times[2] + 2 * tail);
      }
      for (const [index, time] of times.entries()) {
        if (stop.signal.aborted) break;
        if (index >= 3 && selected?.repeated) break;
        if (video) {
          const seek = waitFor(video, "seeked", stop.signal);
          video.currentTime = time;
          await seek;
          if (video.error || video.seeking || video.readyState < 2) continue;
        }
        if (stop.signal.aborted) break;
        const frame = luminance(video || media);
        if (!frame) continue;
        const result = await analyze(worker, frame, stop.signal);
        if (result) {
          hits.push({ ...result, timeSec: time });
          if (video) selected = selectFrame(hits, video);
        }
      }
    } catch {
      /* Decoding and worker failures leave manual mapping available. */
    } finally {
      clearTimeout(timer);
      signal?.removeEventListener("abort", cancel);
      worker?.terminate();
      if (video) {
        video.removeAttribute("src");
        video.load();
      }
    }
    if (signal?.aborted || !hits.length) return null;
    return video ? (selected?.hit ?? null) : hits[0];
  };
})();
