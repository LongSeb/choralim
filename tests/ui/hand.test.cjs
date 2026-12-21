// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const source = fs.readFileSync(path.join(__dirname, "../../ui/src/hand.js"), "utf8");
const pose = (timeSec, x = 0.2, contacts = []) => ({
  timeSec, confidence: 0.94, fret: 7, contacts,
  points: Array.from({ length: 21 }, (_, i) => [x + i / 200, 0.5 - i / 100]).flat()
});
function setup(t) {
  const { window: w } = new JSDOM(`
    <div class="perf-frame"><video></video><img><button></button><i></i></div>
    <div class="perf-tools"><span></span><button></button></div>`, { runScripts: "outside-only" });
  t.after(() => w.close());
  const find = selector => w.document.querySelector(selector);
  const frame = find(".perf-frame"), tools = find(".perf-tools"), movie = find("video");
  const original = [...frame.children, ...tools.children];
  const copies = [];
  Object.defineProperties(movie, {
    videoWidth: { value: 1280 }, videoHeight: { value: 720 },
    readyState: { value: 2, writable: true }, seeking: { value: false, writable: true }
  });
  w.HTMLCanvasElement.prototype.getContext = () => ({ drawImage: (...args) => copies.push(args) });
  let resize, disconnected = false;
  w.ResizeObserver = class {
    constructor(callback) { resize = (width, height) => callback([{ contentRect: { width, height } }]); }
    observe(target) { assert.equal(target, frame); }
    disconnect() { disconnected = true; }
  };
  w.eval(source);
  const hand = w.ChoralimHand(frame, movie, tools);
  resize(960, 540);
  const mutations = new w.MutationObserver(() => {});
  mutations.observe(w.document.body, { attributes: true, childList: true, subtree: true });
  return { w, hand, movie, find, frame, tools, original, copies, resize,
    disconnected: () => disconnected, mutations: () => mutations.takeRecords(),
    d: name => find(".hand-" + name).getAttribute("d") };
}

test("all 21 joints and palm links interpolate on the source clock, including backwards seeks", t => {
  const { hand, d, find, copies, mutations } = setup(t);
  const hints = [pose(35.16, 0.6), pose(35)];
  hand.set(hints);
  assert.equal(hints[0].timeSec, 35.16);
  assert.equal(hand.draw(35.08, true), true);
  assert.equal(d("joints").match(/M/g).length, 21);
  assert.equal(d("bones").match(/L/g).length, 21);
  assert.match(d("bones"), /^M4000 5000L4050 4900L4250 4500/);
  assert.match(d("joints"), /M5000 3000h/);
  assert.equal(find(".hand-lens use").getAttribute("href"), "#" + find(".hand-pose g").id);
  mutations();
  assert.ok(hand.draw(35.08, true));
  assert.equal(mutations().length, 0);
  assert.equal(copies.length, 1);
  assert.ok(hand.draw(35.16, true));
  assert.match(d("joints"), /^M6000 /);
  assert.ok(hand.draw(35, true));
  assert.match(d("joints"), /^M2000 /);
});

test("lost tracking, invalid samples, calibration and replacements never leave stale artwork", t => {
  const { hand, find, mutations, copies, d } = setup(t);
  const bad = pose(2.1);
  bad.points[28] = NaN;
  hand.set([pose(2), bad, pose(2.3, 0.7)]);
  assert.ok(hand.draw(2.04, true));
  assert.match(d("bones"), /^M2000 /);
  assert.equal(hand.draw(2.1, true), false);
  assert.ok(find(".hand-layer").hidden && find(".hand-lens").hidden);
  mutations();
  for (let i = 0; i < 100; i++) assert.equal(hand.draw(5 + i, true), false);
  assert.equal(mutations().length, 0);
  assert.equal(copies.length, 1);
  assert.ok(hand.draw(2.3, true));
  assert.equal(hand.draw(2.3, false), false);
  assert.ok(find(".hand-layer").hidden && find(".hand-controls").hidden);
  assert.ok(hand.draw(2.3, true));
  hand.set([null, bad, { ...pose(2), points: [0, 0] }, pose(2, 1), { ...pose(2), confidence: 0 },
    { timeSec: 2, confidence: 0.9, fret: 4 }, pose(-1)]);
  assert.ok(find(".hand-layer").hidden && find(".hand-controls").hidden);
  mutations();
  assert.equal(hand.draw(2, true), false);
  assert.equal(mutations().length, 0);
});

test("only measured fingers are marked, with discrete fret and optional string estimates", t => {
  const { hand, find, d } = setup(t);
  const index = { finger: 1, fret: 5.8, confidence: 0.96, stringNumber: 6.8, stringConfidence: 0.7 };
  const little = { finger: 4, fret: 9, confidence: 0.72, stringNumber: 0, stringConfidence: 0 };
  hand.set([pose(0, 0.2, [little, index, { ...index, confidence: 0.1, fret: 3 },
    { ...index, finger: 2, confidence: 0 }, { ...index, finger: 5 }]), pose(0.1, 0.2, [little]), pose(0.2)]);
  hand.draw(0.02, true);
  const grid = find(".hand-contacts");
  assert.equal(grid.getAttribute("aria-label"), "Index fret 6, string 7. Little fret 9");
  assert.deepEqual(d("tips").match(/M\d+ \d+/g), ["M2400 4200", "M3000 3000"]);
  assert.equal(grid.querySelectorAll(".uncertain").length, 2);
  assert.ok(grid.classList.contains("has-strings"));
  hand.draw(0.08, true);
  assert.equal(grid.getAttribute("aria-label"), "Little fret 9");
  assert.equal(grid.classList.contains("has-strings"), false);
  assert.equal(d("tips").match(/M/g).length, 1);
  hand.draw(0.2, true);
  assert.ok(grid.hidden);
  assert.equal(d("tips"), "");
});

test("lens and vector crop stay registered at video edges, and resize or seek while paused", t => {
  const { w, hand, movie, find, copies, resize } = setup(t);
  const corner = pose(0);
  corner.points.fill(0.985);
  hand.set([corner]);
  hand.draw(0, true);
  const [input, x, y, sw, sh] = copies[0];
  assert.equal(input, movie);
  assert.equal(sw, sh);
  assert.equal(x + sw, 1280);
  assert.equal(y + sh, 720);
  const view = find(".hand-lens svg").getAttribute("viewBox").split(" ").map(Number);
  assert.deepEqual(view, [x / 1280, y / 720, sw / 1280, sh / 720].map(v => v * 10000));
  assert.ok(find(".hand-detail").classList.contains("on-left"));
  const lens = find(".hand-lens");
  resize(220, 110);
  assert.ok(lens.hidden);
  assert.equal(copies.length, 1);
  resize(640, 360);
  assert.ok(!lens.hidden);
  movie.seeking = true;
  movie.dispatchEvent(new w.Event("seeking"));
  assert.ok(lens.hidden);
  movie.seeking = false;
  movie.dispatchEvent(new w.Event("seeked"));
  assert.ok(!lens.hidden);
  assert.equal(copies.length, 3);
});

test("while playing, only a presented frame triggers a canvas read", t => {
  const { w, hand, movie, find, copies, resize } = setup(t);
  Object.defineProperty(movie, "paused", { value: false });
  movie.readyState = 1;
  hand.set([pose(0), pose(0.1)]);
  hand.draw(0, true);
  movie.readyState = 4;
  movie.dispatchEvent(new w.Event("loadeddata"));
  resize(840, 480);
  assert.equal(copies.length, 0);
  hand.draw(0.03, true);
  assert.equal(copies.length, 1);
  movie.seeking = true;
  movie.dispatchEvent(new w.Event("seeking"));
  movie.seeking = false;
  movie.dispatchEvent(new w.Event("seeked"));
  assert.ok(find(".hand-lens").hidden);
  assert.equal(copies.length, 1);
  hand.draw(0.07, true);
  assert.equal(copies.length, 2);
  assert.equal(find(".hand-lens").hidden, false);
});

test("hand and zoom toggles work while paused, with independent cleanup and no reordered controls", t => {
  const { w, hand, find, movie, frame, tools, original, copies, disconnected } = setup(t);
  assert.deepEqual([...frame.children].slice(0, 4).concat([...tools.children].slice(0, 2)), original);
  hand.set([pose(1)]);
  hand.draw(1, true);
  const [toggle, zoom] = find(".hand-controls").children;
  zoom.click();
  assert.ok(find(".hand-lens").hidden);
  assert.equal(zoom.getAttribute("aria-pressed"), "false");
  toggle.click();
  assert.ok(find(".hand-layer").hidden && zoom.disabled);
  assert.equal(hand.draw(1, true), false);
  toggle.click();
  assert.ok(!find(".hand-layer").hidden && !zoom.disabled);
  assert.equal(copies.length, 1);
  zoom.click();
  assert.equal(copies.length, 2);
  hand.dispose();
  assert.ok(disconnected());
  assert.deepEqual([...frame.children, ...tools.children], original);
  movie.dispatchEvent(new w.Event("seeked"));
  assert.equal(copies.length, 2);
  assert.equal(hand.draw(1, true), false);
});

test("performance uses presented video time plus source offset and hides the overlay during mapping", t => {
  const { window: w } = new JSDOM("<main></main>", { runScripts: "outside-only" });
  t.after(() => w.close());
  w.URL.createObjectURL = () => "blob:hand";
  w.eval(source);
  w.eval(fs.readFileSync(path.join(__dirname, "../../ui/src/performance.js"), "utf8"));
  const find = selector => w.document.querySelector(selector);
  const view = w.ChoralimPerformance(find("main"));
  const movie = find("video");
  let present, paused = true;
  Object.defineProperties(movie, {
    videoWidth: { value: 1280 }, videoHeight: { value: 720 },
    duration: { value: 40 }, paused: { get: () => paused }
  });
  movie.play = () => { paused = false; return Promise.resolve(); };
  movie.pause = () => { paused = true; };
  movie.requestVideoFrameCallback = callback => { present = callback; return 1; };
  view.layout("split");
  view.update({ phase: "empty" });
  view.video(new w.Blob(), 0.5, [pose(0), pose(35)]);
  movie.dispatchEvent(new w.Event("loadedmetadata"));
  const map = find(".perf-map"), controls = find(".hand-controls");
  assert.ok(!controls.hidden && !map.hidden);
  map.click();
  assert.ok(controls.hidden && find(".hand-layer").hidden);
  assert.ok(!find(".perf-target").hidden);
  map.click();
  view.update({ phase: "ready", sourceSec: 35.25, positionSec: 35.25, playing: true });
  present(0, { mediaTime: 34.5 });
  assert.ok(!find(".hand-layer").hidden);
  assert.ok(find(".perf-marker").hidden && find(".perf-hand").hidden);
  present(0, { mediaTime: 34.7 });
  assert.ok(find(".hand-layer").hidden && find(".perf-marker").hidden);
});
