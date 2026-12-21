// SPDX-License-Identifier: Apache-2.0
// Local candidate generation only. Wire spacing and orientation are checked
// separately before a candidate may be used as a neck map.
(() => {
  "use strict";
  window.ChoralimNeckStrips = function (gray, width, height) {
    const degrees = Math.PI / 180;
    const cosine = Float64Array.from({ length: 180 }, (_, i) => Math.cos(i * degrees));
    const sine = Float64Array.from({ length: 180 }, (_, i) => Math.sin(i * degrees));

    const size = width * height;
    if (!Number.isInteger(width) || !Number.isInteger(height) || width < 32 || height < 32 ||
        Math.max(width, height) > 1024 || gray?.length !== size) return [];
    const diagonal = Math.ceil(Math.hypot(width, height)) + 2;
    const stride = 2 * diagonal + 1;
    const votes = new Float32Array(stride * 180);
    const gx = new Int16Array(size), gy = new Int16Array(size);
    // Vote only around each Sobel edge's tangent. Saturation keeps a sharp
    // video border from dominating several subtler, parallel string edges.
    for (let y = 1; y < height - 1; ++y) {
      for (let x = 1, i = y * width + 1; x < width - 1; ++x, ++i) {
        const a = i - width, b = i + width;
        const dx = gray[a + 1] - gray[a - 1] + 2 * (gray[i + 1] - gray[i - 1]) + gray[b + 1] - gray[b - 1];
        const dy = gray[b + 1] - gray[a + 1] + 2 * (gray[b] - gray[a]) + gray[b - 1] - gray[a - 1];
        gx[i] = dx;
        gy[i] = dy;
        const strength = dx * dx + dy * dy;
        if (strength < 1600) continue;
        const weight = Math.min(1, Math.sqrt(strength) / 140);
        const angle = Math.round(Math.atan2(-dx, dy) / degrees);
        for (let d = -12; d <= 12; d++) {
          const k = (angle + d + 360) % 180;
          const rho = Math.round(y * cosine[k] - x * sine[k]);
          votes[k * stride + diagonal + rho] += weight;
        }
      }
    }
    const minimum = Math.max(50, Math.min(width, height) * .18);
    const peaks = [];
    for (let k = 0; k < 180; k++) {
      const off = k * stride + diagonal;
      for (let r = 2 - diagonal; r < diagonal - 2; ++r) {
        const i = off + r;
        if (votes[i] < minimum * .16 || votes[i] < votes[i - 1] || votes[i] <= votes[i + 1]) continue;
        const score = votes[i] + .65 * (votes[i - 1] + votes[i + 1]);
        peaks.push({ k, r, score });
      }
    }
    peaks.sort((a, b) => b.score - a.score);

    // Find supported segments along each infinite line, allowing for
    // occlusions by a fretting hand. Refine the angle against nearby edges.
    const lines = [];
    for (const peak of peaks.slice(0, 260)) {
      const { k, r } = peak;
      const u = cosine[k], v = sine[k];
      const cx = width / 2, cy = height / 2;
      const offset = r - (cy * u - cx * v);
      if (lines.some(l => Math.abs(l.u * v - l.v * u) < .021 &&
        Math.abs(offset - l.offset * Math.sign(u * l.u + v * l.v)) < 4)) continue;
      const x0 = cx - v * offset, y0 = cy + u * offset;
      let start = Infinity, end = -Infinity, count = 0;
      let w = 0, wt = 0, wd = 0, wtt = 0, wtd = 0;
      for (let t = -diagonal / 2; t < diagonal / 2; t += 2) {
        const x = x0 + t * u, y = y0 + t * v;
        if (x < 3 || x >= width - 3 || y < 3 || y >= height - 3) continue;
        let best = 0, delta = 0;
        for (let j = -2; j <= 2; ++j) {
          const xx = Math.round(x - v * j), yy = Math.round(y + u * j);
          const i = yy * width + xx;
          const strength = Math.abs(gy[i] * u - gx[i] * v) - 1.7 * Math.abs(gx[i] * u + gy[i] * v);
          if (strength > best) {
            best = strength;
            delta = (yy - y) * u - (xx - x) * v;
          }
        }
        if (best < 40) continue;
        const s = Math.min(1, best / 140);
        start = Math.min(start, t);
        end = t;
        count++;
        w += s;
        wt += s * t;
        wd += s * delta;
        wtt += s * t * t;
        wtd += s * t * delta;
      }
      if (end - start < minimum || count < minimum / 5) continue;
      const slope = (w * wtd - wt * wd) / (w * wtt - wt * wt);
      const shift = (wd - slope * wt) / w;
      const point = t => ({ x: x0 + t * u - v * (shift + slope * t), y: y0 + t * v + u * (shift + slope * t) });
      lines.push({ u, v, offset, point, start, end, w });
      if (lines.length === 80) break;
    }
    const strips = [];
    // A row of transverse highlights often locates a fretboard even when
    // fingers hide an outer edge. Rectify small areas around the strongest
    // string edges, then follow bright ridges crossing them at a slight skew.
    function followWires(l) {
      const { u, v } = l;
      const columns = Math.ceil(l.end - l.start);
      const margin = Math.min(120, Math.floor(columns * .22)) >> 1;
      const size = (2 * margin + 1) * columns;
      const texture = new Float32Array(size);
      const off = Math.round(1.8 * u) + width * Math.round(1.8 * v);
      for (let t = 0; t < columns; ++t) {
        const p = l.point(t + l.start);
        for (let s = -margin; s <= margin; ++s) {
          const x = Math.round(p.x - 2 * s * v), y = Math.round(p.y + 2 * s * u);
          if (x < 2 || x >= width - 2 || y < 2 || y >= height - 2) continue;
          const i = x + width * y;
          texture[(s + margin) * columns + t] =
            Math.min(2, Math.max(0, (gray[i] - .5 * (gray[i - off] + gray[i + off]) - 8) / 24));
        }
      }
      const wires = [];
      for (let t = 0; t < columns; ++t) {
        let best = null;
        for (let skew = -5; skew <= 5; ++skew) {
          let support = 0, low = 0, high = 0;
          for (let dir = -1; dir <= 1; dir += 2) {
            let gap = 0;
            for (let s = 1; s <= margin; ++s) {
              const x = t + Math.round(dir * s * skew / 6);
              if (x <= 0 || x >= columns - 1) break;
              const i = (margin + s * dir) * columns + x;
              const val = Math.max(texture[i], .8 * texture[i - 1], .8 * texture[i + 1]);
              if (val < .4) {
                if (++gap > 3) break;
              } else {
                gap = 0;
                support += val;
                if (dir < 0) low = -2 * s;
                else high = 2 * s;
              }
            }
          }
          if (support >= 8 && high - low >= 14 && (!best || support > best.support))
            best = { t, support, low, high, skew };
        }
        if (best) wires.push(best);
      }
      wires.sort((a,b) => b.support-a.support);
      const selected = [];
      for (const wire of wires) {
        if (selected.some(b => Math.abs(wire.t - b.t) <= 5)) continue;
        selected.push(wire);
        if (selected.length === 28) break;
      }
      selected.sort((a, b) => a.t - b.t);
      if (selected.length < 5) return;
      // Fit both boundaries together, resisting background lines and
      // inlays. Each wire casts at most one vote for a proposed trapezoid.
      let best = 0, group;
      for (let i = 0; i < selected.length; ++i) {
        const a = selected[i];
        for (let j = i + 1; j < selected.length; ++j) {
          const b = selected[j];
          const length = b.t - a.t;
          if (length < minimum * .7 || Math.abs(a.high - b.high) + Math.abs(a.low - b.low) > length * .24) continue;
          const fit = [];
          let score = 0;
          for (const wire of selected) {
            const f = (wire.t - a.t) / length;
            const low = a.low + f * (b.low - a.low);
            const high = a.high + f * (b.high - a.high);
            const err = Math.abs(wire.low - low) + Math.abs(wire.high - high);
            const shear = Math.abs(wire.skew - a.skew - f * (b.skew - a.skew));
            const tolerance = 6 + .14 * (high - low);
            if (err > tolerance || shear > 2) continue;
            score += Math.min(wire.support, 50) * (1 - .5 * err / tolerance) * (1 - .25 * shear);
            fit.push(wire);
          }
          if (score > best && fit.length >= 5) {
            best = score;
            group = fit;
          }
        }
      }
      if (!group) return;
      // Regress both edges and the skew of the wires in local coordinates.
      const fit = key => {
        let x = 0, y = 0, xx = 0, xy = 0;
        for (const wire of group) {
          x += wire.t;
          y += wire[key];
          xx += wire.t * wire.t;
          xy += wire.t * wire[key];
        }
        const n = group.length;
        const slope = (xy * n - x * y) / (xx * n - x * x);
        return t => (y - slope * x) / n + slope * t;
      };
      const lo = fit("low"), hi = fit("high"), slope = fit("skew");
      const flip = (Math.abs(u) >= Math.abs(v) ? u : v) < 0;
      if (flip) group.reverse();
      const first = group[0].t, last = group[group.length - 1].t;
      const d0 = hi(first) - lo(first), d1 = hi(last) - lo(last);
      const length = Math.abs(last - first);
      if (length < minimum || Math.min(d0, d1) < 12 || Math.max(d0, d1) > length * .57 ||
          Math.abs(d0 - d1) > .35 * (d0 + d1)) return;
      const point = (t, s) => {
        const p = l.point(l.start + t + slope(t) * s / 12);
        return { x: p.x - s * v, y: p.y + s * u };
      };
      const wire = t => {
        const a = point(t, lo(t)), b = point(t, hi(t));
        return flip ? [b, a] : [a, b];
      };
      // Include the first and last observed wires in the profile. Slight
      // extrapolation lets the fitter sample both sides of their highlights.
      const extend = (t, direction, distance) => {
        for (let amount = distance; amount >= 1; amount *= .75) {
          const pair = wire(t + amount * direction);
          if (pair.every(p => p.x >= 0 && p.x < width && p.y >= 0 && p.y < height)) return pair;
        }
        return wire(t);
      };
      const direction = flip ? -1 : 1;
      const pad = .22 * (d0 + d1);
      const points = [...extend(first, -direction, pad), ...extend(last, direction, pad)];
      const score = 1.8 * best * Math.sqrt(length / columns);
      strips.push({ points, score });
    }
    // Many adjacent Hough peaks describe one physical string. Keep a few
    // samples per neighborhood while still exploring weaker orientations.
    const seeds = [];
    for (const l of lines) {
      const nearby = seeds.filter(s => Math.abs(s.u * l.v - s.v * l.u) < .09 &&
        Math.abs(l.offset - s.offset * Math.sign(s.u * l.u + s.v * l.v)) < 24);
      if (nearby.length >= 4) continue;
      seeds.push(l);
      followWires(l);
      if (seeds.length >= 20) break;
    }
    for (let i = 0; i < lines.length; i++) {
      const a = lines[i];
      for (let j = i + 1; j < lines.length; j++) {
        const b = lines[j];
        if (Math.abs(a.u * b.v - a.v * b.u) > .12) continue;
        const along = p => (p.x - width / 2) * a.u + (p.y - height / 2) * a.v;
        const b0 = along(b.point(b.start)), b1 = along(b.point(b.end));
        let t0 = Math.max(a.start, Math.min(b0, b1));
        let t1 = Math.min(a.end, Math.max(b0, b1));
        const length = t1 - t0;
        if (length < minimum) continue;
        const pointB = t => b.point(b.start + (t - b0) / (b1 - b0) * (b.end - b.start));
        const cross = t => {
          const p = pointB(t), q = a.point(t);
          return a.u * (p.y - q.y) - a.v * (p.x - q.x);
        };
        const d0 = cross(t0), d1 = cross(t1);
        const span = Math.abs(d0 + d1) / 2;
        if (d0 * d1 <= 0 || span < 14 || span > length * .42 || span < length * .025 ||
            Math.abs(d0 - d1) > .65 * span) continue;
        const flip = (Math.abs(a.u) >= Math.abs(a.v) ? a.u : a.v) < 0;
        if (flip) [t0, t1] = [t1, t0];
        const points = [a.point(t0), pointB(t0), a.point(t1), pointB(t1)];
        if ((d0 < 0) !== flip) {
          [points[0], points[1]] = [points[1], points[0]];
          [points[2], points[3]] = [points[3], points[2]];
        }
        const score = Math.sqrt(a.w * b.w) * length / Math.sqrt((a.end - a.start) * (b.end - b.start));
        strips.push({ points, score });
      }
    }
    return strips.sort((a, b) => b.score - a.score).slice(0, 100);
  };
})();
