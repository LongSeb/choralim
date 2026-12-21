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

function decoder(movie) {
  const writes = [];
  const media = { time: 0, seeking: false, writes };
  Object.defineProperties(movie, {
    readyState: { value: 4 },
    seeking: { get: () => media.seeking },
    currentTime: { get: () => media.time, set(value) { writes.push(value); media.time = value; } }
  });
  return media;
}

test("Delayed startup, duplicate telemetry and clock jitter do not repeatedly seek or restart video", async t => {
  const { view, movie, loaded, events, w, tick } = setup(t);
  const media = decoder(movie);
  const audioTracks = [{ enabled: true }, { enabled: false }];
  Object.defineProperty(movie, "audioTracks", { value: audioTracks });
  const play = movie.play;
  let release;
  movie.play = () => { play(); return new Promise(resolve => { release = resolve; }); };
  view.layout("split");
  view.video(new w.Blob());
  const stamp = (time, sourceSec = time) =>
    view.update({ ...take, positionSec: time, sourceSec, playing: true });
  stamp(1);
  loaded();
  movie.dispatchEvent(new w.Event("loadeddata"));
  assert.ok(movie.muted && audioTracks.every(track => !track.enabled));
  for (let i = 1; i <= 30; ++i) {
    tick(34);
    stamp(1 + 0.034 * i);
  }
  assert.deepEqual(media.writes, [1]);
  release();
  await new Promise(resolve => setImmediate(resolve));
  // A sustained 300 ms decoder delay can be corrected once it stabilizes.
  for (let i = 1; i <= 10; ++i) {
    tick(34);
    const time = 2.02 + 0.034 * i;
    media.time = time - 0.3;
    stamp(time);
  }
  assert.equal(media.writes.length, 2);
  assert.ok(media.writes[1] > 2.2 && media.writes[1] < 2.4);
  for (let i = 1; i <= 120; ++i) {
    tick(34);
    const time = 2.36 + 0.034 * i;
    media.time = time + 0.04 * Math.sin(i);
    if (i % 20 < 16) stamp(time);
    else stamp(2.36 + 0.034 * (i - i % 20 + 15));
  }
  assert.equal(media.writes.length, 2);
  assert.deepEqual(events, ["play"]);
  tick(34);
  stamp(6.474, 6.6); // short splice, even though the timeline is continuous
  assert.deepEqual(media.writes.slice(2), [6.6]);
});

test("A video ending before the last audio block stays on the final frame", async t => {
  const { view, movie, loaded, events, w, tick } = setup(t);
  view.layout("split");
  view.video(new w.Blob());
  const play = positionSec => view.update({ ...take, playing: true, positionSec });
  play(9.92);
  loaded();
  await new Promise(resolve => setImmediate(resolve));
  movie.currentTime = 10;
  Object.defineProperty(movie, "ended", { get: () => movie.currentTime === 10 });
  movie.pause();
  tick(34);
  play(9.954);
  assert.deepEqual(events, ["play", "pause"]);
  play(0);
  assert.deepEqual(events, ["play", "pause", "play"]);
});

test("Slow decoder coalesces scrubs, ignores parked snapshots and cancels stale seeks when hidden", t => {
  const { view, movie, loaded, w } = setup(t);
  const media = decoder(movie);
  const scrub = sourceSec => view.update({ ...take, sourceSec });
  const seeked = () => { media.seeking = false; movie.dispatchEvent(new w.Event("seeked")); };
  view.layout("overlay");
  view.video(new w.Blob());
  scrub(2);
  loaded();
  media.seeking = true;
  for (const time of [6, 4, 3, 7]) scrub(time);
  assert.deepEqual(media.writes, [2]);
  seeked();
  media.time = 6.98; // keyframe rounding
  scrub(7);
  assert.deepEqual(media.writes, [2, 7]);
  media.seeking = true;
  scrub(1);
  view.layout("hidden");
  seeked();
  assert.deepEqual(media.writes, [2, 7]);
  view.layout("overlay");
  assert.deepEqual(media.writes, [2, 7, 1]);
});

test("The hand overlay follows a single video frame callback chain and stops on pause", t => {
  const { view, movie, loaded, w, find } = setup(t);
  let serial = 0;
  const callbacks = new Map();
  movie.requestVideoFrameCallback = fn => { callbacks.set(++serial, fn); return serial; };
  movie.cancelVideoFrameCallback = id => callbacks.delete(id);
  view.layout("overlay");
  view.video(new w.Blob(), 0.5, [{ timeSec: 2, fret: 8, confidence: 0.95 }]);
  loaded();
  const state = { ...take, playing: true, sourceSec: 2 };
  view.update(state);
  view.update(state);
  assert.deepEqual([...callbacks.keys()], [1]);
  const fn = callbacks.get(1);
  callbacks.delete(1);
  view.update({ ...state, sourceSec: 2.45, positionSec: 1.45 });
  fn(33, { mediaTime: 1.51 });
  assert.equal(find(".perf-hand").textContent, "Hand ≈ fret 8");
  assert.equal(find(".perf-hand").hidden, false);
  assert.deepEqual([...callbacks.keys()], [2]);
  view.update({ ...state, playing: false });
  assert.equal(callbacks.size, 0);
});

test("Camera mapping freezes the frame and normalizes clicks within the displayed image", t => {
  const { view, find, map, target, w, click, key } = setup(t);
  view.layout("split");
  view.preview("AAAA");
  const img = find("img");
  Object.defineProperties(img, { naturalWidth: { value: 400 }, naturalHeight: { value: 225 } });
  img.dispatchEvent(new w.Event("load"));
  map.click();
  find(".neck-mode").value = "quick";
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
  find(".neck-mode").value = "quick";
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
  const origin = find(".perf-origin");
  for (const fret of [5, 7, 9]) {
    map.click();
    find(".neck-mode").value = "quick";
    assert.equal(origin.parentElement.hidden, false);
    origin.value = String(fret);
    origin.dispatchEvent(new w.Event("change"));
    // A diagonal neck with the nut cropped to the left of the frame.
    const ratio = 2 * (1 - 2 ** (-fret / 12));
    click(50 + 400 * (-0.25 + ratio), 75 + 225 * (0.2 + ratio * 0.4));
    assert.ok(origin.parentElement.hidden);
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
  find(".neck-mode").value = "quick";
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

test("a bend retains its base note and reports the measured rise until release", t => {
  const { view, find } = setup(t);
  const note = { onsetSec: 1, offsetSec: 2, stringNumber: 1, fret: 15, technique: "b" };
  const play = (bendSemitones, positionSec = 1) =>
    view.update({ ...take, positionSec, notes: [{ ...note, bendSemitones }] });
  play(2);
  assert.equal(find(".current").textContent, "15b");
  assert.equal(find(".perf-meter strong").textContent, "G5");
  assert.equal(find(".perf-hz").textContent, "Bend +2 st");
  assert.match(find(".perf-tab").getAttribute("aria-label"), /String 1, fret 15, Bend \+2 st/);
  play(1.5);
  assert.equal(find(".perf-hz").textContent, "Bend +1.5 st");
  play(undefined);
  assert.equal(find(".perf-hz").textContent, "Bend");
  play(2, 2);
  assert.equal(find(".perf-hz").textContent, "Rest");
  assert.equal(find(".current"), null);
});

test("the pitch meter follows measured bends, leaves gaps and keeps the fretted tab", t => {
  const { view, find } = setup(t);
  const note = { onsetSec: 1, offsetSec: 2, stringNumber: 1, fret: 15, technique: "b",
    bendSemitones: 2, bendStepSec: .125, bendCents: [0, 100, 200, 200, null, 100, 0, 0] };
  const play = positionSec => view.update({ ...take, positionSec, notes: [note] });
  play(1.25);
  assert.equal(find(".current").textContent, "15b");
  assert.equal(find(".perf-meter strong").textContent, "A5");
  assert.equal(find(".perf-label").textContent, "Bend pitch");
  assert.match(find(".perf-plot path").getAttribute("d"), /^M.*L.*M.*L/);
  play(1.5);
  assert.equal(find(".perf-plot i").hidden, true);
  assert.equal(find(".perf-hz").textContent, "Bend +2 st");
  play(1.75);
  assert.equal(find(".perf-meter strong").textContent, "G5");
  play(1.125);
  assert.equal(find(".perf-meter strong").textContent, "A♭5");
});
