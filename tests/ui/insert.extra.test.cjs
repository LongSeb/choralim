// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { resolve } = require("node:path");
const { JSDOM } = require("jsdom");

function insert(t) {
  const read = name => readFileSync(resolve(__dirname, "../../plugin", name), "utf8");
  const { window } = new JSDOM(read("insert.html"), { runScripts: "outside-only" });
  t.after(() => window.close());
  const id = name => window.document.getElementById(name);
  return { window, id, load: () => window.eval(read("insert.js")) };
}

test("Insert stays unarmed when loaded without a host", t => {
  const { id, load } = insert(t);
  load();
  assert.equal(id("arm").disabled, true);
  assert.match(id("status").textContent, /Open Choralim in a DAW/);
});

test("Insert channel changes, copy acknowledgement and clearing respect the host's take state", t => {
  const { window, id, load } = insert(t);
  let render, expire;
  const commands = [];
  window.__JUCE__ = { backend: {
    addEventListener(event, listener) { assert.equal(event, "insertState"); render = listener; },
    emitEvent(event, command) { assert.equal(event, "insertCommand"); commands.push(command); }
  } };
  window.setTimeout = callback => { expire = callback; return 1; };
  load();
  const initial = { phase: "idle", tuning: "drop-d", available: true, inputs: 2, channel: 0,
    rate: 48000, samples: 0, maxSeconds: 60, notes: 0, error: "", calibrated: true };
  render(initial);
  for (const value of ["1", "0"]) {
    id("input").value = value;
    id("input").dispatchEvent(new window.Event("change"));
  }
  assert.deepEqual(commands, ["refresh", "right", "left"]);
  render({ ...initial, phase: "transcribing" });
  assert.equal(id("input").disabled, true);
  assert.equal(id("clear").disabled, true);
  assert.match(id("empty").textContent, /Analyzing/);
  const take = { ...initial, phase: "ready", limit: true, notes: 1, samples: 2880000 };
  render({ ...take, tab: "test output" });
  assert.equal(id("clock").textContent, "60.0 / 60 s");
  assert.equal(id("count").textContent, "1 note");
  assert.match(id("status").textContent, /limit reached/);
  id("copy").click();
  assert.equal(commands.at(-1), "copy");
  assert.equal(id("copy").textContent, "Copy tab");
  render({ ...take, copied: true });
  assert.equal(id("copy").textContent, "Copied");
  assert.equal(id("tab").textContent, "test output");
  expire();
  assert.equal(id("copy").textContent, "Copy tab");
  id("clear").click();
  assert.equal(commands.at(-1), "clear");
  render(initial);
  assert.equal(id("tab").textContent, "");
  assert.equal(id("copy").disabled, true);
});
