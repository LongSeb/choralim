// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const source = fs.readFileSync(path.join(__dirname, "../../ui/src/fretboard.js"), "utf8");
const standard = [64, 59, 55, 50, 45, 40];
const at = (stringNumber, fret) => ({ stringNumber, fret });

function setup(t) {
  const { window: w } = new JSDOM('<div id="tabFretboard"></div>', { runScripts: "outside-only" });
  t.after(() => w.close());
  const root = w.document.getElementById("tabFretboard");
  w.eval(source);
  const edits = [], previews = [];
  const save = p => p && at(p.stringNumber, p.fret);
  const neck = w.ChoralimFretboard(root, {
    pitchName: midi => "MIDI " + midi,
    preview: p => previews.push(save(p)),
    commit: p => edits.push(save(p))
  });
  const grid = root.querySelector('[role="grid"]');
  const cell = (s, f) => grid.querySelector(`[data-string="${s}"][data-fret="${f}"]`);
  const selected = () => grid.querySelector('[aria-selected="true"]');
  const options = () => Array.from(grid.querySelectorAll(".is-alternative"),
    el => at(Number(el.dataset.string), Number(el.dataset.fret)));
  const update = (note, midi = standard, blocked = []) => {
    const strings = midi.map((midiNote, i) => ({ midiNote, stringNumber: i + 1 }));
    neck.update(note, strings, p => {
      const pitch = midi[p.stringNumber - 1] + p.fret;
      return strings.map(s => at(s.stringNumber, pitch - s.midiNote))
        .filter(q => q.stringNumber !== p.stringNumber && q.fret >= 0 && q.fret <= 24);
    }, new Set(blocked));
  };
  let capture = null;
  grid.setPointerCapture = id => { capture = id; };
  grid.hasPointerCapture = id => capture === id;
  grid.releasePointerCapture = () => { capture = null; };
  const pointer = (type, target, id = 4) => {
    w.document.elementFromPoint = () => target;
    const event = new w.MouseEvent(type, { bubbles: true, cancelable: true });
    Object.defineProperty(event, "pointerId", { value: id });
    (capture === id ? grid : target).dispatchEvent(event);
  };
  const key = key => {
    const event = new w.KeyboardEvent("keydown", { key, bubbles: true, cancelable: true });
    w.document.activeElement.dispatchEvent(event);
    assert.equal(event.defaultPrevented, true);
  };
  update({ id: 1, ...at(2, 5) });
  return { w, root, grid, cell, selected, options, edits, previews, update, pointer, key };
}

test("Fret 5 to 8 changes the pitch and every ring, including open and high frets", t => {
  const { selected, options, edits, update, cell } = setup(t);
  assert.equal(selected(), cell(2, 5));
  assert.deepEqual(options(), [at(1, 0), at(3, 9), at(4, 14), at(5, 19), at(6, 24)]);
  cell(2, 8).click();
  assert.deepEqual(edits, [at(2, 8)]);
  update({ id: 1, ...at(2, 8) });
  assert.deepEqual(options(), [at(1, 3), at(3, 12), at(4, 17), at(5, 22)]);
  assert.match(cell(3, 12).getAttribute("aria-label"), /MIDI 67.*same pitch/);
  cell(3, 12).click();
  assert.deepEqual(edits, [at(2, 8), at(3, 12)]);
});

test("Dragging previews across strings without committing until release", t => {
  const { selected, options, edits, previews, cell, pointer, update } = setup(t);
  pointer("pointerdown", selected());
  pointer("pointermove", cell(2, 8));
  assert.equal(selected(), cell(2, 8));
  assert.equal(options()[0].fret, 3);
  update({ id: 1, ...at(2, 5) }); // An unchanged host snapshot does not cancel the drag.
  assert.equal(selected(), cell(2, 8));
  pointer("pointermove", cell(6, 24), 9);
  pointer("pointermove", cell(5, 3));
  assert.equal(selected(), cell(5, 3));
  assert.deepEqual(options(), [at(6, 8)]);
  assert.deepEqual(previews, [at(2, 8), at(5, 3)]);
  assert.equal(edits.length, 0);
  pointer("pointerup", cell(5, 3));
  assert.deepEqual(edits, [at(5, 3)]);
  assert.equal(previews.at(-1), null);
});

test("Lost capture, cancel, blur, leaving the board and a new selection never write an edit", t => {
  const { w, selected, grid, cell, edits, previews, update, pointer, key } = setup(t);
  for (const stop of ["lostpointercapture", "pointercancel", "blur", "off", "Escape", "change"]) {
    pointer("pointerdown", selected());
    pointer("pointermove", cell(1, 2));
    if (stop === "change") update({ id: 2, ...at(2, 1) });
    else if (stop === "off") pointer("pointerup", null);
    else if (stop === "Escape") key("Escape");
    else if (stop === "blur") w.dispatchEvent(new w.Event("blur"));
    else pointer(stop, grid);
    assert.equal(grid.hasPointerCapture(4), false);
    assert.equal(selected(), cell(2, stop === "change" ? 1 : 5));
    assert.equal(previews.at(-1), null);
    assert.equal(edits.length, 0);
  }
});

test("Keyboard previews skip occupied strings and use one Tab stop in seven-string tunings", t => {
  const { root, grid, cell, selected, edits, update, pointer, options, key } = setup(t);
  update({ id: 5, ...at(7, 12) }, [...standard, 33], [6]);
  assert.equal(grid.querySelectorAll('[role="gridcell"]').length, 175);
  assert.deepEqual(options(), [at(5, 0)]);
  cell(6, 5).click();
  pointer("pointerdown", selected());
  pointer("pointerup", cell(6, 5));
  assert.equal(edits.length, 0);
  selected().focus();
  key("ArrowUp");
  assert.equal(selected(), cell(5, 12));
  key("End");
  assert.equal(selected(), cell(5, 24));
  key("Escape");
  assert.equal(selected(), cell(7, 12));
  key("Home");
  key("ArrowRight");
  key("Enter");
  assert.deepEqual(edits, [at(7, 1)]);
  assert.equal(root.querySelectorAll('[tabindex="0"]').length, 1);
  update(null, []);
  assert.equal(root.hidden, true);
});
