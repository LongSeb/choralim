// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";

  const pitchNames = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];
  const pitchName = midi => pitchNames[midi % 12] + (Math.floor(midi / 12) - 1);
  const same = (a, b) => a?.stringNumber === b?.stringNumber && a?.fret === b?.fret;
  const inlays = new Set([3, 5, 7, 9, 12, 15, 17, 19, 21, 24]);

  // All position changes are speculative until release. The host owns the
  // current note and history, including which strings a chord already uses.
  window.ChoralimFretboard = function (root, { preview, commit }) {
    const make = (parent, className, role) => {
      const element = document.createElement("div");
      element.className = className;
      if (role) element.setAttribute("role", role);
      parent.append(element);
      return element;
    };
    root.classList.add("neck");
    const grid = make(root, "neck-grid", "grid");
    grid.setAttribute("aria-label", "Fretboard");
    const help = make(root, "sr-only");
    help.id = root.id + "-instructions";
    help.textContent = "Drag the solid dot to edit the note. Click a ring to keep the pitch. " +
      "Use the arrow keys to preview a position, Enter to apply or Escape to cancel.";
    grid.setAttribute("aria-describedby", help.id);
    const rail = make(root, "neck-rail");
    rail.setAttribute("aria-hidden", "true");
    // Follow the shortening scale length without sacrificing the hit area
    // at the 24th fret on small displays.
    const frets = Array.from({ length: 25 }, (_, i) => i);
    const widths = frets.slice(1).map(fret => (0.55 + 2 ** (-fret / 12)).toFixed(3) + "fr");
    root.style.setProperty("--neck-columns", "34px 30px " + widths.join(" "));
    const numbers = frets.map(fret => {
      const number = make(rail, "neck-number");
      number.style.gridColumn = fret + 2;
      number.textContent = fret;
      if (inlays.has(fret)) number.classList.add("inlaid");
      return number;
    });
    const hardware = make(grid, "neck-hardware");
    hardware.setAttribute("aria-hidden", "true");
    for (const fret of frets) {
      const wire = make(hardware, "neck-wire");
      wire.style.gridColumn = fret + 2;
      if (inlays.has(fret)) wire.classList.add(fret % 12 ? "inlay" : "double-inlay");
    }

    let selected = null;
    let candidate = null;
    let pointer = null;
    let tuning = "";
    let blocked = new Set();
    let optionsFor;
    let rows = [];
    let marked = [];
    let current = null;
    const cellAt = p => rows[p.stringNumber - 1]?.cells[p.fret];
    const allowed = p => p && !blocked.has(p.stringNumber) && cellAt(p);
    const position = el => {
      const cell = el?.closest(".neck-cell");
      if (cell && grid.contains(cell))
        return { stringNumber: Number(cell.dataset.string), fret: Number(cell.dataset.fret) };
      return null;
    };
    const focus = p => cellAt(p)?.focus({ preventScroll: true });

    function build(strings) {
      for (const row of rows) row.el.remove();
      current = null;
      marked = [];
      root.style.setProperty("--neck-strings", strings.length);
      root.classList.toggle("seven-strings", strings.length === 7);
      rows = strings.map(({ stringNumber, midiNote }) => {
        const el = make(grid, "neck-row", "row");
        if (stringNumber >= 4) el.classList.add("wound");
        const label = make(el, "neck-tuning", "rowheader");
        label.textContent = pitchName(midiNote);
        const cells = frets.map(fret => {
          const cell = make(el, "neck-cell", "gridcell");
          cell.dataset.string = stringNumber;
          cell.dataset.fret = fret;
          cell.tabIndex = -1;
          cell.dataset.label = pitchName(midiNote + fret) + " · String " + stringNumber +
            (fret ? ", fret " + fret : ", open");
          cell.title = cell.dataset.label;
          cell.setAttribute("aria-label", cell.dataset.label);
          return cell;
        });
        return { el, cells };
      });
    }

    function paint(p) {
      if (current) {
        current.tabIndex = -1;
        current.title = current.dataset.label;
        current.removeAttribute("aria-selected");
        current.parentElement.classList.remove("is-current");
        numbers[current.dataset.fret].classList.remove("is-current");
      }
      for (const cell of marked) {
        cell.classList.remove("is-alternative");
        cell.title = cell.dataset.label;
        cell.setAttribute("aria-label", cell.dataset.label);
      }
      current = cellAt(p);
      current.title = current.dataset.label + " · Drag to edit";
      current.tabIndex = 0;
      current.setAttribute("aria-selected", "true");
      current.parentElement.classList.add("is-current");
      numbers[p.fret].classList.add("is-current");
      marked = [];
      for (const alt of optionsFor(p)) {
        const cell = allowed(alt);
        if (!cell || cell === current) continue;
        cell.classList.add("is-alternative");
        cell.title = cell.dataset.label + " · Move here at the same pitch";
        cell.setAttribute("aria-label", cell.dataset.label + ", same pitch");
        marked.push(cell);
      }
    }

    function show(p) {
      const next = allowed(p) && !same(p, selected) ? p : null;
      if (same(candidate, next)) return;
      candidate = next;
      paint(candidate || selected);
      preview(candidate);
    }

    function cancel() {
      const id = pointer;
      pointer = null;
      grid.classList.remove("dragging");
      if (id !== null && grid.hasPointerCapture?.(id)) grid.releasePointerCapture(id);
      if (candidate) show(null);
    }

    function apply(p) {
      cancel();
      if (selected && allowed(p) && !same(p, selected)) commit(p);
    }

    function update(note, strings, choices, occupied = new Set()) {
      const key = strings.map(s => s.midiNote).join(",");
      const wasFocused = grid.contains(document.activeElement);
      if (!note || note.id !== selected?.id || !same(note, selected) || key !== tuning ||
          (candidate && occupied.has(candidate.stringNumber))) cancel();
      selected = note;
      root.hidden = !note;
      if (!note) return;
      if (key !== tuning) {
        tuning = key;
        build(strings);
      }
      optionsFor = choices;
      blocked = occupied;
      rows.forEach(({ el }, i) => {
        el.setAttribute("aria-disabled", String(blocked.has(i + 1)));
      });
      paint(candidate || selected);
      if (wasFocused && pointer === null) focus(candidate || selected);
    }

    // Capture the gesture on the stable grid, then hit-test through the
    // capture. Releasing over the labels, a blocked string or off-board cancels.
    const hit = e => position(document.elementFromPoint(e.clientX, e.clientY));
    grid.addEventListener("pointerdown", event => {
      if (!selected || pointer !== null || event.button !== 0 || event.isPrimary === false) return;
      const p = position(event.target);
      if (!allowed(p)) return;
      cancel();
      if (!same(p, selected)) return;
      event.preventDefault();
      focus(selected);
      grid.setPointerCapture(event.pointerId);
      pointer = event.pointerId;
      grid.classList.add("dragging");
    });
    grid.addEventListener("pointermove", event => {
      if (pointer === event.pointerId) show(hit(event));
    });
    grid.addEventListener("pointerup", event => {
      if (pointer === event.pointerId) apply(hit(event));
    });
    for (const type of ["pointercancel", "lostpointercapture"]) {
      grid.addEventListener(type, event => {
        if (pointer === event.pointerId) cancel();
      });
    }
    grid.addEventListener("click", event => {
      const p = position(event.target);
      if (pointer === null && selected && allowed(p)) apply(p);
    });
    grid.addEventListener("focusout", event => {
      if (!grid.contains(event.relatedTarget)) cancel();
    });
    window.addEventListener("blur", cancel);

    grid.addEventListener("keydown", event => {
      if (!selected || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
      if (event.key === "Escape") {
        event.preventDefault();
        cancel();
        focus(selected);
        return;
      }
      if (pointer !== null) return;
      const { stringNumber, fret } = candidate || selected;
      let nextString = stringNumber, nextFret = fret;
      switch (event.key) {
        case "ArrowLeft": --nextFret; break;
        case "ArrowRight": ++nextFret; break;
        case "ArrowUp":
        case "ArrowDown":
          do nextString += event.key === "ArrowUp" ? -1 : 1;
          while (blocked.has(nextString));
          break;
        case "Home": nextFret = 0; break;
        case "End": nextFret = 24; break;
        case "Enter":
        case " ":
          event.preventDefault();
          if (!event.repeat) apply(candidate);
          return;
        default: return;
      }
      event.preventDefault();
      const next = { stringNumber: nextString, fret: nextFret };
      if (!allowed(next)) return;
      show(next);
      focus(next);
    });
    return { update, cancel };
  };
})();
