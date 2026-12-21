// SPDX-License-Identifier: Apache-2.0
const {test} = require("node:test");
const assert = require("node:assert/strict");
const {readFileSync} = require("node:fs");
const {resolve} = require("node:path");
const {JSDOM} = require("jsdom");

function editor(t) {
  const read = file => readFileSync(resolve(__dirname, "../../plugin", file), "utf8");
  const dom = new JSDOM(read("insert.html"), {runScripts: "outside-only"});
  t.after(() => dom.window.close());
  const commands = [];
  let render;
  dom.window.__JUCE__ = {backend: {
    addEventListener(key, callback) { if (key === "insertState") render = callback; },
    emitEvent(key, command) { if (key === "insertCommand") commands.push(command); }
  }};
  dom.window.eval(read("insert.js"));
  return {
    id: key => dom.window.document.getElementById(key),
    state: (phase, requireTrack = true) => render({phase, requireTrack, available:true, tuning:"standard",
      inputs:2, channel:0, rate:48000, samples:0, maxSeconds:60, notes:0, error:""}),
    commands
  };
}

test("The insert sends a request for track confirmation by default and locks the source during capture", t => {
  const {id, state, commands} = editor(t);
  state("idle");
  id("arm").click();
  assert.deepEqual(commands, ["refresh", "arm"]);
  state("armed");
  assert.ok(id("consent").disabled);
  assert.match(id("guide").textContent, /track confirmation/);
  state("recording");
  id("arm").click();
  assert.equal(commands.at(-1), "finish");
});

test("Manual consent warns about other tracks and expires after a take or cancellation", t => {
  const {id, state, commands} = editor(t);
  for (const end of ["ready", "idle"]) {
    state("idle");
    id("consent").value = "armManual";
    state("idle");
    assert.match(id("guide").textContent, /another track/);
    id("arm").click();
    assert.equal(commands.at(-1), "armManual");
    state("armed", false);
    state(end, false);
    state("idle", false);
    assert.equal(id("consent").value, "arm");
  }
});
