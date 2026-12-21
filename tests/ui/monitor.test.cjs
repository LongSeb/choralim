// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const readUI = file => fs.readFileSync(path.join(__dirname, "../../ui", file), "utf8");
const settle = () => new Promise(resolve => setImmediate(resolve));
const empty = { status: "empty" };
const active = { status: "active", name: "Amp", path: "/Effects/Amp.vst3", bypassed: false, latencySamples: 128 };

async function studio(t, initial = empty) {
  const { window } = new JSDOM(readUI("index.html"), { runScripts: "outside-only", pretendToBeVisual: true });
  t.after(() => window.close());
  const doc = window.document;
  const id = key => doc.getElementById(key);
  const action = (key, index) => {
    const parent = index === undefined ? "#monitorInsert" : `#monitorInsert [data-index="${index}"]`;
    return doc.querySelector(`${parent} [data-action="${key}"]:not([hidden])`);
  };
  const workspace = id("workspace-signal");
  const calls = [];
  const timers = new Set();
  window.setInterval = callback => { timers.add(callback); return callback; };
  window.clearInterval = callback => timers.delete(callback);
  let result = initial;
  if (initial) window.choralimMonitorCommand = async request => {
    calls.push({ ...request });
    if (result instanceof Error) throw result;
    return result;
  };
  window.eval(readUI("src/monitor.js"));
  await settle();
  assert.deepEqual(calls, []);
  workspace.hidden = false;
  await settle();
  return {
    window, doc, id, action, workspace, calls, timers,
    respond(value) { result = value; },
    async poll(value) {
      result = value;
      for (const tick of timers) tick();
      await settle();
    },
    async click(key, value, index) {
      result = value;
      action(key, index).click();
      await settle();
    }
  };
}

test("preview and DAW hosts keep their existing Tap B routing", async t => {
  const { id, doc, timers } = await studio(t, null);
  assert.equal(id("monitorInsert"), null);
  assert.equal(doc.querySelector(".monitor-bus-diagram").hidden, false);
  assert.equal(id("tapBIsolationNote").hidden, false);
  assert.equal(timers.size, 0);
});

test("chooser cancellation, scan, load, editor and removal preserve dry recording and output state", async t => {
  const { id, doc, action, click, poll, calls } = await studio(t);
  assert.equal(doc.querySelector(".monitor-bus-diagram").hidden, true);
  const monitor = id("tapBMonitorBtn");
  monitor.addEventListener("click", () => assert.fail("insert must never toggle monitoring"));
  assert.match(id("tapBLane").textContent, /transcription uses dry DI/i);
  action("choose").focus();
  await click("choose", empty);
  assert.equal(doc.activeElement, action("choose"));
  await click("choose", { status: "scanning", path: "C:\\Effects\\Amp.vst3" });
  assert.match(id("monitorInsertState").textContent, /Scanning/);
  assert.equal(id("monitorInsertName").textContent, "Amp");
  await click("choose", empty);
  await poll({ status: "loading", name: "Amp" });
  assert.match(id("monitorInsertState").textContent, /Loading/);
  assert.equal(action("choose").getAttribute("aria-disabled"), "true");
  await poll(active);
  assert.equal(doc.activeElement, action("editor"));
  assert.equal(id("monitorInsertLatency").textContent, "Plug-in latency · 128 samples");
  assert.equal(monitor.getAttribute("aria-pressed"), "false");
  monitor.setAttribute("aria-pressed", "true");
  await click("editor", active);
  action("unload").focus();
  await click("unload", empty);
  assert.equal(doc.activeElement, action("choose"));
  assert.equal(id("monitorInsertLatency").textContent, "");
  assert.equal(monitor.getAttribute("aria-pressed"), "true");
  assert.deepEqual(calls.map(x => x.action), ["state", "choose", "choose", "state", "state", "editor", "unload"]);
});

test("a late read cannot undo bypass and the keyboard shortcut restores the insert", async t => {
  const { window, id, action, calls, respond, poll, click } = await studio(t, active);
  let resolveRead;
  await poll(new Promise(resolve => { resolveRead = resolve; }));
  await click("bypass", { ...active, bypassed: true });
  resolveRead(active);
  await settle();
  assert.deepEqual(calls.at(-1), { action: "bypass", bypassed: true });
  assert.equal(action("bypass").getAttribute("aria-pressed"), "true");
  assert.equal(id("monitorInsertLatency").textContent, "");
  assert.match(id("monitorInsertState").textContent, /Bypassed/);
  respond(active);
  window.dispatchEvent(new window.KeyboardEvent("keydown", { ctrlKey: true, shiftKey: true, key: "B" }));
  await settle();
  assert.deepEqual(calls.at(-1), { action: "bypass", bypassed: false });
  assert.equal(action("bypass").getAttribute("aria-pressed"), "false");
});

test("a scan can be cancelled without waiting for the worker to time out", async t => {
  const { action, doc, calls, click } = await studio(t, { status: "scanning" });
  assert.equal(action("unload").hidden, false);
  assert.equal(action("unload").textContent, "Cancel");
  action("unload").focus();
  await click("unload", empty);
  assert.deepEqual(calls.at(-1), { action: "unload" });
  assert.equal(doc.activeElement, action("choose"));
  assert.equal(action("choose").getAttribute("aria-disabled"), "false");
});

test("suspend polling while hidden or choosing, and resume with a fresh snapshot", async t => {
  const { window, doc, calls, workspace, action, timers, respond, poll, id } = await studio(t);
  let finish;
  respond(new Promise(resolve => { finish = resolve; }));
  action("choose").click();
  action("choose").click();
  await poll(empty);
  assert.deepEqual(calls, [{ action: "state" }, { action: "choose" }]);
  workspace.hidden = true;
  finish(empty);
  await settle();
  assert.equal(timers.size, 0);
  respond(active);
  workspace.hidden = false;
  await settle();
  assert.equal(timers.size, 1);
  assert.equal(id("monitorInsertName").textContent, "Amp");
  Object.defineProperty(doc, "hidden", { value: true });
  doc.dispatchEvent(new window.Event("visibilitychange"));
  assert.equal(timers.size, 0);
});

test("host errors and metadata stay literal, with retry and accurate latency units", async t => {
  const { id, doc, calls, click, poll } = await studio(t, new Error("Host disconnected"));
  const error = doc.querySelector(".insert-error");
  assert.equal(error.textContent, "Host disconnected");
  await click("choose", { status: "error", error: "<b>Scan failed</b>" });
  assert.deepEqual(calls.at(-1), { action: "state" });
  assert.equal(error.textContent, "<b>Scan failed</b>");
  assert.equal(error.childElementCount, 0);
  await click("choose", { ...active, name: "<i>Amp</i>", latencySamples: 0 });
  assert.deepEqual(calls.at(-1), { action: "choose" });
  assert.equal(error.hidden, true);
  assert.equal(id("monitorInsertName").textContent, "<i>Amp</i>");
  assert.match(id("monitorInsertLatency").textContent, /0 samples$/);
  await poll({ ...active, latencySamples: 1 });
  assert.match(id("monitorInsertLatency").textContent, /1 sample$/);
  await poll({ ...active, latencySamples: -1 });
  assert.equal(id("monitorInsertLatency").textContent, "");
  await poll({ ...active, pipelineSamples: 64 });
  assert.equal(id("monitorInsertLatency").textContent, "Insert delay · 192 samples");
});

const makeChain = (...slots) => ({
  status: slots.length ? "active" : "empty",
  slots, maxSlots: 6, pipelineSamples: 64, bypassed: false,
  latencySamples: slots.reduce((sum, fx) => sum + (fx.bypassed ? 0 : fx.latencySamples), 0)
});
const amp = { name: "Amp", latencySamples: 128, bypassed: false };
const echo = { name: "Delay", latencySamples: 12, bypassed: false };

test("each rack row follows signal order and puts removal last in the tab sequence", async t => {
  const { doc } = await studio(t, makeChain(amp, echo));
  const rows = [...doc.querySelectorAll(".rack-chain > li")];
  assert.deepEqual(rows.map(row => row.querySelector(".slot-open bdi").textContent), ["Amp", "Delay"]);
  for (const row of rows)
    assert.deepEqual([...row.querySelectorAll("button")].map(button => button.dataset.action),
      ["bypass", "editor", "earlier", "later", "unload"]);
});
const room = { name: "Room", latencySamples: 0, bypassed: false };

test("Signal uses the host round trip once and separates the FX share", async t => {
  const { window, id, poll } = await studio(t, makeChain(amp));
  const delay = id("monitorInsertLatency");
  window.choralimMonitorLevels(0, 0, 48000, 12.25);
  assert.equal(delay.textContent, "Est. round trip 12.3 ms · FX 4.00 ms");
  assert.match(delay.title, /64 samples.*128 samples/);
  await poll({ ...makeChain(amp), bypassed: true });
  window.choralimMonitorLevels(0, 0, 48000, 8.25);
  assert.equal(delay.textContent, "Est. round trip 8.3 ms");
  window.choralimMonitorLevels(0, 0, 48000, null);
  assert.equal(delay.textContent, "");
});

test("device overruns and late FX blocks stay separate and clear on reset", async t => {
  const { doc, poll } = await studio(t);
  const timing = doc.querySelector(".rack-timing");
  assert.equal(timing.textContent, "");
  await poll({ ...empty, deviceXRuns: 1 });
  assert.equal(timing.textContent, "1 I/O overrun");
  await poll({ ...makeChain(amp), deviceXRuns: 3, lateBlocks: 5 });
  assert.equal(timing.textContent, "3 I/O overruns · 5 late FX blocks");
  assert.match(timing.title, /increase the buffer/);
  await poll({ ...active, deviceXRuns: 0, lateBlocks: 0 });
  assert.equal(timing.textContent, "");
  assert.equal(timing.title, "");
});

test("slot switches and global bypass stay independent and the buffer is counted once", async t => {
  const { id, doc, action, click, calls, window, respond } = await studio(t, makeChain(amp, echo, room));
  assert.equal(id("monitorInsertLatency").textContent, "Insert delay · 204 samples");
  window.choralimMonitorLevels(0, 0, 48000);
  assert.equal(id("monitorInsertLatency").textContent, "Insert delay · 4.25 ms · 204 samples");
  window.choralimMonitorLevels(0, 0, 44100);
  assert.equal(id("monitorInsertLatency").textContent, "Insert delay · 4.63 ms · 204 samples");
  window.choralimMonitorLevels(0, 0, 0);
  const partial = makeChain(amp, { ...echo, bypassed: true }, room);
  action("bypass", 1).focus();
  await click("bypass", partial, 1);
  assert.deepEqual(calls.at(-1), { action: "bypass", index: 1, bypassed: true });
  assert.equal(doc.activeElement, action("bypass", 1));
  assert.equal(action("bypass", 1).getAttribute("aria-checked"), "false");
  assert.equal(action("bypass", 0).getAttribute("aria-checked"), "true");
  assert.equal(id("monitorInsertName").textContent, "Amp  →  Room");
  assert.equal(id("monitorInsertLatency").textContent, "Insert delay · 192 samples");
  await click("bypass", { ...partial, bypassed: true });
  assert.deepEqual(calls.at(-1), { action: "bypass", bypassed: true });
  assert.equal(id("monitorInsertLatency").textContent, "");
  assert.equal(id("monitorInsertName").textContent, "Dry input");
  respond(partial);
  window.dispatchEvent(new window.KeyboardEvent("keydown", { metaKey: true, shiftKey: true, key: "b" }));
  await settle();
  assert.deepEqual(calls.at(-1), { action: "bypass", bypassed: false });
  assert.equal(action("bypass", 1).getAttribute("aria-checked"), "false");
  assert.equal(id("monitorInsertName").textContent, "Amp  →  Room");
  await click("bypass", makeChain(...partial.slots.map(s => ({ ...s, bypassed: true }))), 0);
  assert.equal(id("monitorInsertName").textContent, "Dry input");
  assert.equal(id("monitorInsertLatency").textContent, "");
});

test("editor, reorder and remove target the current slot, including duplicate effects", async t => {
  const { doc, action, click, calls, poll } = await studio(t, makeChain(amp, echo, amp));
  assert.ok(action("earlier", 0).disabled);
  assert.ok(action("later", 2).disabled);
  await click("editor", makeChain(amp, echo, { ...amp, editorVisible: true }), 2);
  assert.deepEqual(calls.at(-1), { action: "editor", index: 2 });
  assert.match(action("editor", 2).textContent, /Show editor/);
  action("later", 0).focus();
  await click("later", makeChain(echo, amp, amp), 0);
  assert.deepEqual(calls.at(-1), { action: "move", index: 0, toIndex: 1 });
  assert.equal(doc.activeElement, action("later", 1));
  await poll(makeChain(echo, amp, amp));
  assert.equal(doc.activeElement, action("later", 1));
  action("earlier", 1).focus();
  await click("earlier", makeChain(amp, echo, amp), 1);
  assert.deepEqual(calls.at(-1), { action: "move", index: 1, toIndex: 0 });
  assert.equal(doc.activeElement, action("editor", 0));
  action("unload", 1).focus();
  await click("unload", makeChain(amp, amp), 1);
  assert.deepEqual(calls.at(-1), { action: "unload", index: 1 });
  assert.equal(doc.activeElement, action("editor", 1));
  assert.equal(doc.querySelectorAll(".rack-chain li").length, 2);
});

test("failed scans keep the current effects and a full chain refuses another picker", async t => {
  const full = makeChain(amp, echo, room, amp, echo, room);
  const partial = makeChain(...full.slots.slice(0, 5));
  const { doc, action, click, calls, poll } = await studio(t, partial);
  const length = () => doc.querySelectorAll(".rack-chain li").length;
  const checking = { ...partial, status: "scanning", name: "Noise gate" };
  action("choose").focus();
  await click("choose", checking);
  assert.equal(length(), 5);
  assert.equal(doc.querySelector(".rack-notice [data-action='unload']").hidden, true);
  await click("unload", checking, 0);
  assert.deepEqual(calls.at(-1), { action: "choose" });
  await poll({ ...partial, status: "error", error: "Unsupported effect." });
  assert.equal(length(), 5);
  assert.equal(doc.querySelector(".insert-error").textContent, "Unsupported effect.");
  await click("choose", checking);
  await poll({ ...full, status: "loading" });
  await poll(full);
  assert.equal(length(), 6);
  assert.equal(doc.activeElement, action("editor", 5));
  assert.equal(action("choose").getAttribute("aria-disabled"), "true");
  const count = calls.length;
  await click("choose", full);
  assert.equal(calls.length, count);
  await poll(new Error("Worker disconnected"));
  assert.equal(length(), 6);
  assert.equal(action("unload", 0).getAttribute("aria-disabled"), "true");
  await click("choose", full);
  assert.deepEqual(calls.at(-1), { action: "state" });
});

test("dry level history is active only on the visible signal workspace", async t => {
  const { window, doc, workspace } = await studio(t, makeChain());
  let time = 1000;
  window.performance.now = () => time;
  window.choralimMonitorLevels(33, 25);
  const paths = doc.querySelectorAll(".input-history path");
  assert.match(paths[0].getAttribute("d"), /L120 67V100Z$/);
  assert.match(paths[1].getAttribute("d"), /L120 75V100Z$/);
  time += 10;
  window.choralimMonitorLevels(98, 30);
  time += 50;
  window.choralimMonitorLevels(30, 20);
  assert.match(paths[0].getAttribute("d"), /L120 2V100Z$/);
  workspace.hidden = true;
  await settle();
  assert.equal(window.choralimMonitorLevels, undefined);
  workspace.hidden = false;
  await settle();
  time += 1000;
  window.choralimMonitorLevels(0, 0);
  assert.doesNotMatch(paths[0].getAttribute("d"), /L\d+ 2\b/);
});

test("effect recovery reports extra buffering and resets only the rack", async t => {
  const view = await studio(t, empty);
  assert.equal(view.action("resetEffects"), null);
  const guarded = { ...active, pipelineSamples: 128, guardSamples: 64, lateBlocks: 4 };
  await view.poll(guarded);
  assert.match(view.doc.querySelector(".rack-timing").textContent, /4 late FX blocks.*\+64 samples/);
  await view.click("resetEffects", { ...active, resetting: true });
  assert.deepEqual(view.calls.at(-1), { action: "resetEffects" });
  assert.equal(view.action("resetEffects").getAttribute("aria-disabled"), "true");
  await view.poll(active);
  assert.equal(view.action("resetEffects").getAttribute("aria-disabled"), "false");
  assert.equal(view.doc.querySelector(".rack-timing").textContent, "");
});
