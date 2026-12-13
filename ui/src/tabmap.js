// SPDX-License-Identifier: Apache-2.0
// A thumbnail of the whole take. Only the viewport, selected note and cursor
// change while navigating. The string and note paths stay off the playback loop.
(() => {
  "use strict";

  const clamp = (value, max) => Math.max(0, Math.min(value, max));
  const width = 10000;

  window.ChoralimTabMap = function (root, { seek, pan }) {
    root.classList.add("tab-map");
    root.innerHTML = `
      <div class="tab-map-caption mono"><span></span><span></span></div>
      <div class="tab-map-lane" role="slider" aria-label="Seek in tablature overview"
           aria-valuemin="0" aria-valuemax="0" aria-valuenow="0"
           aria-description="Arrows move by grid step. Page Up and Page Down jump a bar. Shift and left or right pan a zoomed view.">
        <div class="tab-map-window" aria-hidden="true" hidden></div>
        <svg aria-hidden="true" focusable="false" preserveAspectRatio="none">
          <path class="tab-map-lines" vector-effect="non-scaling-stroke"/>
          <path class="tab-map-marks"/>
          <path class="tab-map-selection"/>
          <path class="tab-map-review"/>
        </svg>
        <div class="tab-map-head" aria-hidden="true"></div>
      </div>`;
    const [summary, timing] = root.querySelector(".tab-map-caption").children;
    const lane = root.querySelector(".tab-map-lane");
    const svg = lane.querySelector("svg");
    const [lines, marks, selection, review] = svg.children;
    const visible = lane.querySelector(".tab-map-window");
    const head = lane.querySelector(".tab-map-head");
    const positions = new Map();
    let duration = 0, beat = 0, bar = 0, step = 0;
    let start = 0, end = 0, position = 0, selected = null;
    let drag = null;

    function track(state, refresh = false) {
      const { positionSec = position, startSec = start, endSec = end } = state;
      const selectedId = "selectedId" in state ? state.selectedId : selected;
      const nextStart = clamp(startSec, duration);
      const nextEnd = clamp(endSec, duration);
      if (refresh || nextStart !== start || nextEnd !== end) {
        start = nextStart;
        end = nextEnd;
        visible.hidden = end <= start || end - start >= duration - 0.00001;
        lane.title = visible.hidden ? "Click to seek" : "Click to seek · Drag the highlighted view to pan";
        if (!visible.hidden) {
          visible.style.left = start / duration * 100 + "%";
          visible.style.width = (end - start) / duration * 100 + "%";
        }
      }
      if (refresh || selectedId !== selected) {
        selected = selectedId;
        selection.setAttribute("d", positions.get(selected) || "");
      }
      const next = clamp(positionSec, duration);
      if (!refresh && next === position) return;
      position = next;
      head.style.left = (duration ? position / duration : 0) * 100 + "%";
      lane.setAttribute("aria-valuenow", String(position));
      const musicalTime = Math.max(0, Math.min(position, duration - 0.00001));
      const measure = Math.floor(musicalTime / bar + 1e-9);
      const pulse = Math.floor((musicalTime - measure * bar) / beat + 1e-9);
      lane.setAttribute("aria-valuetext",
        "Bar " + (measure + 1) + ", beat " + (pulse + 1) + ", " + position.toFixed(2) + " seconds");
    }

    function update({ notes = [], strings = [], durationSec, bpm, beatsPerBar, grid, tuning }) {
      const count = strings.length || 6;
      const newLength = duration !== durationSec;
      duration = Number.isFinite(durationSec) ? Math.max(0, durationSec) : 0;
      beat = 60 / (bpm > 0 ? Math.min(bpm, 300) : 120);
      bar = beat * (beatsPerBar > 0 ? beatsPerBar : 4);
      step = grid ? 4 * beat / grid : 0.1;
      svg.setAttribute("viewBox", `0 0 ${width} ${count * 10}`);
      const rules = [], blocks = [], flags = [];
      for (let row = 0; row < count; ++row) rules.push(`M0 ${row * 10 + 5}H${width}`);
      for (let i = 1; i * bar < duration; ++i) {
        rules.push(`M${Math.round(i * bar / duration * width)} 0V${count * 10}`);
      }
      positions.clear();
      // Keep very short attacks visible in long takes, and leave rests clear.
      const w = Math.max(20, Math.min(132, Math.round(width * 0.8 * step / (duration || 1))));
      for (const note of notes) {
        const x = clamp(Math.round(note.onsetSec / (duration || 1) * width - w / 2), width - w);
        const y = (note.stringNumber - 1) * 10;
        const block = `M${x} ${y + 1}h${w}v8h-${w}z`;
        blocks.push(block);
        positions.set(note.id, block);
        if (!note.edited && note.confidence < 0.85) flags.push(`M${x} ${y + 7}h${w}v3h-${w}z`);
      }
      lines.setAttribute("d", rules.join(""));
      marks.setAttribute("d", blocks.join(""));
      review.setAttribute("d", flags.join(""));
      const n = notes.length, checks = flags.length;
      summary.textContent = n + (n === 1 ? " note" : " notes") +
        (checks ? " · Check " + checks + (checks === 1 ? " position" : " positions") : "");
      timing.textContent = [tuning, (beatsPerBar || 4) + "/4",
        grid ? grid + (grid === 32 ? "nd" : "th") + " grid" : "Free timing"].filter(Boolean).join(" · ");
      lane.tabIndex = duration ? 0 : -1;
      lane.setAttribute("aria-disabled", String(!duration));
      lane.setAttribute("aria-valuemax", String(duration));
      head.hidden = !duration;
      track(newLength ? { startSec: 0, endSec: duration } : {}, true);
    }

    lane.addEventListener("pointerdown", event => {
      if (drag || !duration || event.button !== 0 || event.isPrimary === false) return;
      const bounds = lane.getBoundingClientRect();
      if (!bounds.width) return;
      const secondsPerPixel = duration / bounds.width;
      const at = (event.clientX - bounds.left) * secondsPerPixel;
      const span = end - start;
      drag = { id: event.pointerId, x: event.clientX, left: bounds.left, secondsPerPixel,
        span, original: start, offset: at >= start && at <= end ? at - start : span / 2, panning: false };
      lane.setPointerCapture?.(event.pointerId);
      lane.focus({ preventScroll: true });
    });
    lane.addEventListener("pointermove", event => {
      if (!drag || event.pointerId !== drag.id || visible.hidden) return;
      if (!drag.panning && Math.abs(event.clientX - drag.x) < 3) return;
      drag.panning = true;
      lane.classList.add("is-panning");
      pan(clamp((event.clientX - drag.left) * drag.secondsPerPixel - drag.offset, duration - drag.span));
    });
    lane.addEventListener("pointerup", event => {
      if (!drag || event.pointerId !== drag.id) return;
      const { panning, left, secondsPerPixel } = drag;
      drag = null;
      lane.classList.remove("is-panning");
      if (!panning && duration) seek(clamp((event.clientX - left) * secondsPerPixel, duration));
    });
    function cancelDrag(event) {
      if (!drag || (event && event.pointerId !== drag.id)) return;
      const { panning, original } = drag;
      drag = null;
      lane.classList.remove("is-panning");
      if (panning) pan(original);
    }
    lane.addEventListener("lostpointercapture", cancelDrag);
    lane.addEventListener("pointercancel", cancelDrag);
    lane.addEventListener("keydown", event => {
      if (!duration || event.ctrlKey || event.altKey || event.metaKey) return;
      const direction = ["ArrowLeft", "ArrowDown", "PageUp"].includes(event.key) ? -1 : 1;
      if (event.key === "Escape" && drag) cancelDrag();
      else if (event.key === "Home") seek(0);
      else if (event.key === "End") seek(duration);
      else if (event.key === "PageUp" || event.key === "PageDown") seek(clamp(position + direction * bar, duration));
      else if (["ArrowLeft", "ArrowRight", "ArrowDown", "ArrowUp"].includes(event.key)) {
        if (event.shiftKey && !visible.hidden) pan(clamp(start + direction * bar, duration - (end - start)));
        else seek(clamp(position + direction * step, duration));
      } else return;
      event.preventDefault();
    });
    return { update, track };
  };
})();
