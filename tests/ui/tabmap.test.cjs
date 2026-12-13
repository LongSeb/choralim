// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const script = fs.readFileSync(path.join(__dirname, "../../ui/src/tabmap.js"), "utf8");
const take = {
  bpm: 120, grid: 16, beatsPerBar: 4, durationSec: 8, tuning: "E Standard",
  strings: Array.from({ length: 6 }, (_, i) => ({ stringNumber: i + 1 })),
  notes: [
    { id: 5, stringNumber: 1, onsetSec: 0, confidence: 0.85 },
    { id: 8, stringNumber: 6, onsetSec: 4, confidence: 0.84 },
    { id: 2, stringNumber: 2, onsetSec: 4, confidence: 0.6, edited: true }
  ]
};

function openMap(t) {
  const { window } = new JSDOM('<div id="tabMap"></div>', { runScripts: "outside-only" });
  t.after(() => window.close());
  window.eval(script);
  const root = window.document.getElementById("tabMap");
  const seeks = [], pans = [];
  const map = window.ChoralimTabMap(root, {
    seek(value) { seeks.push(value); },
    pan(value) { pans.push(value); }
  });
  const lane = root.querySelector('[role="slider"]');
  lane.getBoundingClientRect = () => ({ left: 20, width: 800 });
  map.update(take);
  return {
    ...map, lane, seeks, pans, root,
    element: name => root.querySelector(".tab-map-" + name),
    pointer(type, clientX, button = 0) {
      lane.dispatchEvent(new window.MouseEvent(type, { clientX, button }));
    },
    key(key, shiftKey = false) {
      const event = new window.KeyboardEvent("keydown", { key, shiftKey, cancelable: true });
      lane.dispatchEvent(event);
      return event.defaultPrevented;
    }
  };
}

test("The whole-score map marks every attack, real bars and unedited notes below 85% confidence", t => {
  const { element, track, update } = openMap(t);
  const drawing = name => element(name).getAttribute("d");
  const count = name => drawing(name).split("M").length - 1;
  assert.equal(element("caption").firstChild.textContent, "3 notes · Check 1 position");
  assert.equal(element("caption").lastChild.textContent, "E Standard · 4/4 · 16th grid");
  assert.equal(count("marks"), 3);
  assert.equal(count("review"), 1);
  assert.equal(count("lines"), 6 + 3);
  assert.match(drawing("lines"), /M2500 0V60/);
  assert.match(drawing("marks"), /^M0 1/);
  const attacks = drawing("marks");
  track({ positionSec: 4.3, selectedId: 8, startSec: 2, endSec: 4 });
  assert.equal(element("head").style.left, "53.75%");
  assert.equal(element("window").style.left, "25%");
  assert.equal(element("window").style.width, "25%");
  assert.equal(drawing("marks"), attacks);
  assert.match(drawing("selection"), /^M\d+ 51h/);

  update({ ...take, bpm: 90, beatsPerBar: 3, grid: 32, tuning: "Drop A",
    strings: [...take.strings, { stringNumber: 7 }],
    notes: [{ ...take.notes[1], stringNumber: 7, edited: true }] });
  assert.equal(element("caption").firstChild.textContent, "1 note");
  assert.equal(element("caption").lastChild.textContent, "Drop A · 3/4 · 32nd grid");
  assert.equal(count("lines"), 7 + 3);
  assert.equal(count("review"), 0);
  assert.match(drawing("selection"), /^M\d+ 61h/);
  assert.equal(element("window").style.left, "25%");
  track({ selectedId: undefined });
  assert.equal(drawing("selection"), "");
});

test("A click seeks, while dragging a zoomed window preserves its grab point without seeking", t => {
  const { pointer, track, pans, seeks, key, lane } = openMap(t);
  track({ startSec: 2, endSec: 4 });
  pointer("pointerdown", 320);
  pointer("pointermove", 322);
  pointer("pointerup", 320);
  assert.deepEqual(seeks, [3]);
  assert.deepEqual(pans, []);
  pointer("pointerdown", 320);
  pointer("pointermove", 520);
  pointer("pointermove", 990);
  pointer("pointermove", 10);
  pointer("pointerup", 10);
  assert.deepEqual(pans, [4, 6, 0]);
  assert.deepEqual(seeks, [3]);
  pointer("pointerdown", 700);
  pointer("pointermove", 620);
  assert.equal(key("Escape"), true);
  pointer("pointerup", 620);
  assert.deepEqual(pans.slice(-2), [5, 2]);
  assert.deepEqual(seeks, [3]);
  assert.equal(lane.classList.contains("is-panning"), false);
  pointer("pointerdown", 200, 2);
  pointer("pointerup", 200, 2);
  assert.deepEqual(seeks, [3]);
});

test("Overview keyboard navigation uses tempo and grid and works with empty measures", t => {
  const { key, lane, track, update, element, seeks, pans } = openMap(t);
  track({ positionSec: 2, startSec: 1, endSec: 5 });
  assert.equal(lane.getAttribute("aria-valuetext"), "Bar 2, beat 1, 2.00 seconds");
  for (const name of ["ArrowRight", "PageUp", "PageDown", "Home", "End"]) assert.equal(key(name), true);
  assert.deepEqual(seeks, [2.125, 0, 4, 0, 8]);
  key("ArrowRight", true);
  assert.deepEqual(pans, [3]);
  assert.equal(key(" "), false);
  update({ ...take, grid: 0, notes: [], bpm: 60, beatsPerBar: 3 });
  assert.equal(element("caption").firstChild.textContent, "0 notes");
  assert.equal(element("caption").lastChild.textContent, "E Standard · 3/4 · Free timing");
  key("PageDown");
  assert.equal(seeks.at(-1), 5);
  update({ durationSec: 0, notes: [] });
  assert.equal(lane.tabIndex, -1);
  assert.equal(element("head").hidden, true);
  assert.equal(element("window").hidden, true);
  assert.equal(key("ArrowLeft"), false);
});
