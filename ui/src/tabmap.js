// SPDX-License-Identifier: Apache-2.0
// A thumbnail of the whole take. Only the viewport, selected note and cursor
// change while navigating. The string and note paths stay off the playback loop.
(() => {
  "use strict";

  const clamp = (value, max) => Math.max(0, Math.min(value, max));
  const width = 10000;

  window.ChoralimTabMap = function (root, { seek, pan, frame, seekBar = seek, saveSection }) {
    root.classList.add("tab-map");
    root.innerHTML = `
      <div class="tab-map-caption mono"><span></span>
        <div class="bar-nav" role="group" aria-label="Navigate measures">
          <label>Bar <input type="number" min="1" step="1" inputmode="numeric"
            title="Jump to bar (G)" aria-label="Jump to bar" aria-keyshortcuts="G"><span></span></label>
          <button type="button" title="Previous view (Page Up)" aria-label="Previous view" aria-keyshortcuts="PageUp">
            <svg viewBox="0 0 16 16" aria-hidden="true"><path d="M10 3 5 8l5 5"/></svg>
          </button>
          <span class="bar-window" role="status"></span>
          <button type="button" title="Next view (Page Down)" aria-label="Next view" aria-keyshortcuts="PageDown">
            <svg viewBox="0 0 16 16" aria-hidden="true"><path d="m6 3 5 5-5 5"/></svg>
          </button>
          <select aria-label="Bars per view" title="Bars per view">
            <option value="0">Fit song</option>
            <option value="1">1 bar</option><option value="2">2 bars</option>
            <option value="4">4 bars</option><option value="8">8 bars</option>
            <option value="16">16 bars</option><option value="-1" disabled>Custom</option>
          </select>
        </div>
        <div class="section-nav" role="group" aria-label="Song sections" hidden>
          <select aria-label="Jump to section"></select>
          <button type="button" aria-haspopup="dialog"></button>
        </div><span></span></div>
      <div class="tab-map-lane" role="slider" aria-label="Seek in tablature overview"
           aria-valuemin="0" aria-valuemax="0" aria-valuenow="0"
           aria-description="Arrows move by grid step. Page Up and Page Down jump a bar. Shift and left or right pan a zoomed view.">
        <div class="tab-map-window" aria-hidden="true" hidden></div>
        <svg aria-hidden="true" focusable="false" preserveAspectRatio="none">
          <path class="tab-map-lines" vector-effect="non-scaling-stroke"/>
          <path class="tab-map-marks"/>
          <path class="tab-map-selection"/>
          <path class="tab-map-review"/>
          <path class="tab-map-sections" vector-effect="non-scaling-stroke"/>
        </svg>
        <div class="tab-map-head" aria-hidden="true"></div>
      </div>
      <dialog class="take-dialog" id="sectionDialog" aria-labelledby="sectionHeading" aria-describedby="sectionHint">
        <form>
          <h2 id="sectionHeading"></h2>
          <label>Section name
            <input class="studio-input" type="text" maxlength="40" autocomplete="off" required autofocus
                   placeholder="Verse, chorus, solo…">
          </label>
          <p id="sectionHint">The marker stays at this bar when you edit the audio.</p>
          <div>
            <button type="button" class="btn-hairline">Remove</button>
            <button type="button" class="btn-hairline">Cancel</button>
            <button type="submit" class="btn-primary-accent">Save</button>
          </div>
        </form>
      </dialog>`;
    const [summary, nav, sectionNav, timing] = root.querySelector(".tab-map-caption").children;
    const field = nav.querySelector("input");
    const total = nav.querySelector("label span");
    const [previous, nextView] = nav.querySelectorAll("button");
    const range = nav.querySelector(".bar-window");
    const size = nav.querySelector("select");
    const lane = root.querySelector(".tab-map-lane");
    const svg = lane.querySelector("svg");
    const [lines, marks, selection, review, sectionTicks] = svg.children;
    const visible = lane.querySelector(".tab-map-window");
    const head = lane.querySelector(".tab-map-head");
    const positions = new Map();
    let duration = 0, beat = 0, bar = 0, step = 0;
    let start = 0, end = 0, position = 0, selected = null;
    let drag = null, bars = 0, currentBar = 1;
    const barAt = seconds => Math.min(bars, 1 + Math.floor(seconds / bar + 1e-9));

    // Frame and page are purely visual. Only an explicit bar jump seeks the take.
    function page(direction) {
      if (!duration || (direction < 0 ? previous : nextView).disabled) return;
      const span = end - start;
      pan(clamp(start + direction * span, duration - span));
    }
    previous.addEventListener("click", () => page(-1));
    nextView.addEventListener("click", () => page(1));
    size.addEventListener("change", () => {
      if (!duration) return;
      const count = Number(size.value);
      const anchor = position >= start && position < end ? position : start;
      frame(count ? (barAt(anchor) - 1) * bar : 0, count ? count * bar : duration);
    });
    function jump(value) {
      if (!duration) return;
      const target = Math.max(1, Math.min(bars, Math.round(value)));
      const seconds = (target - 1) * bar;
      field.value = target;
      // A jump from the full song should open a readable excerpt.
      if (bars > 8 && visible.hidden) frame(seconds, 4 * bar);
      else if (!visible.hidden) pan(Math.min(seconds, duration - (end - start)));
      seekBar(seconds);
    }
    field.addEventListener("focus", () => field.select());
    let typing = false;
    field.addEventListener("input", () => { typing = true; });
    field.addEventListener("blur", () => {
      if (typing && field.value !== "") jump(Number(field.value));
      else field.value = currentBar;
      typing = false;
    });
    field.addEventListener("keydown", event => {
      if (event.key !== "Enter" && event.key !== "Escape") return;
      event.preventDefault();
      typing = event.key === "Enter";
      field.blur();
    });

    // Named sections are anchored to bars. Keep the dialog on the original bar
    // even when playback continues into the next section while the user types.
    const [picker, editSection] = sectionNav.children;
    const dialog = root.querySelector("#sectionDialog");
    const nameField = dialog.querySelector("input");
    const [remove, cancel, save] = dialog.querySelectorAll("button");
    const hint = dialog.querySelector("p");
    const defaultHint = hint.textContent;
    let sections = [], full = false, editingBar = 0, confirming = false;

    function sectionAt(measure) {
      return sections.findLast(s => s.bar <= measure);
    }

    function showSection() {
      if (sectionNav.hidden) return;
      const active = sectionAt(currentBar);
      const exists = active?.bar === currentBar;
      const title = active ? active.name : "Sections";
      if (picker.options[0].text !== title) picker.options[0].text = title;
      picker.title = active ? title + " · Bar " + active.bar : "Jump to section";
      editSection.textContent = exists ? "Edit" : "+ Section";
      editSection.disabled = full && !exists;
      editSection.title = editSection.disabled ? "64 sections saved. Remove one to add another." :
        (exists ? "Edit section at bar " : "Name a section at bar ") + currentBar;
      editSection.setAttribute("aria-label", editSection.title);
    }

    function drawSections(rows, count) {
      sectionNav.hidden = !duration || !Array.isArray(rows) || !saveSection;
      sections = sectionNav.hidden ? [] : rows.filter(s => s.bar > 0 && s.bar <= bars).sort((a, b) => a.bar - b.bar);
      full = rows?.length >= 64;
      picker.replaceChildren(new Option("Sections", ""), ...sections.map(s => new Option(s.bar + " · " + s.name, s.bar)));
      picker.options[0].disabled = true;
      picker.disabled = !sections.length;
      sectionTicks.setAttribute("d", sections.map(s =>
        `M${(s.bar - 1) * bar / duration * width} 0v${count * 10}`).join(""));
    }
    picker.addEventListener("change", () => {
      const target = Number(picker.value);
      picker.value = "";
      if (target) jump(target);
    });
    function updateSectionForm() {
      const value = nameField.value.trim();
      const existing = sections.find(s => s.bar === editingBar);
      confirming = false;
      save.disabled = !value || value === existing?.name || value.length > 40;
      remove.hidden = !existing;
      hint.textContent = defaultHint;
      remove.textContent = "Remove";
    }
    editSection.addEventListener("click", () => {
      editingBar = currentBar;
      dialog.querySelector("h2").textContent = "Section at bar " + editingBar;
      nameField.value = sections.find(s => s.bar === editingBar)?.name || "";
      updateSectionForm();
      dialog.showModal();
      nameField.select();
    });
    nameField.addEventListener("input", updateSectionForm);
    cancel.addEventListener("click", () => dialog.close());
    remove.addEventListener("click", () => {
      if (!confirming) {
        confirming = true;
        hint.textContent = "Remove this section marker? Your recording and notes stay unchanged.";
        remove.textContent = "Confirm removal";
        save.disabled = true;
      } else {
        dialog.close();
        saveSection(editingBar, "");
      }
    });
    dialog.querySelector("form").addEventListener("submit", event => {
      event.preventDefault();
      if (save.disabled) return;
      dialog.close();
      saveSection(editingBar, nameField.value.trim());
    });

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
        // The native scrollbar rounds to a pixel. Don't report an extra bar
        // on either side when the measured span is off by that fraction.
        const span = end - start;
        const margin = Math.min(bar * .04, span * .002);
        const from = barAt(start + margin), to = barAt(end - margin);
        const text = from === to ? "Bar " + from : "Bars " + from + "–" + to;
        if (range.textContent !== text) range.textContent = text;
        previous.disabled = start <= margin;
        nextView.disabled = end >= duration - margin;
        const preset = [1, 2, 4, 8, 16].find(n => Math.abs(span - n * bar) <= margin);
        size.value = visible.hidden ? "0" : String(preset || -1);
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
      const changedBar = currentBar !== measure + 1;
      currentBar = measure + 1;
      if (refresh || changedBar) showSection();
      if (document.activeElement !== field && Number(field.value) !== currentBar) field.value = currentBar;
      const pulse = Math.floor((musicalTime - measure * bar) / beat + 1e-9);
      lane.setAttribute("aria-valuetext",
        "Bar " + (measure + 1) + ", beat " + (pulse + 1) + ", " + position.toFixed(2) + " seconds");
    }

    function update({ notes = [], strings = [], durationSec, bpm, beatsPerBar, grid, tuning, sections }) {
      const count = strings.length || 6;
      const newLength = duration !== durationSec;
      duration = Number.isFinite(durationSec) ? Math.max(0, durationSec) : 0;
      beat = 60 / (bpm > 0 ? Math.min(bpm, 300) : 120);
      bar = beat * (beatsPerBar > 0 ? beatsPerBar : 4);
      bars = Math.ceil(duration / bar - 1e-9);
      nav.hidden = !duration;
      field.max = bars;
      total.textContent = "/ " + bars;
      for (const option of size.options) option.disabled = Number(option.value) < 0 || Number(option.value) >= bars;
      step = grid ? 4 * beat / grid : 0.1;
      svg.setAttribute("viewBox", `0 0 ${width} ${count * 10}`);
      drawSections(sections, count);
      const rules = [], blocks = [], flags = [];
      for (let row = 0; row < count; ++row) rules.push(`M0 ${row * 10 + 5}H${width}`);
      const stride = 2 ** Math.max(0, Math.ceil(Math.log2(bars / 36)));
      for (let i = stride; i < bars; i += stride) {
        rules.push(`M${Math.round(i * bar / duration * width)} 0V${count * 10}`);
      }
      positions.clear();
      // Keep very short attacks visible in long takes, and leave rests clear.
      const w = Math.max(11, Math.min(132, Math.round(width * 0.8 * step / (duration || 1))));
      const compact = notes.length > 512;
      for (const note of notes) {
        const x = clamp(Math.round(note.onsetSec / (duration || 1) * width - w / 2), width - w);
        const y = (note.stringNumber - 1) * 10;
        const block = `M${x} ${y + 1}h${w}v8h-${w}z`;
        blocks.push(compact ? `M${x} ${y + 3}h${w}v4h-${w}z` : block);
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
      if (!drag && duration) {
        const bounds = lane.getBoundingClientRect();
        const seconds = clamp((event.clientX - bounds.left) * duration / bounds.width, duration);
        const section = sectionAt(barAt(seconds));
        lane.title = (section ? section.name + " · " : "") + "Bar " + barAt(seconds) +
          " · Click to seek" + (visible.hidden ? "" : " · Drag to pan");
      }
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
    function resetInteraction() {
      // An asynchronous take switch can resolve after a dialog opens. Do not
      // let an edit or a pointer gesture leak across that boundary.
      if (dialog.open) dialog.close();
      typing = false;
      field.blur();
      drag = null;
      lane.classList.remove("is-panning");
    }
    return { update, track, page, resetInteraction, focusBar() { field.focus(); field.select(); } };
  };
})();
