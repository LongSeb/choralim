// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { resolve } = require("node:path");
const { JSDOM, VirtualConsole } = require("jsdom");

const read = name => readFileSync(resolve(__dirname, "../../ui", name), "utf8");
const settle = () => new Promise(done => setImmediate(done));

// Record drawing commands for the current frame in CSS coordinates.
function canvasRecorder() {
  const commands = [];
  const context = { commands, clearRect() { commands.length = 0; } };
  for (const method of ["fillRect", "fillText", "beginPath", "moveTo", "lineTo", "closePath",
    "arc", "stroke", "fill", "save", "restore", "setLineDash", "setTransform"]) {
    context[method] = (...args) => commands.push([method, ...args]);
  }
  return context;
}

async function studio(t, { preview = false, calibration, initial = {} } = {}) {
  const errors = [];
  const virtualConsole = new VirtualConsole().on("jsdomError", err => errors.push(err));
  const { window: w } = new JSDOM(read("index.html"), {
    url: "https://juce.backend/", runScripts: "outside-only", virtualConsole
  });
  t.after(() => {
    w.close();
    assert.deepEqual(errors, []);
  });
  const doc = w.document;
  const id = key => doc.getElementById(key);
  const calls = [];
  const listeners = new Map();
  const replies = {
    getInitialState: { mode: "standalone", deviceOpen: true, ...initial },
    getCalibrationState: calibration, listCalibrationProfiles: [], getAudioDevices: {}
  };
  if (!preview) w.__JUCE__ = { backend: {
    addEventListener(name, listener) { listeners.set(name, listener); },
    emitEvent(event, { name, params, resultId }) {
      assert.equal(event, "__juce__invoke");
      calls.push([name, ...params]);
      queueMicrotask(() => listeners.get("__juce__complete")({ promiseId: resultId, result: replies[name] }));
    }
  } };
  let now = 100, serial = 0, resize;
  const frames = new Map();
  w.performance.now = () => now;
  w.requestAnimationFrame = callback => { frames.set(++serial, callback); return serial; };
  w.cancelAnimationFrame = key => frames.delete(key);
  const advance = ms => {
    now += ms;
    for (const [key, callback] of [...frames]) if (frames.delete(key)) callback(now);
  };
  const motion = new w.EventTarget();
  w.matchMedia = () => motion;
  w.ResizeObserver = class {
    constructor(callback) { resize = callback; }
    observe(element) { assert.equal(element, id("calHarmonicCanvas").parentElement); }
  };
  w.devicePixelRatio = 3;
  w.HTMLCanvasElement.prototype.getBoundingClientRect = () => ({ width: 640, height: 200 });
  w.HTMLCanvasElement.prototype.getContext = function () { return this.ctx ??= canvasRecorder(); };
  await settle(); // Also exercise initialization after DOMContentLoaded.
  w.eval(read("src/bridge.js"));
  await settle();
  const key = (el, key, options) => el.dispatchEvent(new w.KeyboardEvent("keydown", {
    bubbles: true, cancelable: true, key, ...options
  }));
  const mouse = (el, type, options) => el.dispatchEvent(new w.MouseEvent(type, {
    bubbles: true, cancelable: true, ...options
  }));
  const wheel = (el, deltaY, shiftKey = false) =>
    el.dispatchEvent(new w.WheelEvent("wheel", { cancelable: true, deltaY, shiftKey }));
  const change = (el, value) => { el.value = value; el.dispatchEvent(new w.Event("change")); };
  return { w, doc, id, calls, ui: w.ChoralimUI, advance, motion, resize, key, mouse, wheel, change };
}

function pointerControl(w, el) {
  let captured;
  el.setPointerCapture = id => { captured = id; };
  el.releasePointerCapture = id => { assert.equal(id, captured); captured = undefined; };
  return (type, clientY, options = {}, pointerId = 1) => {
    const event = new w.MouseEvent("pointer" + type, { bubbles: true, clientY, ...options });
    Object.defineProperty(event, "pointerId", { value: pointerId });
    el.dispatchEvent(event);
    if (type === "down" && !options.altKey) assert.equal(captured, pointerId);
    if (type === "up" || type === "cancel") assert.equal(captured, undefined);
  };
}

test("The tuner holds its bars at lock, honors reduced motion and clears a stale native pitch", async t => {
  const { w, id, ui, motion, advance } = await studio(t);
  const needle = id("calNeedleCarriage");
  const canvas = id("calStrobeCanvas");
  const bars = () => canvas.ctx.commands.filter(([op]) => op === "fillRect");
  const pitch = cents => ui.applyCalibration({
    liveTuner: { valid: true, frequencyHz: 440 * 2 ** (cents / 1200) }
  });
  advance(16);
  const idle = bars();
  assert.ok(idle.length > 10);
  pitch(-24);
  advance(35);
  assert.ok(needle.classList.contains("is-clip"));
  const moving = bars();
  advance(35);
  assert.notDeepEqual(bars(), moving);
  pitch(0);
  advance(40);
  assert.ok(needle.classList.contains("is-good"));
  const locked = bars();
  advance(40);
  assert.deepEqual(bars(), locked);
  motion.dispatchEvent(Object.assign(new w.Event("change"), { matches: true }));
  pitch(8);
  advance(16);
  assert.equal(needle.style.left, "58%");
  assert.ok(needle.classList.contains("is-warn"));
  assert.deepEqual(bars(), locked);
  advance(1700);
  assert.equal(needle.style.left, "50%");
  assert.equal(needle.classList.contains("is-live"), false);
  // Idle uses a wider bar spacing but retains the last phase.
  assert.equal(bars()[1][1] - bars()[0][1], idle[1][1] - idle[0][1]);
});

test("Harmonic inspection shows measured stems, ignores f13 and scales the dispersion label per string", async t => {
  const calibration = { phase: "completed", active: false, activeStringNumber: 6,
    profile: { stringCount: 6, fullyCalibrated: true, scaleLengthMm: 632.5, pickupPositionLabel: "Custom piezo",
      strings: [40, 45, 50, 55, 59, 64].map((midiNote, i) => ({
        stringIndex: 6 - i, midiNote, f0Hz: 82 + i, calibrated: true, fletcherB0: i ? 0.00016 : 0.00008,
        partials: [{ n: 1, amplitudeRelDb: 0, centsStretch: 0 }, { n: 3, amplitudeRelDb: -18 },
          { n: 13, amplitudeRelDb: -24 }]
      })) } };
  const { id, resize, change } = await studio(t, { calibration });
  assert.equal(id("calScaleSelect").value, "632.5");
  assert.equal(id("calPickupSelect").value, "Custom piezo");
  const canvas = id("calHarmonicCanvas");
  const labels = () => canvas.ctx.commands.filter(([op]) => op === "fillText").map(cmd => cmd[1]);
  assert.deepEqual([canvas.width, canvas.height], [1600, 500]);
  assert.equal(labels().filter(label => /^f\d+$/.test(label)).length, 12);
  assert.ok(labels().includes("+10.0¢ @ f12"));
  const arcs = canvas.ctx.commands.filter(([op]) => op === "arc");
  assert.equal(arcs.length, 3); // Two in-range partials and the dispersion endpoint.
  assert.ok(arcs[0][1] < arcs[1][1] && arcs[0][2] < arcs[1][2]);
  change(id("calTraceSelect"), "1");
  assert.equal(id("calReadoutF0").textContent, "83.00 Hz");
  assert.ok(labels().includes("+19.9¢ @ f12"));
  canvas.getBoundingClientRect = () => ({ width: 400, height: 160 });
  resize();
  assert.deepEqual([canvas.width, canvas.height], [1000, 400]);
  assert.ok(labels().includes("+19.9¢ @ f12"));
});

test("Preview marks pickup notches and supports retry, a twelfth-fret pass and cancellation", async t => {
  const { id, ui, change, advance } = await studio(t, { preview: true });
  const cal = () => ui.getState().calibration;
  change(id("calPickupSelect"), "Neck");
  if (!cal().enableFret12Pass) id("calFret12Toggle").click();
  id("calStartBtn").click();
  const pluck = () => { ui.triggerPreviewPluck(); advance(1400); };
  pluck();
  const commands = id("calHarmonicCanvas").ctx.commands;
  // The neck pickup lies near nodes of the fourth and eighth partials.
  assert.equal(commands.filter(([op]) => op === "closePath").length, 3); // Two notches plus curve fill.
  assert.equal(cal().takesCaptured, 1);
  id("calRetryStringBtn").click();
  assert.equal(cal().takesCaptured, 0);
  for (let i = 0; i < 6 * cal().takesRequired; i++) pluck();
  assert.equal(cal().phase, "fret12");
  assert.equal(cal().activeString, 6);
  ui.triggerPreviewPluck();
  advance(500);
  assert.ok(Math.abs(cal().detectedHz - 2 * cal().strings[6].targetHz) < 1);
  id("calCancelBtn").click();
  advance(1400);
  assert.equal(cal().phase, "idle");
  assert.equal(cal().isRunning, false);
  assert.equal(cal().strings[6].fret12Locked, false);
});

test("Trim sends at most one update per frame and flushes the final drag value immediately", async t => {
  const { id, w, ui, advance, calls } = await studio(t);
  const knob = id("inputTrimKnob");
  const pointer = pointerControl(w, knob);
  const sent = () => calls.filter(([name]) => name === "setInputTrimDb").map(call => call[1]);
  pointer("down", 180);
  pointer("move", 165);
  pointer("move", 150);
  pointer("move", 0, {}, 2);
  assert.equal(knob.getAttribute("aria-valuenow"), "8.0");
  assert.deepEqual(sent(), []);
  advance(16);
  assert.deepEqual(sent(), [8]);
  advance(500);
  ui.applyState({ inputTrimDb: -4 });
  assert.equal(ui.getState().inputTrimDb, 8);
  pointer("move", 120, { shiftKey: true });
  pointer("up", 120);
  assert.deepEqual(sent(), [8, 8.8]);
  advance(16);
  assert.deepEqual(sent(), [8, 8.8]);
  assert.ok(!knob.classList.contains("is-dragging"));
  pointer("down", 0, { altKey: true });
  assert.equal(sent().at(-1), 0);
});

test("Trim keyboard, wheel and reset gestures respect the hardware range and accessible value", async t => {
  const { id, key, mouse, wheel, ui } = await studio(t);
  const knob = id("inputTrimKnob");
  for (const [button, value, shiftKey] of [
    ["ArrowRight", 0.5], ["ArrowLeft", -2.5, true], ["PageUp", 3.5], ["PageDown", -2.5],
    ["Home", -24], ["ArrowDown", -24], ["End", 24], ["ArrowUp", 24], ["Backspace", 0]
  ]) {
    assert.equal(key(knob, button, { shiftKey }), false);
    assert.equal(knob.getAttribute("aria-valuenow"), value.toFixed(1));
    assert.equal(ui.getState().inputTrimDb, value);
  }
  for (const reset of [knob, id("trimValueReadout")]) {
    wheel(knob, -1);
    wheel(knob, 1, true);
    assert.equal(ui.getState().inputTrimDb, 0.4);
    mouse(reset, "dblclick");
    assert.equal(ui.getState().inputTrimDb, 0);
  }
});

test("Stale telemetry cannot undo DC, trim and clip edits, but subsequent host changes take effect", async t => {
  const { id, key, calls, ui, advance } = await studio(t);
  ui.applyState({ trimDb: -3, dcHpfEnabled: true, peakDbfs: -0.1, monitorEnabled: false,
    calibrated: true, calibration: { liveTuner: { valid: false } } });
  const latch = id("clipLatchBtn");
  assert.ok(latch.classList.contains("is-clipped"));
  key(id("inputTrimKnob"), "ArrowUp");
  id("dcFilterToggle").click();
  latch.click();
  assert.deepEqual(calls.slice(-3), [["setInputTrimDb", -2.5], ["setDcFilterEnabled", false], ["clearClip"]]);
  const packet = { inputTrimDb: 4, dcFilterEnabled: true, clipped: true };
  ui.applyTelemetry(packet);
  assert.equal(ui.getState().inputTrimDb, -2.5);
  assert.equal(id("dcFilterToggle").getAttribute("aria-checked"), "false");
  assert.equal(latch.classList.contains("is-clipped"), false);
  advance(300);
  ui.applyTelemetry(packet);
  assert.equal(ui.getState().inputTrimDb, 4);
  assert.equal(id("dcFilterToggle").getAttribute("aria-checked"), "true");
  assert.ok(latch.classList.contains("is-clipped"));
  ui.applyTelemetry({ monitorEnabled: true, deviceOpen: false, pluginMode: true,
    sampleRate: 96000, bufferSize: 512, latencyMs: 12 });
  assert.equal(latch.classList.contains("is-clipped"), false);
  assert.equal(ui.getState().hostMode, "daw");
  assert.equal(ui.getState().channelLabel, "");
  assert.equal(ui.getState().latencyMs, 12);
  ui.applyState({ isStandalone: true });
  assert.equal(ui.getState().hostMode, "standalone");
});

test("Reference pitch supports fine drag, wheel, typed edits, cancellation and reset", async t => {
  const { w, id, doc, mouse, key, wheel } = await studio(t);
  const control = id("calA4Control"), input = id("calA4Input");
  const reference = () => Number(control.getAttribute("aria-valuenow"));
  const pointer = pointerControl(w, control);
  pointer("down", 50);
  pointer("move", 40);
  assert.equal(reference(), 442);
  pointer("move", 36, { shiftKey: true });
  pointer("cancel", 36);
  assert.equal(reference(), 442.2);
  wheel(control, 1, true);
  assert.equal(reference(), 442.1);
  key(control, "ArrowLeft");
  assert.equal(reference(), 441.6);
  pointer("down", 40, { altKey: true });
  assert.equal(reference(), 440);
  key(control, "F2");
  assert.equal(doc.activeElement, input);
  input.value = "451";
  key(input, "Escape");
  assert.equal(doc.activeElement, control);
  assert.equal(reference(), 440);
  mouse(control, "dblclick");
  input.value = "441.3";
  key(input, "Enter");
  assert.equal(reference(), 441.3);
  assert.equal(doc.activeElement, control);
  key(control, "Enter");
  input.value = "500";
  input.blur();
  assert.equal(reference(), 466);
  key(control, "0");
  assert.equal(reference(), 440);
});

test("An A4 edit cannot push a note beyond the tracker, and reset restores the preset", async t => {
  const { id, doc, ui, key, change } = await studio(t);
  const hz = doc.querySelector('[aria-label="String 1 target in Hz"]');
  const previous = hz.value;
  hz.focus();
  hz.value = "123";
  key(hz, "Escape");
  assert.equal(hz.value, previous);
  key(hz, "Enter");
  assert.notEqual(doc.activeElement, hz);
  const note = doc.querySelector('[aria-label="String 1 target note"]');
  change(note, "89");
  assert.equal(note.value, "89");
  key(id("calA4Control"), "Enter");
  id("calA4Input").value = "466";
  key(id("calA4Input"), "Enter");
  assert.equal(ui.getState().calibration.referenceA4Hz, 440);
  assert.match(id("calRejectionLine").textContent, /outside 20–1400/);
  id("calResetTuningBtn").click();
  assert.equal(note.value, "64");
  change(id("calScaleSelect"), "647.7");
  assert.equal(ui.getState().calibration.scaleLengthMm, 647.7);
});

test("Workspace and theme keys move focus, and the I/O popover handles inside and outside clicks", async t => {
  const { doc, id, ui, key, mouse, calls } = await studio(t);
  key(id("tab-calibrate"), "ArrowRight");
  assert.equal(doc.activeElement, id("tab-signal"));
  assert.equal(ui.getState().activeWorkspace, "signal");
  id("railProfileBtn").click();
  assert.equal(ui.getState().activeWorkspace, "calibrate");
  key(doc.body, "2", { ctrlKey: true });
  assert.equal(ui.getState().activeWorkspace, "signal");
  ui.setWorkspace("calibrate");
  const amber = doc.querySelector('[data-theme-choice="obsidian-amber"]');
  key(amber, "ArrowLeft");
  assert.equal(doc.activeElement.dataset.themeChoice, "royal-purple");
  assert.equal(doc.documentElement.dataset.theme, "royal-purple");
  assert.deepEqual(calls.at(-1), ["setTheme", "royal-purple"]);
  ui.openAudioIo();
  await settle();
  mouse(id("audioIoPopover"), "pointerdown");
  assert.equal(ui.getState().audioIo.open, true);
  key(doc.body, "Escape");
  assert.equal(doc.activeElement, id("ioPopoverTrigger"));
  assert.equal(ui.getState().audioIo.open, false);
  ui.openAudioIo();
  mouse(doc.body, "pointerdown");
  assert.equal(ui.getState().audioIo.open, false);
});

test("Device refresh recovers from a lost reply, ignores late data and reports synchronous host errors", async t => {
  const { w, id, ui } = await studio(t);
  const backend = w.__JUCE__.backend;
  const send = backend.emitEvent;
  let timeout, delayed;
  w.setTimeout = (callback, ms) => { if (ms === 7000) timeout = callback; return 1; };
  backend.emitEvent = (...args) => { delayed = args; };
  ui.openAudioIo();
  assert.equal(id("ioRefreshBtn").disabled, true);
  timeout();
  await settle();
  assert.match(id("ioErrorText").textContent, /timed out: getAudioDevices/);
  assert.equal(id("ioRefreshBtn").disabled, false);
  backend.emitEvent = () => { throw new Error("Disconnected"); };
  id("ioRefreshBtn").click();
  await settle();
  assert.equal(id("ioErrorText").textContent, "Disconnected");
  send(...delayed);
  await settle();
  assert.equal(id("ioErrorText").textContent, "Disconnected");
  backend.emitEvent = send;
  id("ioRefreshBtn").click();
  await settle();
  assert.equal(id("ioErrorBanner").hidden, true);
  id("tab-calibrate").focus();
  assert.equal(ui.getState().audioIo.open, false);
});
