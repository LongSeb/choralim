// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM, VirtualConsole } = require("jsdom");

const read = file => fs.readFileSync(path.join(__dirname, "../../ui", file), "utf8");
const settle = () => new Promise(resolve => setImmediate(resolve));
const defaults = { mode: "original", originalGain: 1, synthGain: 0.7, speed: 1, loopStart: 0, loopEnd: 0 };
const playback = { ...defaults, instrument: "", effect: "", rendering: false };

async function studio(t, overrides = {}) {
  const errors = [];
  const virtualConsole = new VirtualConsole().on("jsdomError", err => errors.push(err.message));
  const { window } = new JSDOM(read("index.html"), {
    url: "https://juce.backend/", runScripts: "outside-only", pretendToBeVisual: true, virtualConsole
  });
  t.after(() => {
    window.close();
    assert.deepEqual(errors, []);
  });
  const doc = window.document;
  const id = key => doc.getElementById(key);
  const calls = [];
  const replies = [];
  const events = new Map();
  const take = {
    takeId: 7, phase: "ready", revision: 1, durationSec: 10, positionSec: 2, playing: false, playback,
    strings: [64, 59, 55, 50, 45, 40].map((midiNote, i) => ({ midiNote, stringNumber: i + 1 })),
    notes: [{ id: 1, onsetSec: 2, offsetSec: 3, stringNumber: 2, fret: 5, confidence: 0.9, alternatives: [] }],
    waveform: [], error: "", ...overrides
  };
  function update(delta) {
    Object.assign(take, delta);
    events.get("take")({ revision: take.revision, ...delta });
  }
  const timers = new Map();
  const nativeTimeout = window.setTimeout;
  window.setTimeout = (fn, delay, ...args) => {
    if (delay !== 200) return nativeTimeout(fn, delay, ...args);
    const handle = -timers.size - 1;
    timers.set(handle, fn);
    return handle;
  };
  const cancel = window.clearTimeout;
  window.clearTimeout = handle => { if (!timers.delete(handle)) cancel(handle); };
  const poll = async () => {
    assert.equal(timers.size, 1);
    const fn = [...timers.values()][0];
    timers.clear();
    fn();
    await settle();
  };
  window.HTMLCanvasElement.prototype.getContext = () => null;
  window.__JUCE__ = { backend: {
    addEventListener(name, fn) { events.set(name, fn); },
    emitEvent(_, { name, params, resultId }) {
      const complete = result => events.get("__juce__complete")({ promiseId: resultId, result });
      if (name === "takeCommand") {
        const request = { ...params[0] };
        calls.push(request);
        const { action, expectedTakeId, ...fields } = request;
        const next = replies.shift() ?? (action === "playback" ? { playback: { ...take.playback, ...fields } } : {});
        Promise.resolve(next).then(delta => {
          Object.assign(take, { revision: take.revision + 1, error: "" }, delta);
          complete({ ...take });
        });
      } else queueMicrotask(() => complete(name === "getInitialState"
        ? { mode: "standalone", deviceOpen: true, sampleRate: 48000, theme: "royal-purple", take: { ...take } }
        : name === "listCalibrationProfiles" ? [] : null));
    }
  }};
  for (const file of ["fretboard", "tabmap", "playback", "bridge"]) window.eval(read("src/" + file + ".js"));
  await settle();
  id("tab-tablature").click();
  const key = (key, shiftKey = false, target = doc.body) =>
    target.dispatchEvent(new window.KeyboardEvent("keydown", { key, shiftKey, bubbles: true, cancelable: true }));
  const input = (field, value, event = "input") => {
    id(field).value = value;
    id(field).dispatchEvent(new window.Event(event, { bubbles: true }));
  };
  return { window, id, doc, key, input, update, calls, replies, timers, poll };
}

test("only a ready take advertising playback exposes controls and shortcuts", async t => {
  const { id, calls, key, update } = await studio(t, { playback: undefined });
  assert.ok(id("playbackControls").hidden);
  key("l");
  assert.equal(calls.length, 0);
  update({ revision: 2, playback });
  assert.equal(id("playbackControls").hidden, false);
  id("tab-record").click();
  assert.ok(id("workspace-record").contains(id("playbackControls")));
  update({ revision: 3, phase: "empty", durationSec: 0 });
  assert.ok(id("playbackControls").hidden);
});

test("mix gestures coalesce native updates, keep independent levels and preserve keyboard navigation", async t => {
  const { doc, id, calls, key, input, window } = await studio(t);
  const radio = mode => doc.querySelector('[data-mode="' + mode + '"]');
  const note = id("scoreNotes").querySelector("button");
  key("ArrowRight", false, radio("original"));
  await settle();
  assert.equal(calls.at(-1).mode, "synthesized");
  assert.equal(radio("synthesized").tabIndex, 0);
  assert.equal(radio("original").tabIndex, -1);
  radio("both").click();
  id("playbackMix").click();
  input("originalGain", 0.8);
  input("originalGain", 0);
  input("synthGain", 0.65);
  await settle();
  assert.equal(calls.length, 3);
  assert.deepEqual(calls.at(-1), { action: "playback", expectedTakeId: 7, ...defaults,
    mode: "both", originalGain: 0, synthGain: 0.65 });
  assert.equal(id("synthGain").getAttribute("aria-valuetext"), "65%");
  assert.equal(id("originalGainValue").textContent, "0%");
  key("Escape", false, id("originalGain"));
  assert.equal(doc.activeElement, id("playbackMix"));
  assert.ok(id("playbackPanel").hidden);
  input("playbackSpeed", 0.5);
  assert.equal(id("playbackSpeedValue").textContent, "0.50×");
  assert.equal(calls.length, 3);
  input("playbackSpeed", 0.5, "change");
  await settle();
  assert.equal(calls.at(-1).speed, 0.5);
  input("playbackSpeed", 1.5, "change");
  await settle();
  assert.equal(calls.at(-1).speed, 1.5);
  window.ChoralimUI.setTheme("obsidian-amber");
  assert.equal(id("playbackSpeedValue").textContent, "1.50×");
  assert.equal(id("scoreNotes").querySelector("button"), note);
  id("playbackReset").click();
  await settle();
  assert.deepEqual(calls.at(-1), { action: "playback", expectedTakeId: 7, ...defaults });
});

test("A and B use take seconds, L recalls a phrase only in its own take", async t => {
  const { id, calls, key, update } = await studio(t, { playing: true });
  key("A", true);
  await settle();
  assert.equal(calls.at(-1).loopStart, 2);
  assert.equal(calls.at(-1).loopEnd, 10);
  update({ positionSec: 6.25 });
  key("B", true);
  await settle();
  assert.equal(calls.at(-1).loopEnd, 6.25);
  assert.equal(id("playbackRegion").style.left, "20%");
  assert.equal(id("playbackRegion").style.width, "42.5%");
  assert.equal(id("playbackLoop").getAttribute("aria-pressed"), "true");
  key("l");
  await settle();
  assert.equal(calls.at(-1).loopStart, 0);
  assert.equal(calls.at(-1).loopEnd, 0);
  assert.ok(id("playbackRegion").hidden);
  key("l", false, id("takeBpm"));
  assert.equal(calls.length, 3);
  id("playbackLoop").click();
  await settle();
  assert.equal(calls.at(-1).loopStart, 2);
  assert.equal(calls.at(-1).loopEnd, 6.25);
  update({ takeId: 9, playback, positionSec: 0 });
  id("loopEnd").click();
  assert.equal(calls.length, 4);
  key("l");
  await settle();
  assert.deepEqual(calls.at(-1), { action: "playback", expectedTakeId: 9, ...defaults, loopEnd: 10 });
});

test("VST3 slots use only native commands, handle a delayed picker and escape plug-in names", async t => {
  const { id, doc, replies, calls } = await studio(t);
  const button = (slot, op) => doc.querySelector('[data-slot="' + slot + '"] [data-operation="' + op + '"]');
  id("playbackMix").click();
  assert.equal(calls.length, 0);
  let finish;
  replies.push(new Promise(resolve => { finish = resolve; }));
  button("instrument", "choose").click();
  button("instrument", "choose").click();
  assert.equal(calls.length, 1);
  assert.deepEqual(calls[0], { action: "tabPlugin", expectedTakeId: 7, slot: "instrument", operation: "choose" });
  finish({ playback: { ...playback, instrument: "<Bright>" } });
  await settle();
  assert.equal(id("playbackInstrument").textContent, "<Bright>");
  assert.equal(id("playbackInstrument").children.length, 0);
  replies.push({ playback });
  button("instrument", "clear").click();
  await settle();
  assert.equal(calls.at(-1).operation, "clear");
  assert.ok(button("instrument", "clear").disabled);
  replies.push({ error: "No active monitor effect." });
  button("effect", "monitor").click();
  await settle();
  assert.deepEqual(calls.at(-1), { action: "tabPlugin", expectedTakeId: 7, slot: "effect", operation: "monitor" });
  assert.equal(id("takeError").textContent, "No active monitor effect.");
  replies.push({ playback: { ...playback, effect: "Cabinet" } });
  button("effect", "choose").click();
  await settle();
  assert.equal(id("playbackEffect").textContent, "Cabinet");
  assert.equal(calls.at(-1).slot, "effect");
  button("effect", "clear").click();
  await settle();
  assert.equal(calls.at(-1).operation, "clear");
});

test("render polling ends on native playback, an event or a failure, without a second Play", async t => {
  const { id, replies, calls, poll, timers, update } = await studio(t);
  const rendering = { ...playback, mode: "synthesized", rendering: true };
  replies.push({ playback: rendering }, { playback: rendering }, { playback, playing: true });
  id("takePlay").click();
  await settle();
  assert.match(id("takePlayText").textContent, /Rendering/);
  assert.ok(id("takePlay").disabled);
  id("takePlay").click();
  await poll();
  await poll();
  assert.deepEqual(calls.map(c => c.action), ["play", "get", "get"]);
  assert.equal(id("takePlayText").textContent, "Pause");
  assert.equal(timers.size, 0);
  update({ playing: false, playback: rendering });
  assert.equal(timers.size, 1);
  update({ playing: true, playback });
  assert.equal(timers.size, 0);
  update({ playing: false, playback: rendering });
  replies.push({ playback, error: "Render failed." });
  await poll();
  assert.equal(id("takeError").textContent, "Render failed.");
  assert.equal(id("takePlay").disabled, false);
  assert.equal(timers.size, 0);
});

test("muted video changes rate only when needed and seeks to A on a loop wrap", t => {
  const { window } = new JSDOM("<div></div>", { runScripts: "outside-only" });
  t.after(() => window.close());
  window.URL.createObjectURL = () => "blob:take";
  window.eval(read("src/performance.js"));
  const view = window.ChoralimPerformance(window.document.querySelector("div"), false);
  const movie = window.document.querySelector("video");
  let paused = true;
  const rates = [1];
  Object.defineProperties(movie, {
    paused: { get: () => paused }, duration: { value: 12 },
    videoWidth: { value: 640 }, videoHeight: { value: 360 },
    playbackRate: { get: () => rates.at(-1), set: rate => rates.push(rate) }
  });
  movie.play = () => { paused = false; return Promise.resolve(); };
  movie.pause = () => { paused = true; };
  movie.load = () => {};
  view.video(new window.Blob(), 0.25);
  movie.dispatchEvent(new window.Event("loadedmetadata"));
  view.layout("split");
  const play = (positionSec, speed) => view.update({
    takeId: 3, phase: "ready", playing: true, positionSec, strings: [], notes: [],
    playback: { ...playback, speed, loopStart: 2, loopEnd: 8 }
  });
  play(7.9, 0.5);
  assert.ok(movie.muted && !movie.paused);
  play(7.95, 0.5);
  play(2, 0.5);
  assert.equal(movie.currentTime, 1.75);
  play(2.1, 1.5);
  play(2.2, 1);
  assert.deepEqual(rates, [1, 0.5, 1.5, 1]);
});
