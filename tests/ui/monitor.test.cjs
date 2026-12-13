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
  const action = key => doc.querySelector(`#monitorInsert [data-action="${key}"]`);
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
    async click(key, value) {
      result = value;
      action(key).click();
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
  assert.match(id("tapBLane").textContent, /recording stays dry/i);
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
