// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const source = fs.readFileSync(path.join(__dirname, "../../ui/src/performance.js"), "utf8");
const strings = [64, 59, 55, 50, 45, 40, 33].map((midiNote, i) => ({ stringNumber: i + 1, midiNote }));
const take = {
  phase: "ready", takeId: 1, positionSec: 1, strings: [...strings].reverse(),
  notes: [
    { onsetSec: 1.3, offsetSec: 2, stringNumber: 1, fret: 14, confidence: 0.81 },
    { onsetSec: 1, offsetSec: 1.25, stringNumber: 7, fret: 0, confidence: 0.99 },
    { onsetSec: 1, offsetSec: 1.4, stringNumber: 2, fret: 10, confidence: 0.75, edited: true },
    { onsetSec: 0.7, offsetSec: 1, stringNumber: 4, fret: 2, technique: "x" }
  ]
};

function setup(t, canTrack) {
  const { window: w } = new JSDOM("<div></div>", { runScripts: "outside-only" });
  t.after(() => w.close());
  const root = w.document.querySelector("div");
  const find = selector => root.querySelector(selector);
  let now = 0;
  w.performance.now = () => now;
  const revoked = [];
  let seq = 0;
  w.URL.createObjectURL = () => "blob:movie-" + ++seq;
  w.URL.revokeObjectURL = url => revoked.push(url);
  w.eval(source);
  const view = w.ChoralimPerformance(root, canTrack);
  const movie = find("video");
  let paused = true;
  const events = [];
  Object.defineProperties(movie, {
    paused: { get: () => paused },
    duration: { value: 10 }, videoWidth: { value: 1280 }, videoHeight: { value: 720 }
  });
  movie.play = () => { events.push("play"); paused = false; return Promise.resolve(); };
  movie.pause = () => { events.push("pause"); paused = true; };
  movie.load = () => { events.push("load"); movie.currentTime = 0; };
  const loaded = () => movie.dispatchEvent(new w.Event("loadedmetadata"));
  const target = find(".perf-target");
  target.getBoundingClientRect = () => ({ left: 50, top: 75, width: 400, height: 225 });
  const click = (clientX, clientY) =>
    target.dispatchEvent(new w.MouseEvent("click", { clientX, clientY, detail: 1 }));
  const key = key => target.dispatchEvent(new w.KeyboardEvent("keydown", { key, shiftKey: true, bubbles: true }));
  return { view, w, root, find, movie, events, loaded, revoked, click, key, target,
    map: find(".perf-map"), tick: ms => { now += ms; } };
}

test("Live pitch follows A4, breaks the trace on silence and ages out old samples", t => {
  const { view, find, tick } = setup(t);
  const sample = hz => { tick(50); view.update({ phase: "recording" }, hz, 432); };
  const trace = () => find("path").getAttribute("d");
  sample(432);
  assert.equal(find("strong").textContent, "A4");
  assert.equal(find(".perf-hz").textContent, "432.0 Hz");
  sample(431);
  assert.match(trace(), /L/);
  sample(null);
  assert.equal(find(".perf-plot i").hidden, true);
  sample(216);
  assert.equal(find("strong").textContent, "A3");
  assert.equal(trace().split("M").length, 3);
  tick(3100);
  sample(NaN);
  assert.equal(trace(), "");
  assert.equal(find("strong").textContent, "—");
  assert.ok(find(".perf-tab").hidden);
});

test("Tab lanes use frozen tuning, chord durations, dead notes and edited fret confidence", t => {
  const { view, root, find } = setup(t);
  view.update(take, 600, 432);
  assert.equal(find(".perf-label").textContent, "Tab pitch");
  assert.equal(find(".perf-hz").textContent, "432.0 Hz");
  assert.equal(find(".perf-strings").lastElementChild.textContent, "A1");
  assert.equal(root.querySelectorAll(".current").length, 2);
  assert.equal(find(".past").textContent, "x");
  assert.equal(root.querySelectorAll(".uncertain").length, 1);
  assert.equal(find(".uncertain").textContent, "14");
  assert.match(find(".perf-tab").getAttribute("aria-label"), /String 7, fret 0/);
  const cell = find(".uncertain");
  view.update({ ...take, positionSec: 1.4 });
  assert.equal(find(".current"), cell);
  assert.equal(find("strong").textContent, "F♯5");
  view.update({ ...take, takeId: 2, notes: [] });
  assert.ok(find(".perf-tab").hidden);
  assert.equal(find(".current"), null);
});

test("Muted video follows the source clock, holds at boundaries and defers seeks while hidden", t => {
  const { view, root, movie, w, loaded, events, revoked } = setup(t);
  const file = new w.Blob();
  const play = sourceSec => view.update({ ...take, playing: true, sourceSec });
  view.video(file, 0.4, []);
  play(2);
  loaded();
  assert.ok(movie.muted && movie.playsInline && movie.paused);
  view.layout("split");
  assert.equal(movie.currentTime, 1.6);
  assert.deepEqual(events, ["play"]);
  play(2.02);
  assert.equal(movie.currentTime, 1.6);
  view.layout("overlay");
  assert.deepEqual(events, ["play"]);
  play(7.4);
  assert.equal(movie.currentTime, 7);
  view.update({ ...take, sourceSec: 7.42 });
  assert.equal(movie.currentTime, 7.02);
  assert.ok(movie.paused);
  play(0);
  assert.ok(movie.paused);
  assert.equal(movie.currentTime, 0);
  play(12);
  assert.equal(movie.currentTime, 10);
  assert.ok(movie.paused);
  play(3.4);
  view.layout("hidden");
  assert.ok(root.hidden && movie.paused);
  play(5.4);
  assert.equal(movie.currentTime, 3);
  view.layout("split");
  assert.equal(movie.currentTime, 5);
  assert.equal(movie.paused, false);
  view.layout("pitch");
  assert.ok(movie.paused);
  view.video(file, 0);
  assert.equal(revoked.length, 0);
  view.video(new w.Blob(), 0);
  loaded();
  view.layout("overlay");
  view.update(take);
  assert.equal(movie.currentTime, take.positionSec);
  view.video(null);
  assert.deepEqual(revoked, ["blob:movie-1", "blob:movie-2"]);
  assert.equal(movie.getAttribute("src"), null);
});

test("Camera mapping freezes the frame and normalizes clicks within the displayed image", t => {
  const { view, find, map, target, w, click, key } = setup(t);
  view.layout("split");
  view.preview("AAAA");
  const img = find("img");
  Object.defineProperties(img, { naturalWidth: { value: 400 }, naturalHeight: { value: 225 } });
  img.dispatchEvent(new w.Event("load"));
  map.click();
  view.preview("BBBB");
  assert.equal(img.src, "data:image/jpeg;base64,AAAA");
  assert.equal(w.document.activeElement, target);
  click(25, 75);
  assert.match(target.getAttribute("aria-label"), /nut/);
  click(350, 120);
  click(351, 121);
  assert.equal(view.neck(), null);
  click(150, 210);
  assert.deepEqual({ ...view.neck() }, { x0: 0.75, y0: 0.2, x12: 0.25, y12: 0.6 });
  view.neck().x0 = 0;
  assert.equal(view.neck().x0, 0.75);
  map.click();
  target.click();
  key("Escape");
  assert.equal(view.neck().x0, 0.75);
  assert.equal(w.document.activeElement, map);
  view.preview("CCCC");
  assert.equal(img.src, "data:image/jpeg;base64,CCCC");
  view.video(null);
  assert.equal(view.neck(), null);
  assert.ok(img.hidden && map.hidden);
});

test("Keyboard mapping pauses playback, then shows only nearby hand estimates on the source clock", t => {
  const { view, movie, find, loaded, map, target, key, w } = setup(t);
  view.layout("overlay");
  view.video(new w.Blob(), 0.5, [
    { timeSec: 5, fret: 7, confidence: 0.7 }, { timeSec: 4, fret: 12, confidence: 0.94 }
  ]);
  loaded();
  const play = sourceSec => view.update({ ...take, playing: true, sourceSec });
  play(4);
  map.click();
  assert.ok(movie.paused);
  target.click();
  key("ArrowLeft");
  key("ArrowLeft");
  target.click();
  assert.equal(movie.paused, false);
  assert.equal(find(".perf-marker").style.left, "40%");
  assert.equal(find(".perf-hand").textContent, "Hand ≈ fret 12");
  play(5.1);
  assert.ok(find(".perf-hand").classList.contains("uncertain"));
  play(6);
  assert.ok(find(".perf-marker").hidden && find(".perf-hand").hidden);
  view.video(new w.Blob());
  assert.equal(view.neck(), null);
});

test("Rejected playback can be retried without continuous automatic play calls", async t => {
  const { view, movie, find, loaded, w } = setup(t);
  view.layout("split");
  let attempts = 0;
  movie.play = () => { attempts++; return Promise.reject(new Error("blocked")); };
  const state = { ...take, playing: true };
  view.update(state);
  view.video(new w.Blob());
  loaded();
  await new Promise(resolve => setImmediate(resolve));
  view.update(state);
  assert.equal(attempts, 1);
  const retry = find(".perf-retry");
  assert.equal(retry.hidden, false);
  retry.click();
  assert.equal(attempts, 2);
  view.video(null);
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(retry.hidden, true);
});

test("A visible reference fret recovers a cropped nut using equal-tempered fret spacing", t => {
  const { view, map, find, loaded, click, w } = setup(t);
  const blob = new w.Blob();
  view.layout("split");
  view.video(blob);
  loaded();
  const origin = find("select");
  for (const fret of [5, 7, 9]) {
    map.click();
    assert.equal(origin.hidden, false);
    origin.value = String(fret);
    origin.dispatchEvent(new w.Event("change"));
    // A diagonal neck with the nut cropped to the left of the frame.
    const ratio = 2 * (1 - 2 ** (-fret / 12));
    click(50 + 400 * (-0.25 + ratio), 75 + 225 * (0.2 + ratio * 0.4));
    assert.ok(origin.hidden);
    click(350, 210);
    const neck = view.neck();
    assert.ok(Math.abs(neck.x0 + 0.25) < 1e-12);
    assert.ok(Math.abs(neck.y0 - 0.2) < 1e-12);
    assert.equal(neck.x12, 0.75);
    assert.equal(neck.y12, 0.6);
  }
  view.video(null);
  view.video(blob);
  loaded();
  map.click();
  assert.equal(origin.value, "0");
  origin.value = "11";
  click(50, 75);
  click(450, 300);
  assert.equal(view.neck(), null);
});

test("Tracking capability hides neck controls without disabling video", t => {
  const { view, w, map, target, loaded, movie } = setup(t, false);
  view.layout("split");
  view.video(new w.Blob());
  loaded();
  view.update({ ...take, playing: true });
  assert.ok(map.hidden && target.hidden);
  assert.equal(view.neck(), null);
  assert.equal(movie.paused, false);
});

test("Frequent telemetry keeps a rolling history when updates exceed display rate", t => {
  const { view, tick, find } = setup(t);
  for (let i = 0; i < 100; ++i) {
    tick(5);
    view.update({ phase: "empty" }, 440 + Math.sin(i), 440);
  }
  const path = find("path").getAttribute("d");
  assert.ok(path.split("L").length >= 30);
});

test("Reopening a mapped video restores its hand marker and respects capability changes", t => {
  const { view, w, loaded, find, map } = setup(t);
  view.layout("overlay");
  view.update(take);
  const neck = { x0: -0.5, y0: 0.5, x12: 0.75, y12: 0.25 };
  view.video(new w.Blob(), 0, [{ timeSec: 1, fret: 12, confidence: 0.9 }], neck);
  loaded();
  assert.deepEqual({ ...view.neck() }, neck);
  assert.equal(find(".perf-marker").style.left, "75%");
  map.click();
  view.tracking(false);
  assert.equal(view.neck(), null);
  assert.ok(map.hidden && find(".perf-target").hidden && find(".perf-marker").hidden);
});

test("An import can be mapped on a later frame without changing the playback clock", t => {
  const { view, movie, w, loaded, find, map } = setup(t);
  view.layout("split");
  view.update({ phase: "empty" });
  view.video(new w.Blob());
  loaded();
  const seek = find(".perf-scrub input");
  assert.equal(seek.parentNode.hidden, false);
  seek.value = "6";
  seek.dispatchEvent(new w.Event("input"));
  view.update({ phase: "empty" });
  assert.equal(movie.currentTime, 6);
  map.click();
  assert.equal(seek.parentNode.hidden, true);
  view.update(take);
  assert.equal(movie.currentTime, 1);
  assert.equal(map.hidden, true);
  assert.equal(seek.parentNode.hidden, true);
});
