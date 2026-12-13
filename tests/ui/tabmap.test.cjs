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
  const seeks = [], pans = [], frames = [], edits = [];
  window.HTMLDialogElement.prototype.showModal = function () { this.open = true; };
  window.HTMLDialogElement.prototype.close = function () { this.open = false; };
  const map = window.ChoralimTabMap(root, {
    seek(value) { seeks.push(value); },
    pan(value) { pans.push(value); },
    frame(left, seconds) { frames.push([left, seconds]); },
    saveSection(bar, name) { edits.push({ bar, name }); }
  });
  const lane = root.querySelector('[role="slider"]');
  lane.getBoundingClientRect = () => ({ left: 20, width: 800 });
  map.update(take);
  return {
    ...map, lane, seeks, pans, frames, edits, root,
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

test("Bar navigation pages without seeking, includes the final partial bar and protects typed values", t => {
  const { update, track, focusBar, root, seeks, pans, frames, element } = openMap(t);
  const { KeyboardEvent, Event } = root.ownerDocument.defaultView;
  const [previous, next] = root.querySelectorAll("button");
  const field = root.querySelector("input");
  const size = root.querySelector("select");
  update({ ...take, durationSec: 299, notes: [] });
  assert.equal(field.max, "150");
  assert.equal(size.value, "0");
  assert.equal(root.querySelector(".bar-window").textContent, "Bars 1–150");
  assert.equal(element("lines").getAttribute("d").split("V").length - 1, 18);
  assert.ok(previous.disabled && next.disabled);
  track({ positionSec: 13.2 });
  size.value = "8";
  size.dispatchEvent(new Event("change"));
  assert.deepEqual(frames, [[12, 16]]);
  track({ startSec: 12, endSec: 28 });
  assert.equal(root.querySelector(".bar-window").textContent, "Bars 7–14");
  next.click();
  previous.click();
  assert.deepEqual(pans, [28, 0]);
  assert.deepEqual(seeks, []);
  focusBar();
  field.value = 145;
  track({ positionSec: 14.2 });
  assert.equal(field.value, "145");
  field.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape" }));
  assert.equal(field.value, "8");
  assert.deepEqual(seeks, []);
  focusBar();
  field.value = 999;
  field.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter" }));
  assert.deepEqual(seeks, [298]);
  assert.equal(pans.at(-1), 283);
  track({ startSec: 283, endSec: 299, positionSec: 299 });
  assert.equal(field.value, "150");
  assert.equal(next.disabled, true);
});

test("Jumping from Fit frames an excerpt and honors fractional three-beat bars", t => {
  const { update, track, focusBar, root, seeks, frames, pans } = openMap(t);
  const field = root.querySelector("input");
  const { Event } = root.ownerDocument.defaultView;
  const bar = 60 / 137 * 3;
  update({ ...take, bpm: 137, beatsPerBar: 3, durationSec: 120 * bar });
  assert.equal(field.max, "120");
  focusBar();
  field.value = 68;
  field.dispatchEvent(new Event("input"));
  field.blur();
  assert.deepEqual(seeks, [67 * bar]);
  assert.deepEqual(frames, [[67 * bar, 4 * bar]]);
  assert.deepEqual(pans, []);
  track({ startSec: 67 * bar - 0.00005, endSec: 71 * bar + 0.00005 });
  assert.equal(root.querySelector(".bar-window").textContent, "Bars 68–71");
  assert.equal(root.querySelector("select").value, "4");
});

test("Section markers stay on bars, preserve names and reappear after undoing a trim", t => {
  const { update, track, root, element, seeks, frames } = openMap(t);
  const nav = root.querySelector(".section-nav");
  const picker = nav.querySelector("select");
  assert.equal(nav.hidden, true);
  const sections = [{bar: 30, name: "Verse 2"}, {bar: 1, name: "Intro"}, {bar: 12, name: "Lead <&> rhythm"}];
  update({ ...take, sections: [] });
  assert.equal(nav.hidden, false);
  assert.equal(picker.disabled, true);
  update({ ...take, durationSec: 90, sections });
  assert.deepEqual(Array.from(picker.options, option => option.text),
    ["Intro", "1 · Intro", "12 · Lead <&> rhythm", "30 · Verse 2"]);
  assert.equal(element("sections").getAttribute("d").split("M").length - 1, 3);
  track({ positionSec: 24 });
  assert.equal(picker.options[0].text, "Lead <&> rhythm");
  picker.value = 30;
  picker.dispatchEvent(new root.ownerDocument.defaultView.Event("change"));
  assert.deepEqual(seeks, [58]);
  assert.deepEqual(frames, [[58, 8]]);
  update({ ...take, durationSec: 24, sections });
  assert.equal(picker.options.length, 3);
  update({ ...take, durationSec: 90, sections });
  assert.equal(picker.options.length, 4);
  update({ ...take, durationSec: 90, sections, bpm: 60 });
  assert.equal(picker.options.length, 3);
});

test("Creating, renaming and removing sections targets the original bar during playback", t => {
  const { update, track, root, edits } = openMap(t);
  const { Event } = root.ownerDocument.defaultView;
  const dialog = root.querySelector("dialog");
  const open = root.querySelector(".section-nav button");
  const name = dialog.querySelector("input");
  const [remove, cancel, save] = dialog.querySelectorAll("button");
  const enter = value => {
    name.value = value;
    name.dispatchEvent(new Event("input"));
    save.click();
  };
  update({ ...take, sections: [] });
  track({ positionSec: 2.01 });
  open.click();
  assert.equal(remove.hidden, true);
  enter("  ");
  enter("x".repeat(41));
  assert.ok(dialog.open && save.disabled);
  track({ positionSec: 4.3 });
  enter("  Verse  ");
  assert.deepEqual(edits, [{bar: 2, name: "Verse"}]);
  assert.equal(dialog.open, false);
  update({ ...take, sections: [{bar: 2, name: "Verse"}] });
  track({ positionSec: 2 });
  open.click();
  assert.equal(name.value, "Verse");
  assert.equal(save.disabled, true);
  enter("Chorus");
  assert.deepEqual(edits.at(-1), {bar: 2, name: "Chorus"});
  open.click();
  remove.click();
  cancel.click();
  assert.equal(edits.length, 2);
  open.click();
  remove.click();
  remove.click();
  assert.deepEqual(edits.at(-1), {bar: 2, name: ""});
  update({ ...take, sections: Array.from({length:64}, (_, i) => ({bar: i + 2, name: "Part"})) });
  track({ positionSec: 0 });
  assert.equal(open.disabled, true);
  track({ positionSec: 2 });
  assert.equal(open.disabled, false);
});
