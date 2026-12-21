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

test("A new camera preview reuses only committed live geometry, independent of movies and older takes", t => {
  const { w, view, movie, map, apply, mark, select, root, key, find } = setup(t);
  const image = find("img");
  Object.defineProperties(image, { naturalWidth: { value: 450 }, naturalHeight: { value: 800 } });
  function preview() {
    view.update({ phase: "empty" });
    view.preview("AAAA");
    image.dispatchEvent(new w.Event("load"));
  }
  const forget = find(".neck-forget");
  view.video(null);
  preview();
  assert.equal(forget.hidden, true);
  map.click();
  select(".perf-origin", 4);
  select(".neck-end", 16);
  mark(.1, .3);
  mark(.1, .7);
  mark(.8, .4);
  mark(.8, .6);
  apply.click();
  const saved = plain(view.neck());
  assert.equal(saved.timeSec, 0);
  assert.equal(forget.hidden, false);
  view.update({ phase: "recording" });
  assert.equal(forget.hidden, true);
  assert.equal(find(".neck-preview").hasAttribute("hidden"), true);
  view.update({ phase: "transcribing" });
  view.video(null);
  assert.equal(view.neck(), null);
  assert.equal(image.hasAttribute("src"), false);
  view.update({ phase: "ready" });
  view.video(new w.Blob(), 0, [], { ...saved, timeSec: 1.5, firstFret: 3 });
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  assert.equal(view.neck().firstFret, 3);
  assert.equal(forget.hidden, true);
  view.video(null);
  view.update({ phase: "empty" });
  view.video(new w.Blob());
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  assert.equal(view.neck(), null);
  map.click();
  select(".neck-mode", "quick");
  mark(.2, .2);
  mark(.9, .2);
  assert.equal(view.neck().x0, .2);
  view.video(null);
  preview();
  assert.deepEqual(plain(view.neck()), saved);
  assert.equal(root.querySelectorAll(".neck-preview .neck-wire").length, 11);
  assert.equal(forget.hidden, false);
  map.click();
  find(".neck-reset").click();
  mark(.4, .4);
  key("Escape");
  view.video(null);
  preview();
  assert.deepEqual(plain(view.neck()), saved);
  forget.click();
  assert.equal(view.neck(), null);
  assert.equal(map.textContent, "Map neck");
  assert.equal(forget.hidden, true);
  view.video(null);
  preview();
  assert.equal(view.neck(), null);
});

test("A saved map can be realigned by dragging or keyboard without re-marking all corners", t => {
  const { w, view, map, mark, apply, target, key } = setup(t);
  map.click();
  mark(.1, .3);
  mark(.1, .7);
  mark(.8, .4);
  mark(.8, .6);
  apply.click();
  const original = plain(view.neck());
  map.click();
  function drag(x, y, dx, dy) {
    const pointer = (type, x, y) => target.dispatchEvent(new w.MouseEvent(type,
      { clientX: 110 + x * 450, clientY: 20 + y * 800, detail: 1 }));
    pointer("pointerdown", x, y);
    pointer("pointermove", x + dx, y + dy);
    pointer("pointerup", x + dx, y + dy);
    pointer("click", x + dx, y + dy);
    assert.equal(target.getAttribute("aria-pressed"), "true");
  }
  drag(.5, .5, .1, .1);
  drag(.2, .4, .05, 0);
  drag(.25, .4, 0, .5); // Crossing the string order is rejected.
  key("ArrowDown", true);
  assert.deepEqual(plain(view.neck()), original);
  apply.click();
  const { points } = view.neck();
  assert.equal(points[0].x, .25);
  assert.equal(points[0].y, .45);
  assert.equal(points[1].x, .2);
  assert.equal(points[2].x, .9);
  assert.equal(points[2].y, .55);
});

test("Quick maps return on camera reopen and are invalidated by crop or tracking changes", t => {
  const { w, view, find, map, mark, select } = setup(t);
  const image = find("img");
  let width = 450;
  Object.defineProperties(image, { naturalWidth: { get: () => width }, naturalHeight: { value: 800 } });
  function preview() {
    view.video(null);
    const armed = view.preview("AAAA");
    image.dispatchEvent(new w.Event("load"));
    return armed;
  }
  function quick() {
    map.click();
    select(".neck-mode", "quick");
    mark(.2, .5);
    mark(.8, .5);
    return plain(view.neck());
  }
  assert.equal(preview(), true);
  const live = quick();
  assert.equal(preview(), false); // Wait for a decoded frame before reusing a map.
  assert.equal(view.preview("BBBB"), true);
  assert.deepEqual(plain(view.neck()), live);
  assert.equal(find(".neck-preview line").getAttribute("x1"), "20%");
  width = 960;
  preview();
  assert.equal(view.neck(), null);
  quick();
  view.tracking(false);
  view.tracking(true);
  preview();
  assert.equal(view.neck(), null);
});

const detected = () => ({
  points: [{ x: .1, y: .3 }, { x: .1, y: .7 }, { x: .9, y: .4 }, { x: .9, y: .6 }],
  firstFret: 5, lastFret: 9, wires: [0, .3, .55, .8, 1], timeSec: 1.25
});

function pointerDrag(w, target, x, y, dx, dy) {
  const rect = target.getBoundingClientRect();
  for (const type of ["pointerdown", "pointermove", "pointerup", "click"]) {
    const moving = type !== "pointerdown";
    target.dispatchEvent(new w.MouseEvent(type, {
      clientX: rect.left + (x + (moving ? dx : 0)) * rect.width,
      clientY: rect.top + (y + (moving ? dy : 0)) * rect.height, detail: 1
    }));
  }
}

test("Zoom follows the selected wire and keeps a fixed, normalized crop while dragging", t => {
  const { w, view, find, map, apply, target, select, key } = setup(t, detected());
  const zoom = find(".neck-zoom"), frame = find(".perf-frame");
  const crop = () => frame.style.cssText;
  map.click();
  zoom.click();
  assert.equal(w.document.activeElement, target);
  assert.equal(zoom.getAttribute("aria-pressed"), "true");
  assert.equal(parseFloat(frame.style.getPropertyValue("--neck-center-x")), -50);
  const full = crop();
  select(".neck-adjust", 1);
  const detail = crop();
  assert.notEqual(detail, full);
  target.getBoundingClientRect = () => ({ left: -420, top: -700, width: 900, height: 1600 });
  pointerDrag(w, target, .5, .5, 0, 0); // Comparing with the original keeps the selected wire.
  assert.equal(target.getAttribute("aria-pressed"), "false");
  target.click();
  assert.equal(find(".neck-adjust").value, "1");
  const x = u => .1 + .8 * (2 * u / (1 + u));
  pointerDrag(w, target, x(.3), .5, x(.32) - x(.3), 0);
  assert.equal(crop(), detail);
  assert.deepEqual(plain(view.neck().wires), detected().wires);
  key("ArrowRight");
  key("z");
  assert.equal(zoom.getAttribute("aria-pressed"), "false");
  apply.click();
  assert.ok(Math.abs(view.neck().wires[1] - .321) < .002);
  assert.deepEqual(plain(view.neck().points), detected().points);
});

test("Zoom precision is temporary and does not consume undo or escape", t => {
  const { view, find, map, apply, select, key } = setup(t, detected());
  const zoom = find(".neck-zoom");
  const saved = plain(view.neck());
  map.click();
  select(".neck-adjust", 2);
  key("z");
  key("ArrowLeft");
  key("Escape");
  assert.deepEqual(plain(view.neck()), saved);
  assert.equal(zoom.getAttribute("aria-pressed"), "false");
  map.click();
  select(".neck-adjust", 2);
  key("z");
  key("ArrowLeft");
  apply.click();
  assert.equal(view.neck().wires[2], .549);
  assert.equal(zoom.getAttribute("aria-pressed"), "false");
  map.click();
  zoom.click();
  key("Backspace");
  assert.equal(zoom.hidden, true);
  assert.equal(find(".perf-screen").classList.contains("is-zoomed"), false);
  key("Escape");
  assert.equal(view.neck().wires[2], .549);
});

test("Auto detection runs only during import review and exposes an editable estimated range", async t => {
  const { w, view, movie, step, find, map, apply, select } = setup(t);
  const answer = detected();
  let calls = 0;
  w.ChoralimDetectNeck = async (source, options) => {
    ++calls;
    assert.equal(source, movie);
    assert.equal(options.current, false);
    return answer;
  };
  view.video(new w.Blob(), 0, [], null, true);
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  assert.match(step(), /Finding/);
  await view.detecting();
  assert.equal(movie.currentTime, 1.25);
  assert.match(step(), /Estimated frets 5–9/);
  assert.equal(find(".neck-preview").hasAttribute("hidden"), false);
  assert.equal(view.neck().x0 < 0, true);
  answer.wires[1] = .1;
  assert.equal(view.neck().wires[1], .3);
  map.click();
  select(".perf-origin", 7);
  assert.equal(find(".neck-end").value, "11");
  assert.equal(find(".neck-options").hidden, false);
  apply.click();
  assert.equal(view.neck().firstFret, 7);
  assert.equal(view.neck().lastFret, 11);
  assert.equal(view.neck().wires[1], .3);
  assert.equal(step(), "");
  assert.equal(find(".neck-detect").hidden, true);
  find(".neck-forget").click();
  assert.equal(view.neck(), null);
  view.video(new w.Blob(), 0, [], detected(), true);
  view.video(new w.Blob(), 0, []);
  assert.equal(calls, 1);
  assert.equal(view.detecting(), null);
});

test("Stale detections cannot replace a new source or a manual edit", async t => {
  const { w, view, movie, map, mark, apply, find } = setup(t);
  let resolve, signal;
  w.ChoralimDetectNeck = (_, options) => new Promise(done => { resolve = done; signal = options.signal; });
  const review = () => {
    view.video(new w.Blob(), 0, [], null, true);
    movie.dispatchEvent(new w.Event("loadedmetadata"));
    return view.detecting();
  };
  const first = review();
  view.video(null);
  assert.ok(signal.aborted);
  resolve(detected());
  await first;
  assert.equal(view.neck(), null);
  const second = review();
  map.click();
  assert.ok(signal.aborted);
  mark(.1, .1); mark(.1, .2); mark(.7, .1); mark(.7, .2);
  apply.click();
  resolve(detected());
  await second;
  assert.equal(view.neck().firstFret, 0);
  assert.equal(find(".neck-detect").hidden, true);
  const last = review();
  view.update({ phase: "transcribing" });
  resolve(detected());
  await last;
  assert.equal(view.neck(), null);
});

test("Detection keeps a scrubbed frame and manual retry uses just that frame", async t => {
  const { w, view, seek, movie, find, step } = setup(t);
  w.ChoralimDetectNeck = async () => detected();
  view.video(new w.Blob(), 0, [], null, true);
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  seek(4);
  await view.detecting();
  assert.equal(movie.currentTime, 4);
  assert.equal(find(".neck-preview").hasAttribute("hidden"), true);
  assert.equal(view.neck().timeSec, 1.25);
  w.ChoralimDetectNeck = async (_, { current }) => current ? { ...detected(), timeSec: 4 } : null;
  find(".neck-detect").click();
  await view.detecting();
  assert.equal(view.neck().timeSec, 4);
  assert.equal(find(".neck-preview").hasAttribute("hidden"), false);
  w.ChoralimDetectNeck = async () => { throw new Error("unsupported"); };
  find(".neck-detect").click();
  await view.detecting();
  assert.equal(view.neck().timeSec, 4);
  assert.match(step(), /Kept previous/);
  find(".neck-forget").click();
  find(".neck-detect").click();
  await view.detecting();
  assert.equal(view.neck(), null);
  assert.match(step(), /another frame/);
});

test("Moving a wire in perspective resizes only neighboring frets and clamps without crossing", t => {
  const { w, view, map, apply, target, find, select, key } = setup(t, detected());
  map.click();
  const x = u => .1 + .8 * (2 * u / (1 + u));
  pointerDrag(w, target, x(.3), .5, x(.4) - x(.3), 0);
  assert.equal(find(".neck-adjust").value, "1");
  assert.equal(view.neck().wires[1], .3);
  assert.ok(Math.abs(parseFloat(find(".neck-wire").getAttribute("x1")) / 100 - x(.4)) < .003);
  find(".neck-undo").click();
  assert.ok(Math.abs(parseFloat(find(".neck-wire").getAttribute("x1")) / 100 - x(.3)) < 1e-8);
  pointerDrag(w, target, x(.3), .5, .5, 0);
  apply.click();
  assert.ok(view.neck().wires[1] < .55 && view.neck().wires[1] > .54);
  assert.deepEqual(plain(view.neck().wires.slice(2)), [.55, .8, 1]);
  map.click();
  select(".neck-adjust", 3);
  key("ArrowLeft");
  apply.click();
  assert.equal(view.neck().wires[3], .795);
  map.click();
  select(".neck-adjust", "reset");
  apply.click();
  assert.equal(view.neck().wires, undefined);
});

test("Dragging end wires resizes the span while keeping the opposite corners fixed", t => {
  const { w, view, map, apply, target, select, find } = setup(t, detected());
  map.click();
  pointerDrag(w, target, .1, .5, .1, 0);
  pointerDrag(w, target, .9, .5, -.1, 0);
  apply.click();
  assert.deepEqual(plain(view.neck().points.map(p => p.x)), [.2, .2, .8, .8]);
  assert.deepEqual(plain(view.neck().wires), detected().wires);
  map.click();
  select(".neck-end", 10);
  assert.equal(target.querySelectorAll(".neck-wire").length, 4);
  find(".neck-undo").click();
  assert.equal(target.querySelectorAll(".neck-wire").length, 3);
  select(".neck-end", 12);
  apply.click();
  assert.equal(view.neck().lastFret, 12);
  assert.equal(view.neck().wires, undefined);
});

test("Auto camera retries on fresh frames, remembers resized wires, and honors Forget", async t => {
  const { w, view, find, map, apply, select, key } = setup(t);
  let now = 0, calls = 0;
  w.performance.now = () => now;
  const image = find("img");
  Object.defineProperties(image, { naturalWidth: { value: 450 }, naturalHeight: { value: 800 } });
  w.ChoralimDetectNeck = async input => {
    assert.equal(input, image);
    ++calls;
    return calls === 1 ? null : detected();
  };
  async function frame() {
    view.preview("AAAA");
    image.dispatchEvent(new w.Event("load"));
    await view.detecting();
  }
  view.video(null);
  await frame();
  assert.equal(view.neck(), null);
  await frame();
  assert.equal(calls, 1);
  now += 700;
  await frame();
  assert.equal(view.neck().timeSec, 0);
  map.click();
  find(".neck-zoom").click();
  select(".neck-adjust", 1);
  key("ArrowRight", true);
  apply.click();
  assert.equal(find(".perf-screen").classList.contains("is-zoomed"), false);
  view.preview(null);
  now += 700;
  await frame();
  assert.equal(calls, 2);
  assert.equal(view.neck().wires[1], .35);
  find(".neck-forget").click();
  now += 700;
  await frame();
  assert.equal(calls, 2);
  assert.equal(view.neck(), null);
});

test("An in-flight camera crop change discards the old geometry and samples the new frame", async t => {
  const { w, view, find } = setup(t);
  const image = find("img");
  let width = 450;
  Object.defineProperties(image, { naturalWidth: { get: () => width }, naturalHeight: { value: 800 } });
  const jobs = [];
  w.ChoralimDetectNeck = (_, { signal }) => new Promise(resolve => jobs.push({ signal, resolve }));
  view.video(null);
  view.preview("AAAA");
  image.dispatchEvent(new w.Event("load"));
  const old = view.detecting();
  width = 900;
  view.preview("BBBB");
  image.dispatchEvent(new w.Event("load"));
  assert.equal(jobs.length, 2);
  assert.ok(jobs[0].signal.aborted);
  jobs[0].resolve(detected());
  await old;
  assert.equal(view.neck(), null);
  jobs[1].resolve({ ...detected(), firstFret: 6, lastFret: 10 });
  await view.detecting();
  assert.equal(view.neck().firstFret, 6);
});
