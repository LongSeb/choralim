// SPDX-License-Identifier: Apache-2.0
// The take transport owns time and audio. The video is a silent follower.
(() => {
  "use strict";

  const names = ["C", "C♯", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"];
  const name = midi => names[(midi % 12 + 12) % 12] + (Math.floor(midi / 12) - 1);
  const clamp = (n, min, max) => Math.max(min, Math.min(n, max));
  const text = (el, value) => { if (el.textContent !== value) el.textContent = value; };
  const place = (el, x, y) => {
    el.style.left = x * 100 + "%";
    el.style.top = y * 100 + "%";
  };

  function lowerBound(items, field, time) {
    let lo = 0, hi = items.length;
    while (lo < hi) {
      const mid = (lo + hi) >>> 1;
      if (items[mid][field] < time) lo = mid + 1;
      else hi = mid;
    }
    return lo;
  }

  function bendLabel(n) {
    if (!(Number.isFinite(n.bendSemitones) && n.bendSemitones > 0)) return n.technique === "b" ? "Bend" : "";
    return "Bend +" + Number(n.bendSemitones.toFixed(1)) + " st";
  }

  function createScope(panel, skeleton) {
    panel.innerHTML = `
      <div class="perf-pitch">
        <div class="perf-meter">
          <span class="perf-label"></span><strong>—</strong><span class="perf-hz"></span>
        </div>
        <div class="perf-plot" aria-hidden="true">
          <span></span><span></span><span></span>
          <svg viewBox="0 0 1000 100" preserveAspectRatio="none">
            <path vector-effect="non-scaling-stroke"/>
          </svg>
          <i hidden></i>
        </div>
      </div>
      <div class="perf-tab" role="img" hidden>
        <div class="perf-strings"></div>
        <div class="perf-lanes"><div class="perf-cursor"></div></div>
      </div>`;
    const [pitch, tab] = panel.children;
    const [meter, plot] = pitch.children;
    const [label, note, frequency] = meter.children;
    const lines = plot.querySelectorAll("span");
    const path = plot.querySelector("path");
    const point = plot.querySelector("i");
    const [strings, lanes] = tab.children;
    const cells = new Map();
    const history = [];
    let inputNotes, inputStrings, tuning = [], notes = [], longest = 0;
    let takeId, lastPosition, lastA4, lastPhase;

    // Rebuild the sorted index only when the bridge supplies a new score.
    function index(take) {
      inputStrings = take.strings;
      inputNotes = take.notes;
      tuning = [...(inputStrings || [])].sort((a, b) => a.stringNumber - b.stringNumber);
      notes = (inputNotes || []).filter(n => tuning[n.stringNumber - 1] &&
        Number.isFinite(n.onsetSec) && n.offsetSec > n.onsetSec).sort((a, b) => a.onsetSec - b.onsetSec);
      longest = notes.reduce((max, n) => Math.max(max, n.offsetSec - n.onsetSec), 0);
      strings.replaceChildren();
      for (const s of tuning) {
        const row = document.createElement("span");
        row.textContent = name(s.midiNote);
        strings.append(row);
      }
      for (const cell of cells.values()) cell.remove();
      cells.clear();
      tab.hidden = !notes.length;
    }

    function trace(samples, current, hz, live, bend = null) {
      text(label, live ? "Live pitch" : bend?.measured ? "Bend pitch" : "Tab pitch");
      text(note, current == null ? "—" : name(Math.round(current)));
      text(frequency, bend?.label || (current == null ? (live ? "Play a note" : "Rest") : hz.toFixed(1) + " Hz"));
      let low = Infinity, high = -Infinity;
      for (const { midi } of samples) {
        low = Math.min(low, midi);
        high = Math.max(high, midi);
      }
      const centre = samples.length ? Math.round((low + high) / 2) : 0;
      const range = Math.max(2, Math.ceil(Math.max(centre - low, high - centre)));
      const y = midi => 50 - 48 * (midi - centre) / range;
      lines.forEach((line, i) => text(line, samples.length ? name(Math.max(0, centre + (1 - i) * range)) : ""));
      let d = "";
      for (const p of samples) {
        d += (p.connect ? "L" : "M") + Math.round(p.x * 1000) + " " + y(p.midi).toFixed(2);
        if (p.end != null) d += "H" + Math.round(p.end * 1000);
      }
      if (path.getAttribute("d") !== d) path.setAttribute("d", d);
      point.hidden = current == null;
      if (!point.hidden) place(point, live ? 1 : 0.38, y(current) / 100);
    }

    function livePitch(hz, a4) {
      const now = Math.floor(performance.now() / 16) * 16;
      const midi = Number.isFinite(hz) && hz > 0 ? 69 + 12 * Math.log2(hz / a4) : null;
      const previous = history[history.length - 1];
      if (previous?.time === now) history.pop();
      history.push({ time: now, midi });
      while (history[0].time < now - 3000) history.shift();
      const samples = [];
      let last;
      for (const p of history) {
        if (p.midi != null) samples.push({
          x: 1 - (now - p.time) / 3000, midi: p.midi,
          connect: last?.midi != null && p.time - last.time < 150
        });
        last = p;
      }
      trace(samples, midi, hz, true);
    }

    // Plot only the visible part of each measured bend. A missing period
    // breaks the line instead of connecting two unrelated pitch estimates.
    function bendTrace(n, base, start, span, position, samples) {
      const step = n.bendStepSec;
      const values = n.bendCents;
      const at = i => Number.isFinite(values[i]) ? base + values[i] / 100 : null;
      const first = Math.max(0, Math.ceil((start - n.onsetSec) / step));
      const end = Math.min(n.offsetSec, start + span);
      let connect = false;
      for (let i = first; i < values.length; ++i) {
        const time = n.onsetSec + i * step;
        if (time >= end) break;
        const midi = at(i);
        if (midi != null) samples.push({ x: (time - start) / span, midi, connect });
        connect = midi != null;
      }
      const index = (position - n.onsetSec) / step;
      const i = Math.floor(index);
      const current = at(i), next = at(i + 1);
      if (current == null || next == null) return current;
      return current + (next - current) * (index - i);
    }

    function score(position, a4, live) {
      const width = lanes.clientWidth || 480;
      const span = clamp(width / 200, 0.65, 6);
      const cursor = 0.38;
      const start = position - cursor * span;
      const visible = new Set(), active = [], samples = [], lastX = [];
      const sounding = [];
      let current = null, bend = null;
      for (let i = lowerBound(notes, "onsetSec", start - longest); i < notes.length; ++i) {
        const n = notes[i];
        if (n.onsetSec > start + span) break;
        if (n.offsetSec < start) continue;
        const dead = n.technique === "x";
        const playing = n.onsetSec <= position && n.offsetSec > position;
        const rise = dead ? "" : bendLabel(n);
        const row = n.stringNumber - 1;
        const x = (n.onsetSec - start) / span;
        if (!dead && !live) {
          const midi = tuning[row].midiNote + n.fret;
          const measured = !!rise && Array.isArray(n.bendCents) && n.bendCents.length > 0 &&
            Number.isFinite(n.bendStepSec) && n.bendStepSec > 0;
          const played = measured ? bendTrace(n, midi, start, span, position, samples) : midi;
          if (!measured) samples.push({ x: Math.max(0, x), end: Math.min(1, (n.offsetSec - start) / span), midi });
          if (playing) {
            if (current == null || (played != null && played > current)) {
              current = played;
              bend = rise ? { label: rise, measured } : null;
            }
            sounding.push({ note: n, pitch: name(midi), bend: rise });
          }
        }
        if (playing) active.push("String " + n.stringNumber + (dead ? " muted" :
          ", fret " + n.fret + (rise ? ", " + rise : "")));
        if (!playing && x < 0) continue;
        // Give a sustained fret and its next attack separate, legible numerals.
        const at = playing ? cursor : Math.max(x, (lastX[row] ?? -1) + 21 / width);
        if (at > 1) continue;
        lastX[row] = at + (rise ? 7 / width : 0);
        visible.add(n);
        let cell = cells.get(n);
        if (!cell) {
          cell = document.createElement("span");
          cell.textContent = dead ? "x" : String(n.fret) + (rise ? "b" : "");
          cell.classList.toggle("uncertain", !dead && !n.edited && n.confidence < 0.85);
          cells.set(n, cell);
          lanes.append(cell);
        }
        cell.classList.toggle("current", playing);
        cell.classList.toggle("past", n.offsetSec <= position);
        place(cell, at, row / (tuning.length - 1 || 1));
      }
      for (const [n, cell] of cells) {
        if (!visible.has(n)) { cell.remove(); cells.delete(n); }
      }
      const summary = active.join(". ") || "No active notes";
      if (tab.getAttribute("aria-label") !== summary) tab.setAttribute("aria-label", summary);
      // Use the edited audio timeline for notes. Only the pose follows
      // presented movie frames, which can be delayed or from a splice.
      skeleton?.sounding(sounding);
      if (!live) trace(samples, current, current == null ? null : a4 * 2 ** ((current - 69) / 12), false, bend);
    }

    return function render(take, hz, reference, force) {
      const a4 = Number.isFinite(reference) && reference > 0 ? reference : 440;
      const live = take.phase === "recording" || take.phase === "empty" || !take.notes?.length;
      const position = (take.phase === "recording" ? take.durationSec : take.positionSec) || 0;
      const changed = take.takeId !== takeId || take.phase !== lastPhase || a4 !== lastA4;
      if (changed) history.length = 0;
      if (take.notes !== inputNotes || take.strings !== inputStrings) index(take);
      else if (!force && !live && !changed && lastPosition === position) return;
      takeId = take.takeId;
      lastPhase = take.phase;
      lastA4 = a4;
      lastPosition = position;
      if (live) livePitch(hz, a4);
      if (notes.length) score(position, a4, live);
      else skeleton?.sounding([]);
    };
  }

  const fretPosition = fret => 1 - 2 ** (-fret / 12);
  const distance = (a, b) => Math.hypot(a.x - b.x, a.y - b.y);
  const between = (a, b, t) => ({
    x: (1 - t) * a.x + t * b.x, y: (1 - t) * a.y + t * b.y
  });
  const inFrame = p => p && Number.isFinite(p.x) && Number.isFinite(p.y) &&
    p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1;

  // The four corners run high to low on each wire. Signed areas of the
  // opposite triangles are the homogeneous weights of a projected rectangle.
  // A sign change means the outline folds over itself (either orientation is OK).
  const area = (p, q, r) => (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
  function neckWeights([a, b, c, d]) {
    const weights = [area(b, d, c), area(a, d, c), area(a, b, d), area(a, b, c)];
    return weights.every(w => Math.abs(w) > 0.00001 && w * weights[0] > 0) ? weights : null;
  }

  // Wire positions are measured on the physical neck. The preview and
  // fingertip estimator both project them through the same quadrilateral.
  function standardWires(first, last) {
    const start = fretPosition(first), span = fretPosition(last) - start;
    return Array.from({ length: last - first + 1 }, (_, i) => (fretPosition(first + i) - start) / span);
  }

  function projectEdge(points, weights, i, j, t) {
    return between(points[i], points[j], t * weights[j] / ((1 - t) * weights[i] + t * weights[j]));
  }

  function alongNeck([a, b, c, d], p) {
    const u = area(a, b, p) / area(a, b, d);
    return u / (u + area(a, p, c) / area(a, d, c) + area(p, b, c) / area(b, d, c));
  }

  function drawNeck(svg, points, first, last, strings, wires, selected = -1) {
    svg.replaceChildren();
    function add(tag, attrs) {
      const el = document.createElementNS(svg.namespaceURI, tag);
      for (const [key, value] of Object.entries(attrs)) el.setAttribute(key, value);
      svg.append(el);
    }
    const pct = v => v * 100 + "%";
    const line = (a, b, kind) => add("line", {
      x1: pct(a.x), y1: pct(a.y), x2: pct(b.x), y2: pct(b.y), class: kind
    });
    if (points.length === 4) {
      const w = neckWeights(points);
      const edge = (i, j, t) => projectEdge(points, w, i, j, t);
      for (let i = 1; i < strings - 1; ++i) {
        const t = i / (strings - 1);
        line(edge(0, 1, t), edge(2, 3, t), "neck-string");
      }
      (wires || standardWires(first, last)).forEach((t, index) => {
        const a = edge(0, 2, t), b = edge(1, 3, t);
        const interior = index > 0 && index < last - first;
        const active = index === selected ? " is-selected" : "";
        line(a, b, (interior ? "neck-wire" : "neck-edge") + active);
        if (interior && !svg.classList.contains("neck-preview"))
          add("rect", { x: pct(a.x), y: pct(a.y), width: 5, height: 5, class: "neck-grip" + active });
      });
      line(points[1], points[3], "neck-edge");
    }
    if (points.length >= 2 && points.length < 4) line(points[0], points[1], "neck-edge");
    if (points.length >= 3) line(points[0], points[2], "neck-edge");
    for (const p of points) add("circle", { cx: pct(p.x), cy: pct(p.y), r: 4 });
  }

  function copyNeck(neck) {
    if (!neck) return null;
    const { x0, y0, x12, y12, points, firstFret, lastFret, timeSec, wires } = neck;
    const line = [x0, y0, x12, y12].every(Number.isFinite) ? { x0, y0, x12, y12 } : null;
    if (Array.isArray(points) && points.length === 4 && [...points].every(inFrame) &&
        Number.isInteger(firstFret) && Number.isInteger(lastFret) &&
        firstFret >= 0 && firstFret < lastFret && lastFret <= 24 && neckWeights(points)) {
      const [a, b, c, d] = points;
      const result = line || centerLine(between(a, b, 0.5), between(c, d, 0.5), firstFret, lastFret);
      if (Array.isArray(wires) && wires.length === lastFret - firstFret + 1 &&
          wires[0] === 0 && wires[wires.length - 1] === 1 &&
          [...wires].every((u, i) => Number.isFinite(u) && (!i || u > wires[i - 1])))
        result.wires = [...wires];
      return Object.assign(result, { firstFret, lastFret, points: points.map(({ x, y }) => ({ x, y })),
        timeSec: Number.isFinite(timeSec) && timeSec >= 0 && timeSec <= 300 ? timeSec : 0 });
    }
    return line;
  }

  // Keep the legacy line even when the nut is outside the camera frame.
  function centerLine(a, b, first, last) {
    const start = fretPosition(first);
    const span = fretPosition(last) - start;
    const nut = between(a, b, -start / span);
    const octave = between(a, b, (0.5 - start) / span);
    return { x0: nut.x, y0: nut.y, x12: octave.x, y12: octave.y };
  }

  window.ChoralimPerformance = function (root, canTrack = true) {
    root.classList.add("performance-view");
    root.innerHTML = `
      <div class="perf-media" hidden>
        <div class="perf-screen">
          <div class="perf-frame">
            <video muted playsinline preload="auto" aria-label="Performance video"></video>
            <img hidden alt="Live camera preview" draggable="false">
            <button type="button" class="perf-target" hidden>
              <svg class="neck-grid" aria-hidden="true"></svg><i class="perf-cross"></i>
            </button>
            <i class="perf-marker" hidden></i>
            <svg class="neck-grid neck-preview" aria-hidden="true" hidden></svg>
          </div>
          <label class="perf-scrub" hidden>Preview
            <input type="range" value="0" min="0" step="0.04" aria-label="Choose a video frame before transcribing">
            <output class="mono">0.0 s</output>
          </label>
          <div class="perf-message" role="status"></div>
          <button type="button" class="perf-retry" hidden>Resume video</button>
        </div>
        <div class="perf-tools">
          <span class="perf-hand mono" hidden></span>
          <span class="perf-step" role="status"></span>
          <div class="neck-options" hidden>
            <select class="perf-origin" aria-label="First visible fret wire"></select>
            <span>to</span>
            <select class="neck-end" aria-label="Second visible fret wire"></select>
            <select class="neck-mode" aria-label="Mapping method">
              <option value="corners">4 corners</option>
              <option value="quick">2 centers</option>
            </select>
            <select class="neck-adjust" aria-label="Adjust grid or individual fret with arrow keys" hidden></select>
          </div>
          <div class="neck-actions" hidden>
            <button type="button" class="neck-zoom" aria-pressed="false" aria-keyshortcuts="z"
              title="Zoom to the neck or the selected wire (Z)" hidden>Zoom</button>
            <button type="button" class="neck-undo" title="Undo last point (Backspace)">Undo</button>
            <button type="button" class="neck-reset">Reset</button>
            <button type="button" class="neck-apply" hidden>Apply</button>
          </div>
          <button type="button" class="perf-map" hidden>Map neck</button>
          <button type="button" class="neck-forget" title="Stop using this camera map for future takes" hidden>Forget map</button>
          <button type="button" class="neck-detect" title="Find the fretboard in this frame" hidden>Find neck</button>
        </div>
      </div>
      <div class="perf-scope mono"></div>`;
    const [media, panel] = root.children;
    const [screen, tools] = media.children;
    const [frame, scrub, message, retry] = screen.children;
    const [seek, stamp] = scrub.children;
    const [movie, image, target, marker, alignment] = frame.children;
    const [grid, cross] = target.children;
    const [hand, step, options, actions, map, forget, detect] = tools.children;
    const [origin, , endWire, method, adjust] = options.children;
    const [zoom, undo, reset, apply] = actions.children;
    const zoomed = () => screen.classList.contains("is-zoomed");
    const skeleton = window.ChoralimHand?.(frame, movie, tools);
    for (let fret = 0; fret <= 24; ++fret) {
      if (fret < 24) origin.add(new Option(fret ? "Fret " + fret : "Nut (0)", fret));
      if (fret > 0) endWire.add(new Option("Fret " + fret, fret));
    }
    options.title = "Choose two visible wires as far apart as possible.";
    origin.title = "Change the starting fret to shift the wire numbers together.";
    endWire.title = "Change the ending fret to fit more or fewer frets in the mapped span.";
    adjust.title = "Choose a wire, then use arrow keys to move it. Hold Shift for larger steps.";
    const render = createScope(panel, skeleton);
    let mode, take = {}, liveHz, reference;
    let blob, url, offset = 0, hints = [], attempt = null;
    let calibration = null, points = [], wires, cursor, frameTime;
    let reviewingMovie = false, detection = null, automatic = false, detectionMessage = "";
    let cameraAttempts = 0, retryAfter = 0;
    const edits = [];
    // Only committed camera geometry survives preview teardown. Imported movies
    // and past takes each own their own map. No frames or device access persist.
    let cameraMap = null, cameraAspect = 0, cameraAuto = false;
    let adjustment = null, dragged = false;
    let ready = false, reviewTime = 0;
    movie.muted = true;
    movie.playsInline = true;

    const sourceTime = () => Number.isFinite(take.sourceSec) ? take.sourceSec : take.positionSec || 0;

    // Native transport reports the audio clock at about 30 Hz. Calibration,
    // layout and command messages can replay the same snapshot in between.
    // Let the decoder present frames continuously and sample drift only on
    // fresh transport reports. Seeking every late block can starve WebKit.
    let clock = null, frameRequest = null, pendingSeek = null, parked = null;

    // Muting alone leaves WebKit waiting for the embedded audio device.
    // Its track list is populated by loadeddata on imported MP4 files.
    movie.addEventListener("loadeddata", () => {
      for (const track of Array.from(movie.audioTracks || [])) track.enabled = false;
    });

    function followFrames() {
      if (frameRequest !== null || !movie.requestVideoFrameCallback) return;
      frameRequest = movie.requestVideoFrameCallback((_, frame) => {
        frameRequest = null;
        if (!clock || movie.paused) return;
        showHand(true, frame.mediaTime + offset);
        followFrames();
      });
    }

    function pause() {
      clock = null;
      if (frameRequest !== null) movie.cancelVideoFrameCallback?.(frameRequest);
      frameRequest = null;
      if (!movie.paused || attempt) movie.pause();
      attempt = null;
    }

    function jump(dest) {
      // Finish decoding the current target before servicing the most recent
      // scrub or splice. A long GOP can take many transport ticks to seek.
      pendingSeek = null;
      if (Math.abs(movie.currentTime - dest) <= 0.001) return;
      if (movie.seeking) pendingSeek = dest;
      else movie.currentTime = dest;
    }

    movie.addEventListener("seeked", () => {
      if (pendingSeek !== null) jump(clock ? clock.dest : pendingSeek);
    });

    function advance(dest) {
      const now = performance.now();
      const position = take.positionSec || 0;
      const elapsed = clock ? (now - clock.at) / 1000 : 0;
      const delta = clock ? dest - clock.dest : 0;
      const cut = clock && Math.abs(delta - (position - clock.position)) > 0.08;
      if (!clock || clock.id !== take.takeId || cut || delta < -0.03 || delta > elapsed * (movie.playbackRate || 1) + 0.25) {
        clock = { id: take.takeId, dest, position, at: now, settle: now + 300 };
        jump(dest);
        return;
      }
      if (!delta) return;
      Object.assign(clock, { dest, position, at: now });
      if (attempt || movie.seeking || movie.paused || movie.readyState < 2 || now < clock.settle)
        return;

      // WebKit can stall when playbackRate changes. Wait for drift to persist
      // across several reports before seeking, then allow time to recover.
      const error = dest - movie.currentTime;
      if (Math.abs(error) < 0.08) {
        clock.drift = null;
        return;
      }
      if (!clock.drift || Math.sign(clock.drift.error) !== Math.sign(error)) {
        clock.drift = { at: now, error };
        return;
      }
      if (now - clock.drift.at < 140) return;
      clock.drift = null;
      clock.settle = now + 2500;
      // Aim at the next presentation, not a frame that has already passed.
      if (dest < movie.duration - 0.25) jump(dest + 1 / 30);
    }

    function sync() {
      if (!blob || root.hidden || media.hidden || !image.hidden || !ready || !target.hidden) {
        parked = pendingSeek = null;
        pause();
        return;
      }
      // Camera offset is the delay between audio start and the first video frame.
      const time = take.phase === "empty" ? reviewTime : sourceTime() - offset;
      const end = Number.isFinite(movie.duration) ? movie.duration : Infinity;
      const play = take.playing && time >= 0 && time < end;
      const dest = clamp(time, 0, end);
      if (!play) {
        pause();
        if (parked !== dest) jump(dest);
        parked = dest;
        return;
      }
      parked = null;
      const speed = take.playback?.speed ?? 1;
      if (movie.playbackRate !== speed) movie.playbackRate = speed;
      advance(dest);
      // The last video frame can precede the final audio block. Calling
      // play() on an ended element would restart it at the beginning.
      if (movie.ended) return;
      followFrames();
      if (!movie.paused || attempt || !retry.hidden) return;
      const request = movie.play();
      attempt = request;
      request?.catch(() => {
        if (attempt === request) retry.hidden = false;
      }).finally(() => { if (attempt === request) attempt = null; });
    }

    let lastHint;
    function showHand(force = false, t = sourceTime()) {
      if (skeleton?.draw(t, ready && image.hidden && target.hidden && !media.hidden && !root.hidden)) {
        lastHint = null;
        marker.hidden = hand.hidden = true;
        return;
      }
      const i = lowerBound(hints, "timeSec", t);
      const before = hints[i - 1], after = hints[i];
      const nearest = !after || (before && t - before.timeSec <= after.timeSec - t) ? before : after;
      const h = ready && target.hidden && image.hidden && nearest && Math.abs(t - nearest.timeSec) <= 0.25
        ? nearest : null;
      if (!force && h === lastHint) return;
      lastHint = h;
      hand.hidden = !h;
      marker.hidden = true;
      if (!h) return;
      text(hand, "Hand ≈ fret " + Math.round(h.fret));
      hand.classList.toggle("uncertain", h.confidence < 0.85);
      if (!calibration) return;
      if (calibration.points && h.fret >= calibration.firstFret && h.fret <= calibration.lastFret) {
        const { points: corners, firstFret, lastFret } = calibration;
        const stops = calibration.wires || standardWires(firstFret, lastFret);
        const i = Math.min(stops.length - 2, Math.floor(h.fret) - firstFret);
        const f = firstFret + i;
        const ratio = (fretPosition(h.fret) - fretPosition(f)) / (fretPosition(f + 1) - fretPosition(f));
        const u = stops[i] + ratio * (stops[i + 1] - stops[i]);
        const w = neckWeights(corners);
        const p = between(projectEdge(corners, w, 0, 2, u), projectEdge(corners, w, 1, 3, u), .5);
        marker.hidden = false;
        return place(marker, p.x, p.y);
      }
      // The 12th fret is halfway along the sounding length.
      const { x0, y0, x12, y12 } = calibration;
      const ratio = 2 * (1 - 2 ** (-h.fret / 12));
      const x = x0 + ratio * (x12 - x0), y = y0 + ratio * (y12 - y0);
      if (x < 0 || x > 1 || y < 0 || y > 1) return;
      marker.hidden = false;
      place(marker, x, y);
    }

    function stopDetection() {
      detection?.controller.abort();
      detection = null;
      detectionMessage = "";
    }

    function canDetect() {
      return canTrack && take.phase === "empty" && target.hidden &&
        (reviewingMovie || !image.hidden) && typeof window.ChoralimDetectNeck === "function";
    }

    function findNeck(current = false) {
      if (!canDetect() || detection || (calibration && !automatic)) return;
      const camera = !image.hidden;
      const job = detection = { controller: new AbortController(), scrubbed: false,
        aspect: camera ? image.naturalWidth / image.naturalHeight : 0 };
      if (camera) {
        ++cameraAttempts;
        retryAfter = performance.now() + 600;
      }
      detectionMessage = "Finding neck…";
      controls();
      job.promise = (async () => {
        let found;
        try {
          found = copyNeck(await window.ChoralimDetectNeck(camera ? image : movie,
            { current: current || camera, signal: job.controller.signal }));
        } catch { /* An unsupported frame must never block recording or import. */ }
        if (job !== detection) return;
        detection = null;
        detectionMessage = "";
        if (canDetect()) {
          if (found?.points) {
            automatic = true;
            calibration = found;
            if (camera) {
              calibration.timeSec = 0;
              rememberCamera(job.aspect);
            } else if (!job.scrubbed) {
              seek.max = Math.max(0, (movie.duration || 300) - 0.04);
              seek.value = found.timeSec;
              updateFrame(found.timeSec);
            }
          } else {
            detectionMessage = calibration ? "Kept previous map" : "Neck unclear · Try another frame";
          }
        }
        controls();
      })();
    }

    detect.addEventListener("click", () => {
      if (!detect.hidden) findNeck(true);
    });

    function alignmentVisible() {
      return target.hidden && !map.hidden && !!calibration &&
        (!image.hidden || (reviewingMovie && Math.abs(reviewTime - calibration.timeSec) < .05));
    }

    function controls() {
      const mapping = !target.hidden;
      root.classList.toggle("is-mapping", mapping);
      const reviewing = take.phase === "empty";
      scrub.hidden = mapping || !reviewing || !ready || !image.hidden || !Number.isFinite(movie.duration);
      if (!scrub.hidden) seek.max = Math.max(0, movie.duration - 0.04);
      const saved = take.phase === "ready" && calibration?.points;
      map.hidden = !ready || !canTrack || (take.phase && !reviewing && !hints.length && !saved);
      map.title = mapping ? "Cancel mapping (Escape)" : saved ? "Review the saved neck map" :
        take.phase === "ready" ? "Adjust the hand marker for playback only" : "Guide string and fret choices";
      const preview = points.length === 4;
      options.hidden = !mapping || (!!points.length && !preview);
      method.hidden = preview;
      adjust.hidden = !preview;
      if (preview) wireChoices();
      actions.hidden = !mapping || !points.length;
      apply.hidden = !preview;
      zoom.hidden = !preview;
      if (!preview && zoomed()) zoomToGrid(false);
      text(map, mapping ? "Cancel" : calibration ? "Edit neck" : "Map neck");
      const showAlignment = alignmentVisible();
      forget.hidden = mapping || map.hidden || !calibration || (image.hidden && !reviewingMovie);
      forget.title = image.hidden ? "Transcribe this movie without a neck map" : "Stop using this camera map for future takes";
      detect.hidden = !ready || !canDetect() || !!detection || (!!calibration && !automatic);
      alignment.toggleAttribute("hidden", !showAlignment);
      if (showAlignment) {
        const { points: corners, firstFret, lastFret, x0, y0, x12, y12 } = calibration;
        if (corners) drawNeck(alignment, corners, firstFret, lastFret, take.strings?.length || 6, calibration.wires);
        else drawNeck(alignment, [{ x: x0, y: y0 }, { x: x12, y: y12 }]);
      } else alignment.replaceChildren();
      if (mapping) guide();
      else text(step, reviewing && canTrack ? detectionMessage || (automatic ?
        "Estimated frets " + calibration.firstFret + "–" + calibration.lastFret : "") : "");
      showHand(true);
      sync();
    }

    function guide() {
      const first = Number(origin.value), last = Number(endWire.value);
      const count = points.length;
      const quick = method.value === "quick";
      const preview = count === 4;
      if (!preview) target.style.cursor = "";
      const fret = count < (quick ? 1 : 2) ? first : last;
      const wire = fret ? "fret " + fret : "nut";
      const strings = take.strings?.length === 7 ? 7 : 6;
      const low = count % 2 === 1;
      const midi = take.strings?.find(s => s.stringNumber === (low ? strings : 1))?.midiNote;
      const pitch = Number.isInteger(midi) ? names[(midi % 12 + 12) % 12] : "E";
      const string = quick ? "Center" : (low ? "Low " : "High ") + pitch;
      const prompt = preview ? (zoomed() ?
        "Drag to adjust · Select a wire to focus" : "Check grid · Drag a wire or corner") :
        (count + 1) + (quick ? "/2" : "/4") + " · " + string + " at " + wire;
      text(step, prompt);
      target.setAttribute("aria-label", preview ? "Drag a wire, corner or grid. Arrows nudge " +
        (adjust.selectedOptions[0]?.text || "grid") + ". Shift for larger steps. Z to toggle zoom. Enter to compare." :
        prompt + ". Aim with arrows, Shift for larger steps. Enter to mark, Backspace to undo, Escape to cancel.");
      if (preview) target.setAttribute("aria-pressed", "true");
      else target.removeAttribute("aria-pressed");
      target.title = preview ? "Drag a wire to resize frets, a corner to reshape, or elsewhere to move. Click to compare." : "";
      cross.hidden = preview;
      drawNeck(grid, points, first, last, strings, wires, Number(adjust.value));
    }

    function wireChoices() {
      const start = Number(origin.value), end = Number(endWire.value);
      const key = start + "/" + end;
      if (adjust.dataset.span === key) return;
      adjust.dataset.span = key;
      adjust.replaceChildren(new Option("Move grid", "-1"));
      for (let f = start; f <= end; ++f)
        adjust.add(new Option(f ? "Wire " + f : "Nut", String(f - start)));
      adjust.add(new Option("Reset spacing", "reset"));
    }

    function aim(point) {
      cursor = { ...point };
      place(cross, cursor.x, cursor.y);
      controls();
      target.focus({ preventScroll: true });
    }

    function finish() {
      target.hidden = true;
      adjustment = null;
      dragged = false;
      points = [];
      wires = null;
      edits.length = 0;
      adjust.value = "-1";
      controls();
    }

    function closeMap() {
      finish();
      map.focus({ preventScroll: true });
    }

    function rememberCamera(aspect = image.naturalWidth / image.naturalHeight) {
      cameraMap = copyNeck(calibration);
      cameraAspect = aspect;
      cameraAuto = automatic;
    }

    function commitMap(next) {
      stopDetection();
      calibration = next;
      automatic = false;
      if (!image.hidden) rememberCamera();
      closeMap();
    }

    forget.addEventListener("click", () => {
      if (forget.hidden) return;
      origin.value = "0";
      endWire.value = "12";
      cameraAttempts = 3;
      commitMap(null);
    });

    function updateFrame(time = Number(seek.value)) {
      // A detector can sample between the slider's 40 ms steps. Display
      // exactly that movie frame until the user moves the scrubber.
      reviewTime = time;
      text(stamp, reviewTime.toFixed(1) + " s");
      if (calibration) controls();
      else sync();
    }
    seek.addEventListener("input", () => {
      if (detection) detection.scrubbed = true;
      updateFrame();
    });

    function rememberEdit() {
      if (edits.length >= 50) edits.shift();
      edits.push({ points, wires, span: adjust.dataset.span });
    }

    // Keep the video and SVG in the same coordinate space. Freeze the crop
    // while dragging so a moving wire cannot shift the pointer's reference.
    function zoomToGrid(enabled) {
      screen.classList.toggle("is-zoomed", enabled);
      zoom.setAttribute("aria-pressed", String(enabled));
      if (!enabled) return;
      const index = Number(adjust.value);
      let bounds = points;
      if (index >= 0) {
        const stops = wires || standardWires(Number(origin.value), Number(endWire.value));
        const weights = neckWeights(points);
        bounds = [stops[Math.max(0, index - 2)], stops[Math.min(index + 2, stops.length - 1)]]
          .flatMap(u => [projectEdge(points, weights, 0, 2, u), projectEdge(points, weights, 1, 3, u)]);
      }
      for (const axis of ["x", "y"]) {
        const values = bounds.map(p => p[axis]);
        const min = Math.min(...values), max = Math.max(...values);
        frame.style.setProperty("--neck-center-" + axis, -50 * (min + max) + "%");
        frame.style.setProperty("--neck-span-" + axis, Math.max(.1, (max - min) * 1.15));
      }
    }

    zoom.addEventListener("click", () => {
      if (points.length !== 4 || adjustment) return;
      zoomToGrid(!zoomed());
      guide();
      target.focus({ preventScroll: true });
    });

    options.addEventListener("change", event => {
      if (event.target === adjust) {
        if (adjust.value === "reset") {
          rememberEdit();
          wires = null;
          adjust.value = "-1";
        }
        if (zoomed()) zoomToGrid(true);
        guide();
        return target.focus({ preventScroll: true });
      }
      if (points.length === 4) {
        rememberEdit();
        const [first, last] = adjust.dataset.span.split("/").map(Number);
        // Relabel a cropped neck without losing measured spacings. Changing
        // the end alone changes the number of spaces between the two anchors.
        if (event.target === origin) endWire.value = Math.min(24, Number(origin.value) + last - first);
        if (Number(endWire.value) - Number(origin.value) !== last - first) wires = null;
      }
      if (Number(origin.value) >= Number(endWire.value)) {
        if (event.target === origin) endWire.value = Number(origin.value) + 1;
        else origin.value = Number(endWire.value) - 1;
      }
      controls();
      if (zoomed()) zoomToGrid(true);
    });
    map.addEventListener("click", () => {
      if (map.hidden || !canTrack || !ready) return;
      if (!target.hidden) return closeMap();
      stopDetection();
      cameraAttempts = 3;
      target.hidden = false;
      frameTime = image.hidden ? movie.currentTime : 0;
      method.value = "corners";
      if (calibration?.points) {
        points = [...calibration.points];
        wires = calibration.wires;
        origin.value = calibration.firstFret;
        endWire.value = calibration.lastFret;
        if (image.hidden) movie.currentTime = calibration.timeSec;
      }
      aim({ x: 0.5, y: 0.5 });
    });

    reset.addEventListener("click", () => {
      points = [];
      wires = null;
      edits.length = 0;
      adjust.value = "-1";
      if (image.hidden) movie.currentTime = frameTime;
      aim({ x: 0.5, y: 0.5 });
    });
    undo.addEventListener("click", () => {
      if (edits.length) {
        const old = edits.pop();
        points = old.points;
        wires = old.wires;
        [origin.value, endWire.value] = old.span.split("/");
        controls();
        if (zoomed()) zoomToGrid(true);
        return;
      }
      wires = null;
      adjust.value = "-1";
      if (points.length) aim(points.pop());
    });
    apply.addEventListener("click", () => {
      if (points.length !== 4) return;
      commitMap(copyNeck({ firstFret: Number(origin.value), lastFret: Number(endWire.value), points,
        timeSec: image.hidden ? movie.currentTime : 0, wires }));
    });

    // Realign an existing map without losing the fret numbers or re-marking
    // the other corners. Only Apply changes the camera map for future takes.
    function shiftGrid(from, dx, dy, corner = -1, wire = -1) {
      const shifted = from.map((p, i) => {
        const move = wire >= 0 ? (wire === 0) === (i < 2) : corner < 0 || i === corner;
        return move ? { x: p.x + dx, y: p.y + dy } : p;
      });
      if (!shifted.every(inFrame) || !neckWeights(shifted)) return;
      points = shifted;
      guide();
    }

    function shiftWire(from, i, delta) {
      if (!Number.isFinite(delta)) return;
      const gap = Math.min(.003, (from[i] - from[i - 1]) / 2, (from[i + 1] - from[i]) / 2);
      wires = [...from];
      wires[i] = clamp(from[i] + delta, from[i - 1] + gap, from[i + 1] - gap);
      guide();
    }

    function gridHit(e, rect) {
      const screen = p => ({ x: rect.left + p.x * rect.width, y: rect.top + p.y * rect.height });
      const mouse = { x: e.clientX, y: e.clientY };
      const distances = points.map(p => distance(screen(p), mouse));
      const nearest = Math.min(...distances);
      const stops = wires || standardWires(Number(origin.value), Number(endWire.value));
      if (nearest <= 6) return { wire: -1, corner: distances.indexOf(nearest), stops };
      const w = neckWeights(points);
      let wire = -1, corner = nearest <= 12 ? distances.indexOf(nearest) : -1;
      let best = Math.min(7, nearest);
      stops.forEach((u, index) => {
        const a = screen(projectEdge(points, w, 0, 2, u)), b = screen(projectEdge(points, w, 1, 3, u));
        const t = clamp(((mouse.x - a.x) * (b.x - a.x) + (mouse.y - a.y) * (b.y - a.y))
          / (distance(a, b) ** 2), 0, 1);
        const d = distance(between(a, b, t), mouse);
        if (d < best && (d < 3.5 || distance(mouse, a) < 7 || !index || index === stops.length - 1)) {
          best = d;
          wire = index;
          corner = -1;
        }
      });
      return { wire, corner, stops };
    }

    target.addEventListener("pointerdown", e => {
      dragged = false;
      if (target.hidden || e.button !== 0 || target.getAttribute("aria-pressed") !== "true") return;
      const rect = target.getBoundingClientRect();
      if (!rect.width || !rect.height) return;
      const hit = gridHit(e, rect);
      adjustment = { id: e.pointerId, x: e.clientX, y: e.clientY, rect, from: points, ...hit };
      target.setPointerCapture?.(e.pointerId);
    });
    target.addEventListener("pointermove", e => {
      if (points.length !== 4) return;
      if (!adjustment) {
        const hit = gridHit(e, target.getBoundingClientRect());
        target.style.cursor = hit.wire >= 0 || hit.corner >= 0 ? "grab" : "move";
        return;
      }
      if (adjustment.id !== e.pointerId) return;
      const { x, y, rect, from, corner, wire, stops } = adjustment;
      const dx = e.clientX - x, dy = e.clientY - y;
      if (!dragged && Math.hypot(dx, dy) < 3) return;
      if (!dragged) {
        rememberEdit();
        adjust.value = String(wire);
      }
      dragged = true;
      if (wire > 0 && wire < stops.length - 1) {
        const u = (x, y) => alongNeck(from, { x: (x - rect.left) / rect.width, y: (y - rect.top) / rect.height });
        shiftWire(stops, wire, u(e.clientX, e.clientY) - u(x, y));
      } else shiftGrid(from, dx / rect.width, dy / rect.height, corner, wire);
    });
    function endAdjustment(e) {
      if (adjustment?.id === e.pointerId) adjustment = null;
    }
    target.addEventListener("pointerup", endAdjustment);
    target.addEventListener("pointercancel", endAdjustment);

    target.addEventListener("click", event => {
      if (target.hidden) return;
      if (points.length === 4) {
        if (dragged && event.detail) { dragged = false; return; }
        const show = target.getAttribute("aria-pressed") !== "true";
        target.setAttribute("aria-pressed", String(show));
        text(step, show ? "Check grid · " + origin.value + "–" + endWire.value : "Original · Show grid");
        return;
      }
      if (event.detail || event.clientX || event.clientY) {
        const r = target.getBoundingClientRect();
        if (!r.width || !r.height) return;
        cursor = { x: (event.clientX - r.left) / r.width, y: (event.clientY - r.top) / r.height };
      }
      if (!inFrame(cursor)) return;
      if (points.some(p => distance(p, cursor) < 0.005)) return text(step, "Marks too close");
      if (method.value === "quick" && points.length) {
        const line = centerLine(points[0], cursor, Number(origin.value), Number(endWire.value));
        if (Math.hypot(line.x0 - line.x12, line.y0 - line.y12) < 0.05 ||
            Object.values(line).some(n => n < -2 || n > 3)) return text(step, "Check wire positions");
        return commitMap(line);
      }
      if (points.length === 3 && !neckWeights([...points, cursor])) return text(step, "Check string order");
      points.push({ ...cursor });
      aim(cursor);
      if (points.length === 4) apply.focus({ preventScroll: true });
    });

    media.addEventListener("keydown", event => {
      if (target.hidden) return;
      if (event.key === "Escape") {
        closeMap();
      } else if (event.key === "Backspace" && points.length) {
        undo.click();
      } else if (points.length === 4 && event.key.toLowerCase() === "z" &&
                 !event.ctrlKey && !event.metaKey && !event.altKey && event.target.tagName !== "SELECT") {
        if (!event.repeat) zoom.click();
      } else if (event.target === target && event.key.startsWith("Arrow")) {
        const delta = event.shiftKey ? 0.05 : zoomed() ? 0.001 : 0.005;
        const dx = delta * ((event.key === "ArrowRight") - (event.key === "ArrowLeft"));
        const dy = delta * ((event.key === "ArrowDown") - (event.key === "ArrowUp"));
        if (points.length === 4) {
          rememberEdit();
          const wire = Number(adjust.value);
          const stops = wires || standardWires(Number(origin.value), Number(endWire.value));
          if (wire > 0 && wire < stops.length - 1) {
            const [a, b, c, d] = points;
            const direction = dx ? c.x + d.x - a.x - b.x : c.y + d.y - a.y - b.y;
            shiftWire(stops, wire, (dx || dy) * (direction < 0 ? -1 : 1));
          } else shiftGrid(points, dx, dy, -1, wire);
        }
        else {
          cursor.x = clamp(cursor.x + dx, 0, 1);
          cursor.y = clamp(cursor.y + dy, 0, 1);
          place(cross, cursor.x, cursor.y);
        }
      } else return;
      event.preventDefault();
      event.stopPropagation();
    });

    function loaded(w, h) {
      if (!w || !h) return;
      frame.style.setProperty("--perf-aspect", w / h);
      if (ready) return;
      ready = true;
      text(message, "");
      controls();
    }

    function unavailable(reason) {
      stopDetection();
      ready = false;
      retry.hidden = true;
      text(message, reason);
      finish();
    }

    movie.addEventListener("loadedmetadata", () => {
      if (blob && image.hidden) loaded(movie.videoWidth, movie.videoHeight);
    });
    movie.addEventListener("error", () => {
      if (blob && image.hidden) unavailable("Video unavailable in this format");
    });
    image.addEventListener("load", () => {
      if (image.hidden) return;
      // A changed crop invalidates normalized coordinates. Small rounding
      // differences are normal for JPEG previews at different resolutions.
      const aspect = cameraMap ? cameraAspect : detection?.aspect;
      if (aspect && Math.abs(image.naturalWidth / image.naturalHeight / aspect - 1) > .01) {
        calibration = cameraMap = null;
        automatic = cameraAuto = false;
        cameraAttempts = retryAfter = 0;
        stopDetection();
        finish();
      }
      if (!ready && canTrack) {
        calibration = copyNeck(cameraMap);
        automatic = cameraAuto;
      }
      loaded(image.naturalWidth, image.naturalHeight);
      if (ready && !calibration && cameraAttempts < 3 && performance.now() >= retryAfter)
        findNeck();
    });
    image.addEventListener("error", () => {
      if (!image.hidden) unavailable("Camera frame unavailable");
    });
    retry.addEventListener("click", () => { retry.hidden = true; sync(); });

    function video(next, seconds = 0, samples = [], neck = null, review = false) {
      reviewingMovie = !!next && review;
      stopDetection();
      offset = Number.isFinite(seconds) ? seconds : 0;
      hints = (samples || []).filter(h => Number.isFinite(h.timeSec) && h.timeSec >= 0 &&
        Number.isFinite(h.fret) && h.fret >= 0 && h.fret <= 24 && h.confidence > 0 && h.confidence <= 1)
        .sort((a, b) => a.timeSec - b.timeSec);
      skeleton?.set(hints);
      // A missing pose is a tracking gap. Never replace it with a centre dot.
      hints = hints.filter(h => !h.points);
      if (!next || next !== blob || !image.hidden) {
        calibration = null;
        automatic = false;
        origin.value = "0";
        endWire.value = "12";
      }
      if (next && canTrack && neck) {
        calibration = copyNeck(neck);
        automatic = false;
      }
      if (next && next === blob && image.hidden) return controls();
      image.hidden = true;
      image.removeAttribute("src");
      unavailable(next ? "Loading video…" : "Choose a video or start the camera");
      if (url) {
        movie.removeAttribute("src");
        movie.load();
        URL.revokeObjectURL(url);
      }
      reviewTime = 0;
      seek.value = "0";
      text(stamp, "0.0 s");
      blob = next;
      url = blob ? URL.createObjectURL(blob) : null;
      if (url) movie.src = url;
      if (reviewingMovie && !calibration) findNeck();
    }

    function preview(jpeg) {
      if (!jpeg) {
        if (image.hidden) return;
        calibration = null;
        automatic = false;
        image.hidden = true;
        image.removeAttribute("src");
        unavailable(blob ? "" : "Choose a video or start the camera");
        if (blob) loaded(movie.videoWidth, movie.videoHeight);
        return;
      }
      if (image.hidden) {
        calibration = null;
        automatic = false;
        cameraAttempts = retryAfter = 0;
        image.hidden = false;
        unavailable("");
      }
      if (target.hidden) image.src = "data:image/jpeg;base64," + jpeg;
      // Check the first image's dimensions before arming with a reused map.
      return !cameraMap || ready;
    }

    function refresh(force) {
      if (!root.hidden) render(take, liveHz, reference, force);
      sync();
      if (!media.hidden && frameRequest === null) showHand();
    }

    function layout(next) {
      if (mode === next) return;
      mode = next;
      root.dataset.performance = mode;
      root.hidden = mode === "hidden";
      media.hidden = mode !== "split" && mode !== "overlay";
      if (!target.hidden) finish();
      refresh(true);
    }

    function tracking(enabled) {
      canTrack = enabled;
      if (!canTrack) {
        stopDetection();
        calibration = cameraMap = null;
        automatic = cameraAuto = false;
      }
      finish();
    }

    function update(state, hz, a4) {
      const changedPhase = take.phase !== state.phase;
      take = state;
      if (changedPhase) {
        stopDetection();
        finish();
      }
      liveHz = hz;
      reference = a4;
      refresh(false);
    }

    if (window.ResizeObserver) new ResizeObserver(() => refresh(true)).observe(panel);
    video(null);
    layout(root.hidden ? "hidden" : "pitch");
    return { update, video, preview, layout, tracking, neck: () => copyNeck(calibration),
      detecting: () => detection?.promise || null };
  };
})();
