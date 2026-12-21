// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const source = fs.readFileSync(path.join(__dirname, "../../ui/src/performance.js"), "utf8");
const plain = value => JSON.parse(JSON.stringify(value));

function setup(t, saved) {
  const { window: w } = new JSDOM("<div></div>", { runScripts: "outside-only" });
  t.after(() => w.close());
  w.URL.createObjectURL = () => "blob:neck";
  w.URL.revokeObjectURL = () => {};
  w.eval(source);
  const root = w.document.querySelector("div");
  const find = selector => root.querySelector(selector);
  const view = w.ChoralimPerformance(root);
  const movie = find("video");
  Object.defineProperties(movie, {
    duration: { value: 15 }, videoWidth: { value: 1080 }, videoHeight: { value: 1920 }
  });
  movie.load = () => {};
  view.layout("split");
  view.update({ phase: "empty" });
  view.video(new w.Blob(), 0.75, [], saved);
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  const target = find(".perf-target");
  target.getBoundingClientRect = () => ({ left: 110, top: 20, width: 450, height: 800 });
  const mark = (x, y) => target.dispatchEvent(new w.MouseEvent("click", {
    detail: 1, clientX: 110 + x * 450, clientY: 20 + y * 800
  }));
  const key = (key, shiftKey = false) => w.document.activeElement.dispatchEvent(
    new w.KeyboardEvent("keydown", { key, shiftKey, bubbles: true, cancelable: true }));
  const select = (selector, value) => {
    const field = find(selector);
    field.value = String(value);
    field.dispatchEvent(new w.Event("change", { bubbles: true }));
  };
  const seek = time => {
    const input = find(".perf-scrub input");
    input.value = time;
    input.dispatchEvent(new w.Event("input"));
  };
  const map = find(".perf-map"), apply = find(".neck-apply");
  const step = () => find(".perf-step").textContent;
  return { w, view, root, movie, target, mark, key, find, select, seek, map, apply, step };
}

test("Two cropped wires guide four ordered marks and preview perspective before committing", t => {
  const { view, root, seek, map, apply, step, mark, select, target, find } = setup(t);
  seek(6.4);
  map.click();
  assert.equal(find(".neck-mode").value, "corners");
  assert.match(step(), /High E at nut/);
  select(".perf-origin", 12);
  select(".neck-end", 24);
  assert.match(step(), /1\/4 .*High E at fret 12/);
  mark(-0.1, 0.3);
  assert.equal(root.querySelectorAll(".neck-grid circle").length, 0);
  mark(0.1, 0.3);
  assert.match(step(), /2\/4 .*Low E at fret 12/);
  mark(0.1, 0.7);
  assert.match(step(), /3\/4 .*High E at fret 24/);
  mark(0.9, 0.4);
  assert.match(step(), /4\/4 .*Low E at fret 24/);
  mark(0.9, 0.6);
  assert.equal(view.neck(), null);
  assert.equal(apply.hidden, false);
  assert.equal(root.querySelectorAll(".neck-grid circle").length, 4);
  assert.equal(root.querySelectorAll(".neck-wire").length, 11);
  assert.equal(root.querySelectorAll(".neck-string").length, 4);
  // The far wire is half as tall. The projected position of fret 18
  // is 2t / (1 + t) of the way across the cropped image span.
  const fraction = (0.5 - 2 ** (-18 / 12)) / 0.25;
  const wire = root.querySelectorAll(".neck-wire")[5];
  assert.ok(Math.abs(parseFloat(wire.getAttribute("x1")) - (10 + 80 * 2 * fraction / (1 + fraction))) < 1e-8);
  target.click();
  assert.equal(target.getAttribute("aria-pressed"), "false");
  target.click();
  assert.equal(target.getAttribute("aria-pressed"), "true");
  apply.click();
  assert.deepEqual(plain(view.neck()), {
    x0: -1.5, y0: 0.5, x12: 0.1, y12: 0.5, firstFret: 12, lastFret: 24,
    points: [{ x: 0.1, y: 0.3 }, { x: 0.1, y: 0.7 }, { x: 0.9, y: 0.4 }, { x: 0.9, y: 0.6 }],
    timeSec: 6.4
  });
  assert.equal(root.ownerDocument.activeElement, map);
});

test("Restored points stay isolated while comparing the saved frame, resetting and cancelling", t => {
  const saved = { x0: 0.8, y0: 0.5, x12: 0.3, y12: 0.5, firstFret: 0, lastFret: 12,
    points: [{ x: 0.8, y: 0.6 }, { x: 0.8, y: 0.4 }, { x: 0.3, y: 0.7 }, { x: 0.3, y: 0.3 }],
    timeSec: 2.5 };
  const { view, find, map, movie, seek, key, mark, step } = setup(t, structuredClone(saved));
  view.neck().points[0].x = 1;
  seek(9);
  map.click();
  assert.equal(movie.currentTime, 2.5);
  assert.match(step(), /Check grid/);
  assert.equal(find(".neck-grid circle").getAttribute("cx"), "80%");
  find(".neck-reset").click();
  assert.equal(movie.currentTime, 9);
  assert.equal(find(".neck-grid circle"), null);
  mark(0.3, 0.2);
  key("Escape");
  assert.deepEqual(plain(view.neck()), saved);
  assert.equal(movie.currentTime, 9);
  // Takes with pose overlays can have no legacy hand-marker samples.
  view.update({ phase: "ready", positionSec: 3 });
  assert.equal(map.hidden, false);
  map.click();
  assert.match(step(), /Check grid/);
  assert.equal(movie.currentTime, saved.timeSec);
  view.tracking(false);
  assert.equal(view.neck(), null);
});

test("Live seven-string preview uses the two outer strings and freezes through verification", t => {
  const { w, view, map, find, root, mark, step, apply } = setup(t);
  const strings = [64, 59, 55, 50, 45, 40, 35].map((midiNote, i) => ({ midiNote, stringNumber: i + 1 }));
  view.video(null);
  view.update({ phase: "empty", strings: strings.reverse() });
  view.preview("AAAA");
  const image = find("img");
  Object.defineProperties(image, { naturalWidth: { value: 450 }, naturalHeight: { value: 800 } });
  image.dispatchEvent(new w.Event("load"));
  map.click();
  mark(0.1, 0.2);
  assert.match(step(), /Low B at nut/);
  mark(0.1, 0.6);
  mark(0.8, 0.3);
  mark(0.8, 0.7);
  view.preview("BBBB");
  assert.equal(image.src, "data:image/jpeg;base64,AAAA");
  assert.equal(root.querySelectorAll(".neck-string").length, 5);
  apply.click();
  assert.equal(view.neck().timeSec, 0);
  view.preview("CCCC");
  assert.equal(image.src, "data:image/jpeg;base64,CCCC");
});

test("A reversed neck accepts either orientation and rejects duplicate or crossed corners", t => {
  const { map, mark, step, apply, view, select, find } = setup(t);
  map.click();
  select(".perf-origin", 23);
  assert.equal(find(".neck-end").value, "24");
  select(".neck-end", 9);
  assert.equal(find(".perf-origin").value, "8");
  mark(0.9, 0.8);
  mark(0.9, 0.8);
  assert.match(step(), /too close/);
  mark(0.9, 0.4);
  mark(0.2, 0.5);
  mark(0.2, 0.7);
  assert.match(step(), /string order/);
  assert.equal(apply.hidden, true);
  mark(0.2, 0.15);
  apply.click();
  assert.equal(view.neck().lastFret, 9);
});

test("Keyboard aim, undo and confirmation work without a pointer", t => {
  const { map, w, key, target, view, step, apply } = setup(t);
  map.click();
  assert.equal(w.document.activeElement, target);
  assert.match(target.getAttribute("aria-label"), /arrows.*Enter/);
  target.click();
  key("ArrowDown", true);
  target.click();
  key("ArrowRight", true);
  key("ArrowUp", true);
  target.click();
  key("ArrowDown", true);
  target.click();
  assert.equal(w.document.activeElement, apply);
  key("Backspace");
  assert.match(step(), /4\/4/);
  assert.equal(w.document.activeElement, target);
  key("ArrowDown");
  target.click();
  apply.click();
  assert.equal(view.neck().points[3].y, 0.555);
  assert.equal(view.neck().points[2].y, 0.5);
});
