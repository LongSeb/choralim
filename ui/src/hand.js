// SPDX-License-Identifier: Apache-2.0
// All timestamps are on the source clock supplied by the performance view.
(() => {
  "use strict";

  const fingers = ["Index", "Middle", "Ring", "Little"];
  const maxGap = 0.16;
  const epsilon = 1e-9; // Allow for subtraction of floating-point timestamps.
  // MediaPipe palm perimeter, thumb and four fingers, in landmark order.
  const chains = [[0, 1, 5, 9, 13, 17, 0], [1, 2, 3, 4], [5, 6, 7, 8],
    [9, 10, 11, 12], [13, 14, 15, 16], [17, 18, 19, 20]];
  const unit = n => Number.isFinite(n) && n >= 0 && n <= 1;
  function valid(h) {
    if (!Number.isFinite(h?.timeSec) || h.timeSec < 0 || !unit(h.confidence) || !h.confidence ||
        !Array.isArray(h.points) || h.points.length !== 42) return false;
    for (const coordinate of h.points) if (!unit(coordinate)) return false;
    return true;
  }
  const show = (node, on) => { if (node.hidden === on) node.hidden = !on; };
  const text = (node, value) => { if (node.textContent !== value) node.textContent = value; };
  let sequence = 0;

  function contacts(sample) {
    const result = Array(4).fill(null);
    if (Array.isArray(sample.contacts)) {
      for (const c of sample.contacts) {
        if (!Number.isInteger(c?.finger) || c.finger < 1 || c.finger > 4 ||
            !Number.isFinite(c.fret) || c.fret < 0 || c.fret > 24 ||
            !unit(c.confidence) || c.confidence <= (result[c.finger - 1]?.confidence || 0)) continue;
        result[c.finger - 1] = c;
      }
    }
    return result;
  }

  window.ChoralimHand = function (frame, movie, tools) {
    const id = "hand-" + ++sequence;
    const layer = document.createElement("div");
    layer.className = "hand-layer";
    layer.hidden = true;
    // Reuse one set of vector paths at both scales. A short round-capped
    // segment marks each joint, keeping the number of mutations constant.
    layer.innerHTML = `
      <svg class="hand-pose" viewBox="0 0 10000 10000" preserveAspectRatio="none" aria-hidden="true">
        <g id="${id}">
          <path id="${id}-bones" class="hand-bones"/>
          <use href="#${id}-bones" class="hand-line"/>
          <path id="${id}-joints" class="hand-joints"/>
          <use href="#${id}-joints" class="hand-dot"/>
          <path id="${id}-tips" class="hand-tips"/>
          <use href="#${id}-tips" class="hand-touch"/>
          <use href="#${id}-tips" class="hand-centre"/>
        </g>
      </svg>
      <div class="hand-detail">
        <div class="hand-lens" hidden aria-hidden="true">
          <canvas width="400" height="400"></canvas>
          <svg preserveAspectRatio="none"><use href="#${id}"/></svg>
        </div>
        <div class="hand-contacts" hidden role="img">
          <span><b></b><b>Fret</b><b>Str</b></span>
          ${fingers.map(name => `<span><b>${name}</b><i></i><i></i></span>`).join("")}
        </div>
      </div>`;
    const [bones, joints, tips] = layer.querySelectorAll("path");
    const detail = layer.lastElementChild;
    const [lens, grid] = detail.children;
    const [canvas, magnified] = lens.children;
    const controls = document.createElement("div");
    controls.className = "hand-controls";
    controls.hidden = true;
    controls.innerHTML = `
      <button type="button" aria-label="Hand overlay" aria-pressed="true" title="Hand overlay">Hand</button>
      <button type="button" aria-label="Magnify hand" aria-pressed="true" title="Magnify hand">
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <circle cx="6.5" cy="6.5" r="4.75"/><path d="M10 10l4 4M4.5 6.5h4m-2-2v4"/>
        </svg>
      </button>`;
    const [toggle, zoom] = controls.children;
    frame.append(layer);
    tools.append(controls);

    const points = new Array(21);
    let samples = [], enabled = true, enlarge = true, disposed = false;
    let time = NaN, visible = false, lastSample, context;
    const xs = new Float64Array(21), ys = new Float64Array(21);
    let active;

    function readout(sample) {
      const values = contacts(sample);
      const summary = [];
      let strings = false;
      for (let i = 0; i < 4; i++) {
        const c = values[i];
        const [, fret, string] = grid.children[i + 1].children;
        const n = c && unit(c.stringConfidence) && c.stringConfidence > 0 &&
          Number.isFinite(c.stringNumber) && c.stringNumber >= 1 && c.stringNumber <= 7
          ? Math.round(c.stringNumber) : 0;
        text(fret, c ? String(Math.round(c.fret)) : "—");
        text(string, n ? String(n) : "—");
        fret.classList.toggle("uncertain", !!c && c.confidence < 0.85);
        string.classList.toggle("uncertain", !!n && c.stringConfidence < 0.85);
        if (n) strings = true;
        if (c) summary.push(fingers[i] + " fret " + fret.textContent + (n ? ", string " + n : ""));
      }
      grid.classList.toggle("has-strings", strings);
      const label = summary.join(". ");
      if (grid.getAttribute("aria-label") !== label) grid.setAttribute("aria-label", label);
      show(grid, summary.length > 0);
      lastSample = sample;
      return values;
    }

    // A square in movie pixels is generally a rectangle in normalized space.
    // Crop only the fingertip region from the already decoded video frame.
    function crop() {
      const w = movie.videoWidth, h = movie.videoHeight;
      if (!enlarge || zoom.hidden || movie.seeking || movie.readyState < 2 || !w || !h) {
        show(lens, false);
        return;
      }
      let left = w, top = h, right = 0, bottom = 0;
      for (let i = 6; i <= 20; i++) {
        if (i % 4 === 1) continue;
        const x = xs[i] * w, y = ys[i] * h;
        left = Math.min(left, x);
        top = Math.min(top, y);
        right = Math.max(right, x);
        bottom = Math.max(bottom, y);
      }
      const side = Math.min(w, h, Math.max(Math.min(w, h) * 0.22, (right - left) * 1.6, (bottom - top) * 1.6));
      const x = Math.max(0, Math.min(w - side, (left + right - side) / 2));
      const y = Math.max(0, Math.min(h - side, (top + bottom - side) / 2));
      try {
        context ||= canvas.getContext("2d", { alpha: false });
        if (!context) return show(lens, false);
        context.drawImage(movie, x, y, side, side, 0, 0, canvas.width, canvas.height);
      } catch {
        // Decoders can discard the current frame during a seek or source change.
        return show(lens, false);
      }
      magnified.setAttribute("viewBox", [x / w, y / h, side / w, side / h].map(n => n * 10000).join(" "));
      show(lens, true);
    }

    function paint(a, b, mix) {
      const sample = mix <= 0.5 ? a : b;
      if (lastSample !== sample) active = readout(sample);
      let dots = "", touches = "";
      for (let i = 0; i < 21; i++) {
        const j = i * 2;
        xs[i] = a.points[j] + mix * (b.points[j] - a.points[j]);
        ys[i] = a.points[j + 1] + mix * (b.points[j + 1] - a.points[j + 1]);
        points[i] = Math.round(xs[i] * 10000) + " " + Math.round(ys[i] * 10000);
        const dot = "M" + points[i] + "h0.01";
        dots += dot;
        if (i >= 8 && i % 4 === 0 && active[i / 4 - 2]) touches += dot;
      }
      let lines = "";
      for (const chain of chains) {
        for (let i = 0; i < chain.length; i++) lines += (i ? "L" : "M") + points[chain[i]];
      }
      bones.setAttribute("d", lines);
      joints.setAttribute("d", dots);
      tips.setAttribute("d", touches);
      // Keep the close-up opposite the palm, with a dead band at centre.
      if (xs[9] < 0.42 || xs[9] > 0.58) detail.classList.toggle("on-left", xs[9] > 0.58);
      crop();
    }

    function hide() {
      show(layer, false);
      show(lens, false);
      return false;
    }

    function draw(timeSec, display) {
      if (disposed || !samples.length) return false;
      const same = timeSec === time && visible === display;
      time = timeSec;
      visible = display;
      show(controls, !!display);
      if (!display || !enabled || !Number.isFinite(time) || time < 0) return hide();
      if (same && !layer.hidden) return true;

      let lo = 0, hi = samples.length;
      while (lo < hi) {
        const mid = (lo + hi) >>> 1;
        if (samples[mid].timeSec < time) lo = mid + 1;
        else hi = mid;
      }
      const a = samples[lo - 1], b = samples[lo];
      const nearest = !b || (a && time - a.timeSec <= b.timeSec - time) ? a : b;
      // Never hold a lost hand for longer than half an interpolation interval.
      if (Math.abs(nearest.timeSec - time) > maxGap / 2 + epsilon) return hide();
      if (a && b && b.timeSec - a.timeSec <= maxGap + epsilon)
        paint(a, b, (time - a.timeSec) / (b.timeSec - a.timeSec));
      else paint(nearest, nearest, 0);
      show(layer, true);
      return true;
    }

    function resize(width, height) {
      show(zoom, width >= 260 && height >= 200);
      refreshCrop();
    }
    const observer = window.ResizeObserver && new ResizeObserver(([entry]) => {
      resize(entry.contentRect.width, entry.contentRect.height);
    });
    if (observer) {
      zoom.hidden = true;
      observer.observe(frame);
    } else resize(frame.clientWidth, frame.clientHeight);

    function refreshCrop() {
      // loadeddata and seeked can precede presentation. Reading the video
      // into a canvas then can block WebKit for a second. During playback
      // let paint() copy the presented frame alongside its landmarks.
      if (layer.hidden) return;
      if (!enlarge || zoom.hidden || movie.seeking) show(lens, false);
      else if (movie.paused) crop();
    }
    movie.addEventListener("loadeddata", refreshCrop);
    movie.addEventListener("seeked", refreshCrop);
    movie.addEventListener("seeking", refreshCrop);
    toggle.addEventListener("click", () => {
      enabled = !enabled;
      toggle.setAttribute("aria-pressed", String(enabled));
      zoom.disabled = !enabled;
      draw(time, visible);
    });
    zoom.addEventListener("click", () => {
      enlarge = !enlarge;
      zoom.setAttribute("aria-pressed", String(enlarge));
      refreshCrop();
    });

    function set(hints) {
      if (disposed) return;
      samples = Array.isArray(hints) ? hints.filter(valid).sort((a, b) => a.timeSec - b.timeSec) : [];
      lastSample = active = null;
      time = NaN;
      show(controls, false);
      hide();
    }

    function dispose() {
      set([]);
      disposed = true;
      observer?.disconnect();
      movie.removeEventListener("loadeddata", refreshCrop);
      movie.removeEventListener("seeked", refreshCrop);
      movie.removeEventListener("seeking", refreshCrop);
      layer.remove();
      controls.remove();
    }
    return { set, draw, dispose };
  };
})();
