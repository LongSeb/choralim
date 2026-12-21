// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const read = file => fs.readFileSync(path.join(__dirname, "../../ui", file), "utf8");
const html = read("index.html");
const script = read("src/workspaces.js");

function open(t, configure) {
  const { window } = new JSDOM(html, { runScripts: "outside-only", url: "https://juce.backend/" });
  t.after(() => window.close());
  configure?.(window);
  window.eval(script);
  const layouts = window.ChoralimWorkspaces();
  const $ = selector => window.document.querySelector(selector);
  const events = [];
  window.addEventListener("choralim-layout", event => events.push(event.detail));
  function update(name, phase = "ready") {
    // Match the bridge moving the one transport into the active editor.
    const workspace = $("#workspace-" + (name === "tablature" && phase === "ready" ? "tablature" : "record"));
    workspace.insertBefore($("#takeTransport"), workspace.querySelector(".readiness-stage"));
    layouts.update(name, { phase });
  }
  function choose(name, value) {
    const field = $('#layoutOptions [name="' + name + '"]');
    field.value = value;
    field.dispatchEvent(new window.Event(field.type === "range" ? "input" : "change", { bubbles: true }));
  }
  return { ...layouts, update, window, $, events, choose, panel: $("#performancePanel") };
}

test("The same hidden performance mount follows the transport, including the empty tab preview", t => {
  const { $, panel, update, show, mode, events } = open(t);
  assert.equal(panel.hidden, true);
  assert.equal(panel.childElementCount, 0);
  const timeline = $(".timeline-stage");
  const content = panel.appendChild(panel.ownerDocument.createElement("video"));
  update("record", "empty");
  assert.equal(mode(), "hidden");
  assert.ok($("#workspace-record .subbar-right .layout-trigger"));
  show("pitch");
  assert.equal(panel.hidden, false);
  assert.equal(events.at(-1), "pitch");
  const count = events.length;
  update("record", "recording");
  show("pitch");
  show("unknown");
  assert.equal(events.length, count);
  update("tablature", "recording");
  assert.equal(mode(), "hidden");
  assert.equal(panel.parentElement, $("#tabPreview"));
  show("split");
  update("tablature");
  assert.equal(mode(), "split");
  assert.equal(panel.firstChild, content);
  assert.equal(panel.parentElement, timeline.parentElement);
  assert.equal(timeline, $(".timeline-stage"));
  assert.ok($("#workspace-tablature .subbar-right .layout-trigger"));
  show("overlay");
  assert.equal(events.at(-1), "overlay");
  update("signal");
  assert.equal(mode(), "hidden");
  assert.equal(panel.hidden, true);
  update("record");
  assert.equal(mode(), "pitch");
  show("hidden");
  assert.equal(panel.hidden, true);
});

test("Presets and individual panel choices respect native availability and never replace note controls", t => {
  const { $, update, mode } = open(t);
  update("tablature");
  const workspace = $("#workspace-tablature");
  const board = $("#tabFretboard");
  const transport = $("#takeTransport");
  $('[data-preset="Focus"]').click();
  for (const name of ["overview", "clips", "waveform", "inspector", "fretboard"]) {
    assert.ok(workspace.classList.contains("hide-" + name));
  }
  $('#layoutOptions [name="fretboard"]').click();
  assert.equal(workspace.classList.contains("hide-fretboard"), false);
  assert.equal($("#layoutOptions [aria-pressed=true]"), null);
  $('[data-preset="Pitch"]').click();
  assert.equal(mode(), "pitch");
  assert.equal(workspace.classList.contains("hide-inspector"), false);
  $('[data-preset="Studio"]').click();
  assert.equal(mode(), "hidden");
  assert.equal($("#tabMap").hidden, true);
  assert.equal($("#tabInspector").hidden, true);
  assert.equal($("#tabFretboard"), board);
  assert.equal($("#takeTransport"), transport);
  update("record");
  assert.equal($('#layoutOptions [name="waveform"]').parentElement.hidden, true);
  $('[data-preset="Focus"]').click();
  assert.equal($("#workspace-record").classList.contains("hide-waveform"), false);
});

test("Each workspace retains its own dock, axis sizes and panels across reload and reset", t => {
  const first = open(t);
  first.update("record");
  first.choose("mode", "split");
  first.choose("dock", "left");
  first.choose("width", "42");
  first.choose("dock", "bottom");
  first.choose("height", "234");
  first.$('#layoutOptions [name="overview"]').click();
  first.update("tablature");
  first.show("overlay");
  const { window, $, panel, update, mode, choose } = open(t, ({ localStorage }) => {
    for (const [key, value] of Object.entries(first.window.localStorage)) localStorage.setItem(key, value);
  });
  update("record");
  const host = panel.parentElement;
  assert.equal(mode(), "split");
  assert.equal(host.dataset.dock, "bottom");
  assert.equal(host.style.getPropertyValue("--dock-size"), "234px");
  assert.equal($('#layoutOptions [name="overview"]').checked, false);
  choose("dock", "left");
  assert.equal(host.style.getPropertyValue("--dock-size"), "42%");
  update("tablature");
  assert.equal(mode(), "overlay");
  assert.equal(host.dataset.dock, "right");
  $(".layout-reset").click();
  assert.equal(mode(), "hidden");
  assert.equal(window.localStorage.length, 1);
  update("record");
  assert.equal(mode(), "split");
  assert.equal(host.dataset.dock, "left");
});

test("Malformed and unavailable storage fall back safely and oversized values stay in bounds", t => {
  const { $, update, mode, panel, choose } = open(t, ({ localStorage }) => {
    localStorage.setItem("choralim.layout.v1.record", "{");
    localStorage.setItem("choralim.layout.v1.tablature", JSON.stringify({
      mode: "bad", dock: "constructor", overview: "no", width: 123456, height: -400
    }));
  });
  update("record");
  assert.equal(mode(), "hidden");
  update("tablature");
  assert.equal(mode(), "hidden");
  assert.equal($('#layoutOptions [name="overview"]').checked, true);
  assert.equal(panel.parentElement.dataset.dock, "right");
  choose("mode", "pitch");
  assert.equal($("#layoutSize").value, $("#layoutSize").max);
  choose("dock", "top");
  assert.equal($("#layoutSize").value, $("#layoutSize").min);

  const blocked = open(t, window => {
    Object.defineProperty(window, "localStorage", { get() { throw new Error("Blocked"); } });
  });
  blocked.update("record");
  blocked.show("pitch");
  assert.equal(blocked.mode(), "pitch");
  assert.match(blocked.$(".layout-feedback").textContent, /session/);
  blocked.$(".layout-reset").click();
  assert.equal(blocked.mode(), "hidden");
});

test("Escape closes Layout before the editor clears a selection and ordinary shortcuts pass through", t => {
  const { $, window, update } = open(t);
  update("tablature");
  const trigger = $(".layout-trigger");
  const key = value => new window.KeyboardEvent("keydown", { key: value, bubbles: true, cancelable: true });
  trigger.click();
  assert.equal(trigger.getAttribute("aria-expanded"), "true");
  const preset = $('[data-preset="Studio"]');
  preset.focus();
  assert.equal(preset.dispatchEvent(key("r")), true);
  assert.equal(preset.dispatchEvent(key("Escape")), false);
  assert.equal(window.document.activeElement, trigger);
  assert.equal($("#layoutOptions").hidden, true);
  assert.equal(trigger.dispatchEvent(key("Escape")), true);
  trigger.click();
  $("#scoreTrack").dispatchEvent(new window.Event("pointerdown", { bubbles: true }));
  assert.equal(trigger.getAttribute("aria-expanded"), "false");
  trigger.click();
  update("record");
  assert.equal($("#layoutOptions").hidden, true);
});
