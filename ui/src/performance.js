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

  function createScope(panel) {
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

    function trace(samples, current, hz, live) {
      text(label, live ? "Live pitch" : "Tab pitch");
      text(note, current == null ? "—" : name(Math.round(current)));
      text(frequency, current == null ? (live ? "Play a note" : "Rest") : hz.toFixed(1) + " Hz");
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

    function score(position, a4, live) {
      const width = lanes.clientWidth || 480;
      const span = clamp(width / 200, 0.65, 6);
      const cursor = 0.38;
      const start = position - cursor * span;
      const visible = new Set(), active = [], samples = [], lastX = [];
      let current = null;
      for (let i = lowerBound(notes, "onsetSec", start - longest); i < notes.length; ++i) {
        const n = notes[i];
        if (n.onsetSec > start + span) break;
        if (n.offsetSec < start) continue;
        const dead = n.technique === "x";
        const playing = n.onsetSec <= position && n.offsetSec > position;
        const row = n.stringNumber - 1;
        const x = (n.onsetSec - start) / span;
        if (!dead && !live) {
          const midi = tuning[row].midiNote + n.fret;
          samples.push({ x: Math.max(0, x), end: Math.min(1, (n.offsetSec - start) / span), midi });
          if (playing) current = Math.max(current ?? midi, midi);
        }
        if (playing) active.push("String " + n.stringNumber + (dead ? " muted" : ", fret " + n.fret));
        if (!playing && x < 0) continue;
        // Give a sustained fret and its next attack separate, legible numerals.
        const at = playing ? cursor : Math.max(x, (lastX[row] ?? -1) + 21 / width);
        if (at > 1) continue;
        lastX[row] = at;
        visible.add(n);
        let cell = cells.get(n);
        if (!cell) {
          cell = document.createElement("span");
          cell.textContent = dead ? "x" : String(n.fret);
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
      if (!live) trace(samples, current, current == null ? null : a4 * 2 ** ((current - 69) / 12), false);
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
    };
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
              <i class="perf-nut" hidden></i><i class="perf-cross"></i>
            </button>
            <i class="perf-marker" hidden></i>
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
          <select class="perf-origin" aria-label="First visible fret to mark" hidden>
            <option value="0">Nut</option>
          </select>
          <button type="button" class="perf-map" hidden>Map neck</button>
        </div>
      </div>
      <div class="perf-scope mono"></div>`;
    const [media, panel] = root.children;
    const [screen, tools] = media.children;
    const [frame, scrub, message, retry] = screen.children;
    const [seek, stamp] = scrub.children;
    const [movie, image, target, marker] = frame.children;
    const [nut, cross] = target.children;
    const [hand, step, origin, map] = tools.children;
    for (let fret = 1; fret < 12; fret++) origin.add(new Option("Fret " + fret, fret));
    origin.title = "If the nut is out of frame, choose a visible fret. Mark it first, then fret 12.";
    const render = createScope(panel);
    let mode, take = {}, liveHz, reference;
    let blob, url, offset = 0, hints = [], attempt = null;
    let calibration = null, first = null, cursor;
    let ready = false;
    movie.muted = true;
    movie.playsInline = true;

    const sourceTime = () => Number.isFinite(take.sourceSec) ? take.sourceSec : take.positionSec || 0;

    function pause() {
      if (!movie.paused || attempt) movie.pause();
      attempt = null;
    }

    function sync() {
      if (!blob || root.hidden || media.hidden || !image.hidden || !ready || !target.hidden) {
        pause();
        return;
      }
      // Camera offset is the delay between audio start and the first video frame.
      const time = take.phase === "empty" ? Number(seek.value) : sourceTime() - offset;
      const end = Number.isFinite(movie.duration) ? movie.duration : Infinity;
      const play = take.playing && time >= 0 && time < end;
      if (!play) pause();
      const dest = clamp(time, 0, end);
      if (Math.abs(movie.currentTime - dest) > (play ? 0.09 : 0.001)) movie.currentTime = dest;
      if (!play || !movie.paused || attempt || !retry.hidden) return;
      const request = movie.play();
      attempt = request;
      request?.catch(() => {
        if (attempt === request) retry.hidden = false;
      }).finally(() => { if (attempt === request) attempt = null; });
    }

    let lastHint;
    function showHand(force = false) {
      const t = sourceTime();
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
      // The 12th fret is halfway along the sounding length.
      const { x0, y0, x12, y12 } = calibration;
      const ratio = 2 * (1 - 2 ** (-h.fret / 12));
      const x = x0 + ratio * (x12 - x0), y = y0 + ratio * (y12 - y0);
      if (x < 0 || x > 1 || y < 0 || y > 1) return;
      marker.hidden = false;
      place(marker, x, y);
    }

    function controls() {
      const mapping = !target.hidden;
      root.classList.toggle("is-mapping", mapping);
      const reviewing = take.phase === "empty";
      scrub.hidden = mapping || !reviewing || !ready || !image.hidden || !Number.isFinite(movie.duration);
      if (!scrub.hidden) seek.max = Math.max(0, movie.duration - 0.04);
      map.hidden = !ready || !canTrack || (take.phase && !reviewing && !hints.length);
      map.title = take.phase === "ready" ? "Adjust the hand marker for playback only" : "Guide string and fret choices";
      origin.hidden = !mapping || !!first;
      text(map, mapping ? "Cancel" : calibration ? "Remap neck" : "Map neck");
      text(step, mapping ? first ? "2 / 2 · Mark fret 12" : "1 / 2 · Mark" : "");
      const mark = first ? "fret 12" : origin.value === "0" ? "the nut" : "fret " + origin.value;
      target.setAttribute("aria-label", "Mark " + mark + ". Use arrows to aim, Shift for larger steps, Enter to mark.");
      nut.hidden = !first;
      showHand(true);
      sync();
    }

    function finish() {
      target.hidden = true;
      first = null;
      controls();
    }

    function updateFrame() {
      text(stamp, Number(seek.value).toFixed(1) + " s");
      sync();
    }
    seek.addEventListener("input", updateFrame);
    origin.addEventListener("change", controls);
    map.addEventListener("click", () => {
      if (map.hidden || !canTrack || !ready) return;
      if (!target.hidden) return finish();
      target.hidden = false;
      cursor = { x: 0.5, y: 0.5 };
      place(cross, cursor.x, cursor.y);
      controls();
      target.focus({ preventScroll: true });
    });

    target.addEventListener("click", event => {
      if (target.hidden) return;
      if (event.detail || event.clientX || event.clientY) {
        const r = target.getBoundingClientRect();
        if (!r.width || !r.height) return;
        cursor = { x: (event.clientX - r.left) / r.width, y: (event.clientY - r.top) / r.height };
      }
      const { x, y } = cursor;
      if (x < 0 || x > 1 || y < 0 || y > 1) return;
      if (!first) {
        first = { x, y };
        place(nut, x, y);
        controls();
      } else {
        // The distance from fret f to 12 is (2^(1-f/12) - 1) times
        // the nut-to-12 distance. The nut may lie outside a cropped frame.
        const scale = 2 ** (1 - Number(origin.value) / 12) - 1;
        const x0 = scale === 1 ? first.x : x + (first.x - x) / scale;
        const y0 = scale === 1 ? first.y : y + (first.y - y) / scale;
        if (Math.hypot(x0 - x, y0 - y) < 0.05) {
          text(step, "Mark fret 12 farther away");
          return;
        }
        if (x0 < -2 || x0 > 3 || y0 < -2 || y0 > 3) {
          text(step, "Check the fret 12 position");
          return;
        }
        calibration = { x0, y0, x12: x, y12: y };
        finish();
        map.focus({ preventScroll: true });
      }
    });

    media.addEventListener("keydown", event => {
      if (target.hidden) return;
      if (event.key === "Escape") {
        finish();
        map.focus({ preventScroll: true });
      } else if (event.target === target && event.key.startsWith("Arrow")) {
        const delta = event.shiftKey ? 0.05 : 0.005;
        cursor.x = clamp(cursor.x + delta * ((event.key === "ArrowRight") - (event.key === "ArrowLeft")), 0, 1);
        cursor.y = clamp(cursor.y + delta * ((event.key === "ArrowDown") - (event.key === "ArrowUp")), 0, 1);
        place(cross, cursor.x, cursor.y);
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
      if (!image.hidden) loaded(image.naturalWidth, image.naturalHeight);
    });
    image.addEventListener("error", () => {
      if (!image.hidden) unavailable("Camera frame unavailable");
    });
    retry.addEventListener("click", () => { retry.hidden = true; sync(); });

    function video(next, seconds = 0, samples = [], neck = null) {
      offset = Number.isFinite(seconds) ? seconds : 0;
      hints = (samples || []).filter(h => Number.isFinite(h.timeSec) && h.timeSec >= 0 &&
        Number.isFinite(h.fret) && h.fret >= 0 && h.fret <= 24 && h.confidence > 0 && h.confidence <= 1)
        .sort((a, b) => a.timeSec - b.timeSec);
      if (!next || (blob && next !== blob)) {
        calibration = null;
        origin.value = "0";
      }
      if (next && canTrack && neck && [neck.x0, neck.y0, neck.x12, neck.y12].every(Number.isFinite)) {
        calibration = { x0: neck.x0, y0: neck.y0, x12: neck.x12, y12: neck.y12 };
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
      seek.value = "0";
      text(stamp, "0.0 s");
      blob = next;
      url = blob ? URL.createObjectURL(blob) : null;
      if (url) movie.src = url;
    }

    function preview(jpeg) {
      if (!jpeg) {
        if (image.hidden) return;
        image.hidden = true;
        image.removeAttribute("src");
        unavailable(blob ? "" : "Choose a video or start the camera");
        if (blob) loaded(movie.videoWidth, movie.videoHeight);
        return;
      }
      if (image.hidden) {
        image.hidden = false;
        unavailable("");
      }
      if (target.hidden) image.src = "data:image/jpeg;base64," + jpeg;
    }

    function refresh(force) {
      if (!root.hidden) render(take, liveHz, reference, force);
      if (!media.hidden) showHand();
      sync();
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
      if (!canTrack) calibration = null;
      finish();
    }

    function update(state, hz, a4) {
      const changedPhase = take.phase !== state.phase;
      take = state;
      if (changedPhase) finish();
      liveHz = hz;
      reference = a4;
      refresh(false);
    }

    if (window.ResizeObserver) new ResizeObserver(() => refresh(true)).observe(panel);
    video(null);
    layout(root.hidden ? "hidden" : "pitch");
    return { update, video, preview, layout, tracking, neck: () => calibration && { ...calibration } };
  };
})();
