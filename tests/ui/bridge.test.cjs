// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM, VirtualConsole } = require("jsdom");

const readUI = file => fs.readFileSync(path.join(__dirname, "../../ui", file), "utf8");
const settle = () => new Promise(resolve => setImmediate(resolve));

// Run the embedded UI with JUCE's asynchronous invoke/complete protocol. The
// host replies use the field names emitted by the native app and insert.
async function openStudio(t, mode, manualFrames = false, take, media = {}) {
  const errors = [];
  const virtualConsole = new VirtualConsole();
  virtualConsole.on("jsdomError", error => errors.push(error.message));
  const { window } = new JSDOM(readUI("index.html"), {
    url: "https://juce.backend/", runScripts: "outside-only", pretendToBeVisual: true, virtualConsole
  });
  t.after(() => {
    window.close();
    assert.deepEqual(errors, []);
  });
  // These tests check controls and text. jsdom has no canvas renderer.
  window.HTMLCanvasElement.prototype.getContext = () => null;
  window.HTMLDialogElement.prototype.showModal = function () { this.open = true; };
  window.HTMLDialogElement.prototype.close = function () { this.open = false; };
  const calls = [];
  const listeners = new Map();
  const replies = {
    getInitialState: { mode, deviceOpen: true, theme: "royal-purple", sampleRate: 48000, bufferSize: 128, take,
      media: { camera: true, tracking: true, video: true, ...media } },
    getAudioDevices: {
      mode, deviceTypes: ["WASAPI"], currentDeviceType: "WASAPI",
      inputDevices: ["Guitar"], currentInputDevice: "Guitar",
      outputDevices: ["Monitors"], currentOutputDevice: "Monitors",
      inputChannels: ["Left", "Right"], currentInputChannel: 1,
      sampleRates: [44100, 48000], currentSampleRate: 48000,
      bufferSizes: [64, 128], currentBufferSize: 128
    },
    listCalibrationProfiles: []
  };
  if (mode !== "preview") window.__JUCE__ = { backend: {
    addEventListener(name, listener) { listeners.set(name, listener); },
    emitEvent(event, { name, params, resultId }) {
      assert.equal(event, "__juce__invoke");
      calls.push({ name, params });
      if (name === "configureCalibration") {
        const [config] = params;
        const profile = {
          stringCount: config.stringCount, tuningPresetId: config.presetId,
          referenceA4Hz: config.referenceA4Hz, instrumentName: config.instrumentName,
          scaleLengthMm: config.scaleLengthMm, pickupPositionLabel: config.pickupLabel,
          strings: config.strings.map(({ stringNumber, midiNote, targetHz }) => ({
            stringIndex: stringNumber, midiNote, targetHz, f0Hz: targetHz, calibrated: false
          }))
        };
        replies.startCalibration = { active: true, phase: "noise_floor",
          activeStringNumber: config.stringCount, enableFret12Pass: config.enableFret12Pass, profile };
      }
      queueMicrotask(() => listeners.get("__juce__complete")({
        promiseId: resultId, result: replies[name] ?? null
      }));
    }
  }};
  // Drive a complete example deterministically without real-time sleeps.
  const frames = [];
  if (manualFrames) window.requestAnimationFrame = callback => frames.push(callback);
  const finishPluck = () => {
    for (const callback of frames.splice(0)) callback(window.performance.now() + 1500);
  };
  window.eval(readUI("src/fretboard.js"));
  window.eval(readUI("src/tabmap.js"));
  window.HTMLMediaElement.prototype.load = () => {};
  window.HTMLMediaElement.prototype.pause = () => {};
  window.eval(readUI("src/workspaces.js"));
  window.eval(readUI("src/performance.js"));
  window.eval(readUI("src/webcamera.js"));
  window.eval(readUI("src/media.js"));
  window.eval(readUI("src/bridge.js"));
  await settle();
  const doc = window.document;
  return { doc, finishPluck, id: key => doc.getElementById(key), calls, replies, calibration: listeners.get("calibration"),
    telemetry: listeners.get("telemetry"), state: listeners.get("state"), takeEvent: listeners.get("take") };
}

for (const mode of ["standalone", "plugin"]) {
  test(mode + " can enlarge the live tuner without affecting calibration", async t => {
    const { doc, id, calibration } = await openStudio(t, mode, true);
    const expanded = () => id("workspace-calibrate").classList.contains("tuner-only");
    const freeTuning = () => id("workspace-calibrate").classList.contains("free-tuning");
    assert.equal(freeTuning(), true);
    keyDown(doc.querySelector('[aria-label="String 3 target note"]'), "t");
    assert.equal(expanded(), false);
    keyDown(doc.body, "t");
    assert.equal(expanded(), true);
    calibration({ liveTuner: { valid: true, frequencyHz: 185 } });
    assert.equal(id("calTargetTitle").textContent, "F#3");
    calibration({ liveTuner: { valid: false } });
    assert.equal(freeTuning(), true);
    keyDown(doc.body, "Escape");
    assert.equal(expanded(), false);
    id("tunerFocus").click();
    assert.equal(expanded(), true);
    id("calStartBtn").click();
    await settle();
    assert.equal(expanded(), false);
    assert.equal(id("tunerFocus").hidden, true);
    assert.equal(freeTuning(), false);
  });

  test(mode + " tunes chromatically without selecting a string or editing the profile", async t => {
    const { doc, id, calibration, calls, telemetry } = await openStudio(t, mode, true);
    const ui = doc.defaultView.ChoralimUI;
    assert.match(id("tab-calibrate").textContent, /Tuner/);
    assert.match(id("calStageEyebrow").textContent, /CHROMATIC TUNER/);
    assert.equal(id("calTargetTitle").textContent, "—");
    assert.equal(id("calMeasuredHz").textContent, "Listening");
    const third = doc.querySelector('[aria-label="String 3 target note"]');
    assert.equal(third.selectedOptions[0].textContent, "G3");
    const play = (midi, cents) => calibration({
      liveTuner: { valid: true, frequencyHz: 440 * 2 ** ((midi - 69 + cents / 100) / 12), centsOffset: 999 }
    });
    for (const theme of ["royal-purple", "obsidian-amber"]) {
      ui.setTheme(theme);
      play(55, -42);
      assert.equal(id("calTargetTitle").textContent, "G3");
      assert.equal(id("calCentsHero").textContent, "-42.0¢");
      play(54, 9);
      assert.equal(id("calTargetTitle").textContent, "F#3");
      assert.equal(id("calCentsHero").textContent, "+9.0¢");
      assert.ok(id("calDirSharp").classList.contains("is-warn-lit"));
      play(54, 0);
      assert.equal(id("calMeasuredHz").textContent, "LIVE 185.00 Hz");
      assert.equal(id("calTargetHz").textContent, "A4 440.0 Hz");
      assert.equal(id("calCentsHero").textContent, "0.0¢");
      assert.ok(id("calDirLock").classList.contains("is-good-lit"));
    }
    assert.equal(third.selectedOptions[0].textContent, "G3");
    assert.equal(ui.getState().calibration.draft, false);
    assert.equal(calls.some(call => /calibration/i.test(call.name) && !/^(get|list)/.test(call.name)), false);
    calibration({ liveTuner: { valid: false, frequencyHz: 185, rmsDb: -21 } });
    assert.equal(id("calTargetTitle").textContent, "—");
    assert.equal(id("calCentsHero").textContent, "—");
    assert.equal(id("calMeasuredHz").textContent, "Listening");
    assert.equal(id("calRejectionLine").hidden, true);
    play(69, 0);
    assert.equal(id("calRejectionLine").hidden, true);
    id("calA4Control").dispatchEvent(new doc.defaultView.KeyboardEvent("keydown", { key: "ArrowUp" }));
    assert.equal(id("calTargetHz").textContent, "A4 440.5 Hz");
    assert.equal(id("calCentsHero").textContent, "-2.0¢");
    play(69, 0);
    assert.equal(id("calCentsHero").textContent, "-2.0¢");
    telemetry({ inputChannelActive: false });
    assert.equal(id("calMeasuredHz").textContent, "No input");
    assert.match(id("calPromptText").textContent, mode === "plugin" ? /track/ : /Audio I\/O/);
    assert.equal(id("calTargetTitle").textContent, "—");
  });
}

test("mic gate chatter never opens a warning row beside Recalibrate All", async t => {
  const { doc, id, calibration, telemetry } = await openStudio(t, "standalone", true);
  let now = 0;
  doc.defaultView.performance.now = () => now;
  const strings = [64, 59, 55, 50, 45, 40].map((midiNote, i) => ({
    midiNote, stringIndex: i + 1, calibrated: true, f0Hz: 440 * 2 ** ((midiNote - 69) / 12)
  }));
  calibration({ phase: "completed", active: false, activeProfileId: "acoustic",
    profile: { stringCount: 6, fullyCalibrated: true, strings } });
  const prompt = id("calPromptText").textContent;
  const frame = (ms, rmsDb, expected) => {
    now += ms;
    calibration({ liveTuner: { valid: false, rmsDb } });
    assert.equal(id("calMeasuredHz").textContent, expected);
    assert.equal(id("calRejectionLine").hidden, true);
    assert.equal(id("calPromptText").textContent, prompt);
    assert.equal(id("calStartBtn").textContent, "Recalibrate All");
  };
  for (let i = 0; i < 20; ++i) frame(100, i % 2 ? -100 : -32, "Listening");
  frame(100, -32, "Listening");
  frame(749, -32, "Listening");
  frame(1, -32, "No clear pitch");
  frame(20, -100, "No clear pitch");
  frame(800, -32, "No clear pitch");
  frame(20, -100, "No clear pitch");
  frame(1499, -100, "No clear pitch");
  frame(1, -100, "Listening");
  frame(10, -32, "Listening");
  frame(750, -32, "No clear pitch");
  calibration({ liveTuner: { valid: true, frequencyHz: 220 } });
  assert.equal(id("calMeasuredHz").textContent, "LIVE 220.00 Hz");
  frame(10, -32, "Listening");
  frame(750, -32, "No clear pitch");
  telemetry({ inputChannelActive: false });
  assert.equal(id("calMeasuredHz").textContent, "No input");
  telemetry({ inputChannelActive: true });
  frame(10, -32, "Listening");
});

test("guided capture keeps exact targets, updates hints between plucks and returns to free tuning", async t => {
  const { doc, id, calibration, replies } = await openStudio(t, "plugin");
  change(doc.querySelector('[aria-label="String 3 target in Hz"]'), "187");
  id("calStartBtn").click();
  await settle();
  const liveTuner = { valid: true, frequencyHz: 185 };
  calibration({ ...replies.startCalibration, liveTuner, captureHint: "Mute all strings during the noise check." });
  assert.equal(id("calRejectionText").textContent, "Mute all strings during the noise check.");
  assert.equal(id("calCentsHero").textContent, "—");
  const open = { ...replies.startCalibration, phase: "open_pluck", activeStringNumber: 3, liveTuner };
  calibration(open);
  assert.equal(id("calTargetTitle").textContent, "String 3 · F#3");
  assert.equal(id("calTargetHz").textContent, "187.00 Hz");
  assert.equal(id("calCentsHero").textContent, "-18.6¢");
  const captureHint = "Mute the strings, then pluck again.";
  calibration({ ...open, captureHint });
  assert.equal(id("calRejectionText").textContent, captureHint);
  assert.equal(id("calRejectionLine").hidden, false);
  calibration({ ...open, captureHint, lastRejectionReason: "too_quiet", statusMessage: "Too quiet. Pluck harder." });
  assert.equal(id("calRejectionText").textContent, captureHint);
  calibration({ ...open, lastRejectionReason: "too_quiet", statusMessage: "Too quiet. Pluck harder." });
  assert.equal(id("calRejectionText").textContent, "Too quiet. Pluck harder.");
  calibration({ ...open, phase: "fret12_pluck", liveTuner: { valid: true, frequencyHz: 374 } });
  assert.equal(id("calRejectionLine").hidden, true);
  assert.equal(id("calCentsHero").textContent, "0.0¢");
  assert.equal(id("calTargetHz").textContent, "374.00 Hz");
  calibration({ ...open, phase: "idle", active: false, liveTuner: { ...liveTuner, centsOffset: -18.6 } });
  assert.equal(id("calTargetTitle").textContent, "F#3");
  assert.equal(id("calCentsHero").textContent, "0.0¢");
});

test("a seven-string session uses native tuner and profile data", async t => {
  const { doc, id, calls, replies, calibration } = await openStudio(t, "standalone");
  assert.equal(doc.documentElement.dataset.theme, "royal-purple");
  doc.querySelector('[data-workspace="calibrate"]').click();
  id("calStringCountGroup").querySelectorAll("button")[1].click();
  const target = doc.querySelector('[aria-label="String 6 target in Hz"]');
  target.value = "82.125";
  target.dispatchEvent(new doc.defaultView.Event("change"));
  id("calFret12Toggle").click();
  id("calStartBtn").click();
  await settle();
  const start = calls.findIndex(call => call.name === "startCalibration");
  assert.ok(start > 0);
  assert.equal(calls[start - 1].name, "configureCalibration");
  const [config] = calls[start - 1].params;
  assert.equal(config.stringCount, 7);
  assert.equal(config.enableFret12Pass, true);
  assert.equal(config.strings.length, 7);
  assert.equal(config.strings.find(s => s.stringNumber === 6).targetHz, 82.125);
  assert.ok(Math.abs(config.strings.find(s => s.stringNumber === 7).targetHz - 61.7354) < 0.001);
  assert.equal(id("calCancelBtn").hidden, false);

  const { profile } = replies.startCalibration;
  calibration({
    phase: "open_pluck", active: true, activeStringNumber: 7, profile,
    plucksCompletedForString: 1, plucksRequiredForString: 2,
    liveTuner: { valid: true, frequencyHz: 61.74, centsOffset: 0.12, clarity: 0.99 }
  });
  assert.match(id("calMeasuredHz").textContent, /61\.74/);
  assert.match(id("calPromptText").textContent, /2 of 2/);
  assert.equal(id("calDirLock").classList.contains("is-good-lit"), true);
  assert.equal(target, doc.querySelector('[aria-label="String 6 target in Hz"]'));
  assert.equal(target.disabled, true);
  calibration({
    phase: "fret12_pluck", active: true, activeStringNumber: 7, profile,
    plucksCompletedForString: 0, plucksRequiredForString: 2, captureProgress: 0.5,
    liveTuner: { valid: false }, lastRejectionReason: "clipping", statusMessage: "Reduce input gain."
  });
  assert.match(id("calPromptText").textContent, /Fret string 7 at the 12th fret/);
  assert.match(id("calTargetTitle").textContent, /B2/);
  assert.match(id("calTargetHz").textContent, /123\.47/);
  assert.equal(id("calCaptureProgress").style.width, "50%");
  assert.equal(id("calRejectionText").textContent, "Reduce input gain.");
  assert.equal(id("calSaveProfileBtn").disabled, true);
  calibration({
    phase: "completed", active: false, activeStringNumber: 1,
    profile: { ...profile, fullyCalibrated: true,
      strings: profile.strings.map(s => ({ ...s, f0Hz: s.targetHz + 0.05, calibrated: true, fletcherB0: 0.0001 })) }
  });
  assert.equal(doc.querySelector('[aria-label="String 6 target in Hz"]').value, "82.125");
  assert.match(id("calLockCountBadge").textContent, /7\s*\/\s*7/);
  assert.equal(id("calSaveProfileBtn").disabled, false);
});

test("standalone selects the native input channel", async t => {
  const { id } = await openStudio(t, "standalone");
  id("ioPopoverTrigger").click();
  await settle();
  assert.equal(id("ioInputChannelSelect").value, "1");
  assert.equal(id("ioInputChannelSelect").selectedOptions[0].textContent.includes("Right"), true);
});

test("the DAW controls audio configuration in plugin mode", async t => {
  const { id } = await openStudio(t, "plugin");
  id("ioPopoverTrigger").click();
  await settle();
  assert.equal(id("inputChannelTag").textContent, "Track input");
  assert.equal(id("ioStandaloneForm").hidden, true);
  assert.equal(id("ioDawReadonlyPanel").hidden, false);
});

function change(control, value) {
  control.value = value;
  control.dispatchEvent(new control.ownerDocument.defaultView.Event("change"));
}

test("quiet, active and disconnected inputs have distinct states and only reported drop counts", async t => {
  const { id, telemetry, state } = await openStudio(t, "standalone");
  assert.equal(id("tapALockLabel").textContent, "Listening");
  assert.equal(id("tapAIntegrityVal"), null);
  state({ inputChannelIndex: 1, inputChannelName: "", channelLabel: "CH 2 · HI-Z" });
  assert.equal(id("inputChannelTag").textContent, "CH 2");
  assert.doesNotMatch(id("inputChannelTag").title, /HI-Z/);
  assert.equal(id("tapADropsVal").hidden, true);
  telemetry({ rmsDb: -15, peakDb: -10, tapADropped: 0, inputChannelActive: true });
  assert.equal(id("tapALockLabel").textContent, "Dry DI active");
  assert.equal(id("tapAJewel").classList.contains("is-di-lit"), true);
  assert.match(id("tapADropsVal").textContent, /Dropped samples · 0/);
  telemetry({ inputChannelActive: false, tapADropped: 5 });
  assert.equal(id("tapALockLabel").textContent, "No input");
  assert.equal(id("tapADropsVal").hidden, true);
  assert.equal(id("tapAJewel").classList.contains("is-di-lit"), false);
  assert.equal(id("calStartBtn").disabled, true);
  state({ deviceOpen: false });
  assert.equal(id("inputChannelTag").title, "");
  assert.equal(id("tapBMonitorBtn").disabled, true);
});

test("buffer duration is separate from reported round trip and input changes use the native response", async t => {
  const { id, calls, replies, state } = await openStudio(t, "standalone");
  id("ioPopoverTrigger").click();
  await settle();
  assert.match(id("ioPopoverRtl").textContent, /2\.67 ms per buffer/);
  state({ latencyMs: 7.8 });
  assert.match(id("ioPopoverRtl").textContent, /7\.8 ms est\. round trip/);
  change(id("ioInputChannelSelect"), "0");
  id("ioSampleRateGroup").querySelector('[value="44100"]').click();
  id("ioBufferSizeGroup").querySelector('[value="64"]').click();
  assert.equal(id("ioBufferLatencyMeta").textContent, "1.45 ms per buffer");
  replies.setAudioConfig = { ok: false, error: "Device busy" };
  id("ioApplyBtn").click();
  await settle();
  assert.equal(id("ioErrorText").textContent, "Device busy");
  assert.equal(id("audioIoPopover").hidden, false);
  const [config] = calls.at(-1).params;
  assert.deepEqual({ ...config }, { deviceType: "WASAPI", inputDevice: "Guitar", outputDevice: "Monitors",
    inputChannelIndex: 0, sampleRate: 44100, bufferSize: 64 });
  replies.setAudioConfig = { ok: true, state: { sampleRate: 44100, bufferSize: 64, channelLabel: "CH 1 · Left" } };
  id("ioApplyBtn").click();
  await settle();
  assert.match(id("ioTelemetryText").textContent, /44\.1 kHz · 64 samples/);
  assert.equal(id("inputChannelTag").textContent, "CH 1 · Left");
  assert.equal(id("audioIoPopover").hidden, true);
});

test("Low latency stages a supported buffer for the chosen rate and waits for Apply", async t => {
  const { id, calls, replies, state } = await openStudio(t, "standalone");
  const devices = replies.getAudioDevices;
  devices.sampleRates.push(96000, 192000);
  devices.bufferSizes = [128, 64, 16, 32];
  state({ latencyMs: 7.8 });
  id("ioPopoverTrigger").click();
  await settle();
  const preset = id("ioLowLatencyBtn");
  for (const [rate, expected] of [[192000, 128], [96000, 64], [44100, 32], [48000, 32]]) {
    id("ioSampleRateGroup").querySelector('[value="' + rate + '"]').click();
    preset.click();
    const selected = id("ioBufferSizeGroup").querySelector('[aria-checked="true"]');
    assert.equal(Number(selected.value), expected);
    assert.equal(selected.ownerDocument.activeElement, selected);
  }
  assert.match(id("ioHint").textContent, /crackles/);
  assert.equal(id("ioBufferLatencyMeta").textContent, "0.67 ms per buffer");
  assert.equal(id("ioPopoverRtl").textContent, "7.8 ms est. round trip");
  assert.match(id("ioPopoverRtl").title, /monitor effects/);
  assert.equal(calls.some(c => c.name === "setAudioConfig"), false);
  replies.setAudioConfig = { ok: true, state: { sampleRate: 48000, bufferSize: 32 } };
  id("ioApplyBtn").click();
  await settle();
  const [config] = calls.find(c => c.name === "setAudioConfig").params;
  assert.deepEqual({ ...config }, { deviceType: "WASAPI", inputDevice: "Guitar", outputDevice: "Monitors",
    inputChannelIndex: 1, sampleRate: 48000, bufferSize: 32 });
});

test("Low latency respects the device minimum, offline state and unapplied output changes", async t => {
  const { id, calls, replies, state } = await openStudio(t, "standalone");
  replies.getAudioDevices.outputDevices.push("Speakers");
  id("ioPopoverTrigger").click();
  await settle();
  const preset = id("ioLowLatencyBtn");
  preset.click();
  assert.equal(id("ioBufferSizeGroup").querySelector('[aria-checked="true"]').value, "64");
  change(id("ioOutputDeviceSelect"), "Speakers");
  assert.equal(preset.disabled, true);
  assert.match(id("ioHint").textContent, /Apply the device/);
  change(id("ioOutputDeviceSelect"), "Monitors");
  assert.equal(preset.disabled, false);
  state({ deviceOpen: false });
  assert.equal(preset.disabled, true);
  assert.equal(calls.some(c => c.name === "setAudioConfig"), false);
});

test("the plug-in only configures the analysis channel and shows reported plug-in delay", async t => {
  const { id, state, calls, replies } = await openStudio(t, "plugin");
  id("ioPopoverTrigger").click();
  await settle();
  assert.equal(id("ioPluginDelay").textContent, "—");
  state({ latencyMs: 0 });
  assert.equal(id("ioPluginDelay").textContent, "0 samples");
  change(id("ioDawChannelSelect"), "0");
  replies.setAudioConfig = { ok: true, managedByHost: true, state: { channelLabel: "DAW IN 1" } };
  id("ioDawApplyBtn").click();
  await settle();
  assert.equal(calls.at(-1).name, "setAudioConfig");
  assert.deepEqual({ ...calls.at(-1).params[0] }, { inputChannelIndex: 0 });
  assert.equal(id("inputChannelTag").textContent, "DAW IN 1");
});

test("the start shortcut respects editing, popovers, repeats and an active session", async t => {
  const { doc, id, calls } = await openStudio(t, "standalone");
  const start = (el, repeat = false) => el.dispatchEvent(new doc.defaultView.KeyboardEvent("keydown",
    { key: "Enter", bubbles: true, ctrlKey: true, repeat }));
  start(id("calInstrumentNameInput"));
  start(doc.body, true);
  id("ioPopoverTrigger").click();
  start(doc.body);
  id("ioPopoverCloseBtn").click();
  id("tab-record").click();
  start(doc.body);
  id("checkInputBtn").click();
  assert.equal(id("workspace-signal").hidden, false);
  id("tab-calibrate").click();
  assert.equal(calls.some(c => c.name === "configureCalibration"), false);
  start(doc.body);
  await settle();
  start(doc.body);
  assert.equal(calls.filter(c => c.name === "startCalibration").length, 1);
});

test("loaded profiles retain exact targets, measured partials, names and native IDs across draft edits", async t => {
  const { doc, id, calls, replies, calibration } = await openStudio(t, "standalone");
  const savedProfiles = [{ profileId: "native-2", name: "Guitar", stringCount: 6, pickupPositionLabel: "Neck" }];
  const snapshot = { phase: "completed", active: false, activeStringNumber: 6, activeProfileId: "native-2",
    noiseFloorProgress: 1, enableFret12Pass: true, plucksPerString: 3, savedProfiles,
    profile: { instrumentName: "Guitar", stringCount: 6, tuningPresetId: "e-standard", fullyCalibrated: true,
      referenceA4Hz: 442, scaleLengthMm: 647.7, pickupPositionLabel: "Neck", noiseFloorDbfs: -79, mainsHumHz: 50,
      strings: [40, 45, 50, 55, 59, 64].map((midiNote, i) => ({ stringIndex: 6 - i, midiNote, calibrated: true,
        targetHz: i === 0 ? 82.125 : 442 * 2 ** ((midiNote - 69) / 12), f0Hz: 82.15 + i, fletcherB0: 0.00008,
        partials: [{ n: 1, amplitudeRelDb: -2, centsStretch: 0.1 }] })) } };
  replies.getCalibrationState = snapshot;
  calibration(snapshot);
  assert.equal(id("calSavedProfileSelect").value, "native-2");
  calibration({ ...snapshot, liveTuner: { valid: true, frequencyHz: 442 } });
  assert.equal(id("calTargetTitle").textContent, "A4");
  assert.equal(id("calTargetHz").textContent, "A4 442.0 Hz");
  assert.equal(id("calCentsHero").textContent, "0.0¢");
  assert.equal(id("calSavedProfileSelect").value, "native-2");
  assert.equal(id("calReadoutF0").textContent, "82.15 Hz");
  assert.equal(doc.defaultView.ChoralimUI.getState().calibration.strings[6].partials[0].amplitudeDb, -2);
  assert.equal(id("calMainsHumVal").textContent, "50 Hz");
  assert.equal(id("calFret12Toggle").getAttribute("aria-checked"), "true");
  change(id("calPickupSelect"), "Bridge");
  change(id("calPresetSelect"), "drop-d");
  calibration({ ...snapshot, liveTuner: { valid: false } });
  assert.equal(id("calPresetSelect").value, "drop-d");
  assert.equal(id("calSaveProfileBtn").disabled, true);
  assert.equal(id("calDiscardBtn").hidden, false);
  id("calDiscardBtn").click();
  await settle();
  assert.equal(id("calSavedProfileSelect").value, "native-2");
  assert.equal(doc.querySelector('[aria-label="String 6 target in Hz"]').value, "82.125");
  assert.equal(calls.some(c => c.name === "configureCalibration"), false);
  replies.saveCalibrationProfile = { ok: true, profileId: "native-3", calibration: { ...snapshot },
    savedProfiles: [...savedProfiles, { ...savedProfiles[0], profileId: "native-3" }] };
  id("calSaveProfileBtn").click();
  await settle();
  assert.equal(id("calSavedProfileSelect").value, "native-3");
  replies.loadCalibrationProfile = { ok: false, error: "Profile missing" };
  change(id("calSavedProfileSelect"), "native-2");
  await settle();
  assert.equal(id("calSavedProfileSelect").value, "native-3");
  assert.equal(id("calSaveFeedback").textContent, "Profile missing");
  replies.loadCalibrationProfile = { ok: true, profileId: "native-2", calibration: snapshot, savedProfiles };
  change(id("calSavedProfileSelect"), "native-2");
  await settle();
  assert.equal(id("calSavedProfileSelect").value, "native-2");
  assert.equal(id("calInstrumentNameInput").value, "Guitar");
  assert.equal(id("calSaveFeedback").classList.contains("is-clip"), false);
});

test("browser examples never claim live audio", async t => {
  const { id, doc } = await openStudio(t, "preview");
  assert.equal(id("tapALockLabel").textContent, "No input");
  assert.equal(id("calMeasuredHz").hidden, true);
  id("calStartBtn").click();
  assert.match(id("calPromptText").textContent, /Simulate pluck/);
  id("calPreviewPluckBtn").click();
  await new Promise(resolve => doc.defaultView.requestAnimationFrame(resolve));
  assert.match(id("calMeasuredHz").textContent, /Example/);
  assert.doesNotMatch(id("calMeasuredHz").textContent, /LIVE/);
  assert.equal(id("tapADropsVal").hidden, true);
});

test("note choices follow the tracker range and exact endpoint targets survive an A4 change", async t => {
  const { doc, id, calls } = await openStudio(t, "standalone");
  const hz = n => doc.querySelector('[aria-label="String ' + n + ' target in Hz"]');
  const note = doc.querySelector('[aria-label="String 6 target note"]');
  const checkNotes = a4 => {
    for (const option of note.options) {
      if (option.disabled) continue;
      const frequency = a4 * 2 ** ((Number(option.value) - 69) / 12);
      assert.ok(frequency >= 20 && frequency <= 1400);
    }
  };
  checkNotes(440);
  change(hz(6), "20");
  change(hz(1), "1400");
  change(hz(1), "1400.1");
  assert.match(id("calRejectionText").textContent, /20 to 1400/);
  id("calA4Control").dispatchEvent(new doc.defaultView.KeyboardEvent("keydown", { key: "ArrowUp" }));
  checkNotes(440.5);
  assert.equal(hz(1).value, "1400");
  assert.equal(hz(6).value, "20");
  assert.equal(calls.some(c => c.name === "configureCalibration"), false);
  id("calStartBtn").click();
  await settle();
  const [config] = calls.find(c => c.name === "configureCalibration").params;
  assert.equal(config.referenceA4Hz, 440.5);
  assert.equal(config.strings[0].targetHz, 1400);
  assert.equal(config.strings[5].targetHz, 20);
});

test("guided capture keeps the last trace on its string and clears live readings when the worker stops", async t => {
  const { id, calls, replies, calibration, state, telemetry } = await openStudio(t, "standalone");
  id("calStartBtn").click();
  await settle();
  const open = { ...replies.startCalibration, phase: "open_pluck", noiseFloorProgress: 1 };
  replies.skipNoiseFloor = open;
  id("calSkipNoiseBtn").click();
  await settle();
  assert.equal(calls.at(-1).name, "skipNoiseFloor");
  calibration({ ...open, activeStringNumber: 5, lastPartialsStringNumber: 6,
    lastPartials: [{ n: 1, amplitudeRelDb: -2, centsStretch: 0.15 }],
    liveTuner: { valid: true, frequencyHz: 110, centsOffset: 0 } });
  assert.match(id("calTargetTitle").textContent, /String 5/);
  assert.match(id("calTraceStringTag").textContent, /STR 6/);
  assert.match(id("calMeasuredHz").textContent, /110\.00/);
  telemetry({ peakDb: -3, rmsDb: -8, tapADropped: 2 });
  state({ analysisWorkerRunning: false });
  assert.equal(id("calMeasuredHz").hidden, true);
  assert.match(id("calPromptText").textContent, /Pitch analysis stopped/);
  assert.equal(id("tapALockLabel").textContent, "No input");
  state({ analysisWorkerRunning: true, deviceOpen: false });
  assert.match(id("calPromptText").textContent, /cancel calibration to change Audio I\/O/);
  state({ deviceOpen: true });
  assert.equal(id("tapALockLabel").textContent, "Listening");
  assert.equal(id("tapADropsVal").hidden, true);
  replies.selectCalibrationString = { ...open, activeStringNumber: 3 };
  id("calStringRailList").querySelector('[data-string="3"]').click();
  await settle();
  assert.equal(calls.at(-1).name, "selectCalibrationString");
  assert.equal(calls.at(-1).params[0], 3);
  assert.match(id("calTargetTitle").textContent, /String 3/);
  replies.retryCalibrationString = replies.selectCalibrationString;
  id("calRetryStringBtn").click();
  await settle();
  assert.equal(calls.at(-1).name, "retryCalibrationString");
  replies.cancelCalibration = { ...open, phase: "idle", active: false };
  id("calCancelBtn").click();
  await settle();
  assert.equal(calls.at(-1).name, "cancelCalibration");
  assert.equal(id("calStartBtn").hidden, false);
  assert.equal(calls.filter(c => c.name === "configureCalibration").length, 1);
});

test("standalone queries driver devices before applying and then reads the new device capabilities", async t => {
  const { id, calls, replies } = await openStudio(t, "standalone");
  replies.getAudioDevices.deviceTypes.push("ASIO");
  id("ioPopoverTrigger").click();
  await settle();
  const alternate = { ...replies.getAudioDevices, queriedDeviceType: "ASIO",
    inputDevices: ["USB Interface"], outputDevices: ["USB Interface"] };
  replies.getAudioDevices = alternate;
  change(id("ioDriverSelect"), "ASIO");
  await settle();
  assert.equal(calls.at(-1).name, "getAudioDevices");
  assert.equal(calls.at(-1).params[0], "ASIO");
  assert.equal(id("ioInputDeviceSelect").value, "USB Interface");
  assert.equal(id("ioInputChannelSelect").disabled, true);
  assert.equal(calls.some(c => c.name === "setAudioConfig"), false);
  replies.setAudioConfig = { ok: true, state: { deviceName: "USB Interface", deviceType: "ASIO" } };
  replies.getAudioDevices = { ...alternate, currentDeviceType: "ASIO",
    currentInputDevice: "USB Interface", currentOutputDevice: "USB Interface",
    inputChannels: ["Guitar DI"], currentInputChannel: 0, bufferSizes: [32, 64], currentBufferSize: 32 };
  id("ioApplyBtn").click();
  await settle();
  const [config] = calls.find(c => c.name === "setAudioConfig").params;
  assert.deepEqual({ ...config }, { deviceType: "ASIO", inputDevice: "USB Interface",
    outputDevice: "USB Interface", inputChannelIndex: 0, sampleRate: 0, bufferSize: 0 });
  assert.equal(calls.at(-1).name, "getAudioDevices");
  assert.equal(calls.at(-1).params.length, 0);
  assert.equal(id("ioInputChannelSelect").disabled, false);
  assert.match(id("ioInputChannelSelect").selectedOptions[0].textContent, /Guitar DI/);
  assert.ok(id("ioBufferSizeGroup").querySelector('[value="32"]'));
});

test("preview saves keep pickups and custom targets distinct and report denied storage", async t => {
  const { doc, id, finishPluck } = await openStudio(t, "preview", true);
  const { Event, Storage, localStorage } = doc.defaultView;
  const name = id("calInstrumentNameInput");
  const save = id("calSaveProfileBtn");
  const picker = id("calSavedProfileSelect");
  const runExample = () => {
    id("calStartBtn").click();
    for (let i = 0; i < 12; i++) {
      id("calPreviewPluckBtn").click();
      finishPluck();
    }
    assert.equal(id("calPromptText").textContent, "Example complete.");
    assert.equal(id("tab-calibrate").title, "Calibration preview · 6 of 6 strings");
    assert.equal(save.textContent, "Save example");
    save.click();
    return picker.value;
  };

  name.value = "Tele";
  name.dispatchEvent(new Event("input"));
  change(id("calPresetSelect"), "drop-d");
  change(id("calPickupSelect"), "Neck");
  const neck = runExample();
  assert.ok(neck);
  assert.equal(picker.selectedOptions[0].textContent, "Tele · Neck · Drop D");
  assert.equal(id("calSaveFeedback").textContent, "Example saved in this browser.");
  change(id("calPickupSelect"), "Bridge");
  const bridge = runExample();
  assert.notEqual(bridge, neck);
  assert.equal(picker.selectedOptions[0].textContent, "Tele · Bridge · Drop D");
  change(doc.querySelector('[aria-label="String 6 target in Hz"]'), "73.32");
  const custom = runExample();
  assert.notEqual(custom, bridge);
  assert.match(picker.selectedOptions[0].textContent, /73\.32 Hz A D G B E/);
  change(picker, neck);
  assert.equal(id("calPickupSelect").value, "Neck");
  assert.equal(id("calSaveFeedback").textContent, "Example loaded · Tele");
  assert.equal(save.textContent, "Replace example");
  save.click();
  assert.equal(picker.value, neck);
  assert.equal(picker.options.length, 4);
  assert.equal(JSON.parse(localStorage.getItem("choralim.preview.profiles")).length, 3);

  Storage.prototype.setItem = () => { throw new Error("Storage disabled"); };
  name.value = "Temporary";
  name.dispatchEvent(new Event("input"));
  save.click();
  assert.equal(id("calSaveFeedback").textContent, "Storage unavailable. This example lasts until you reload.");
  assert.equal(id("calSaveFeedback").classList.contains("is-good"), false);
  assert.equal(JSON.parse(localStorage.getItem("choralim.preview.profiles")).length, 3);
  assert.equal(picker.options.length, 5);
});

function takeState(overrides = {}) {
  return {
    phase: "empty", revision: 0, playing: false, durationSec: 0, positionSec: 0, singleString: 0,
    error: "", canUndo: false, canRedo: false, strings: [], notes: [], waveform: [], ascii: "",
    ...overrides
  };
}

function readyTake(overrides = {}) {
  return takeState({
    phase: "ready", revision: 4, durationSec: 3.5, waveform: [0.05, 0.8, 0.1],
    strings: [33, 40, 45, 50, 55, 59, 64].map((midiNote, i) => ({ midiNote, stringNumber: 7 - i })),
    notes: [
      { id: 7, onsetSec: 0.3, offsetSec: 0.7, stringNumber: 2, fret: 5, confidence: 0.85, edited: false,
        alternatives: [{ stringNumber: 3, fret: 9, confidence: 0.1 }] },
      { id: 9, onsetSec: 1.3, offsetSec: 1.6, stringNumber: 3, fret: 9, confidence: 0.84, edited: false,
        alternatives: [{ stringNumber: 1, fret: 0, confidence: 0.12 }] },
      { id: 10, onsetSec: 1.3, offsetSec: 1.6, stringNumber: 2, fret: 6, confidence: 0.15, edited: true,
        alternatives: [] }
    ],
    ascii: "1|-------|\n2|-5--6--|\n3|----9--|\n", ...overrides
  });
}

test("Live capture aligns completed dry peaks to the tracking ruler and clears them between takes", async t => {
  const { id, takeEvent } = await openStudio(t, "standalone", false, takeState({ maxDurationSec: 300 }));
  id("tab-record").click();
  assert.equal(id("takeRecord").closest(".take-controls"), id("takePlay").parentElement);
  const envelope = () => id("takeEnvelope").getAttribute("d");
  const peaks = [0, 0.25, 1, 0.25, 0, 0];
  takeEvent({ phase: "recording", revision: 1, durationSec: 0.3, livePeaks: peaks });
  const attack = "M1,38.25H2V61.75H1zM2,3.00H3V97.00H2zM3,38.25H4V61.75H3z";
  assert.equal(envelope(), attack);
  takeEvent({ revision: 1, durationSec: 0.34 });
  assert.equal(envelope(), attack);
  takeEvent({ revision: 1, durationSec: 0.45, livePeaks: [...peaks, 0, 0.5, 0] });
  assert.equal(envelope(), attack + "M7,26.50H8V73.50H7z");
  takeEvent({ revision: 1, durationSec: 45, livePeaks: Array(900).fill(0.5) });
  assert.equal(id("takeHead").style.left, "30%");
  assert.equal(envelope().match(/M/g).length, 300);
  takeEvent({ revision: 1, durationSec: 300, livePeaks: Array(6000).fill(0.5) });
  assert.equal(envelope().match(/M/g).length, 1000);
  assert.match(envelope(), /H1000V73.50H999z$/);
  takeEvent(readyTake({ revision: 2, waveform: [0.5] }));
  assert.equal(envelope(), "M0,26.5h1000v47H0z");
  takeEvent(takeState({ revision: 3 }));
  takeEvent({ phase: "recording", revision: 4, durationSec: 0.3 });
  assert.equal(envelope(), "");
  takeEvent({ revision: 4, durationSec: 0.5, livePeaks: Array(10).fill(0) });
  assert.equal(envelope(), "");
});

test("Record can switch the monitor during a take without stopping capture", async t => {
  const { id, calls, takeEvent } = await openStudio(t, "standalone", false,
    { phase: "empty", revision: 1, durationSec: 0, notes: [], strings: [], waveform: [] });
  id("tab-record").click();
  takeEvent({ phase: "recording", revision: 2, durationSec: 2.3, positionSec: 2.3 });
  const button = id("takeMonitor");
  assert.equal(button.hidden, false);
  assert.equal(button.getAttribute("aria-pressed"), "false");
  const start = calls.length;
  button.click();
  assert.equal(id("tapBMonitorBtn").getAttribute("aria-pressed"), "true");
  assert.equal(button.getAttribute("aria-pressed"), "true");
  button.click();
  assert.equal(id("tapBMonitorBtn").getAttribute("aria-pressed"), "false");
  assert.deepEqual(calls.slice(start).filter(c => c.name === "setMonitorEnabled").map(c => c.params[0]),
    [true, false]);
  assert.equal(calls.slice(start).some(c => c.name === "takeCommand"), false);
});

function keyDown(element, key, modifiers = {}) {
  element.dispatchEvent(new element.ownerDocument.defaultView.KeyboardEvent("keydown",
    { key, bubbles: true, cancelable: true, ...modifiers }));
}

function lastRequest(calls) {
  return JSON.parse(JSON.stringify(calls.filter(c => c.name === "takeCommand").at(-1).params[0]));
}

// jsdom doesn't lay out the fixed gutter or the timeline. Model a 1000px
// usable window so pointer coordinates can be compared with host seconds.
function timelineFixture({ id, doc }) {
  const scroll = id("scoreScroll");
  const track = id("scoreTrack");
  Object.defineProperty(scroll, "clientWidth", { value: 1094 });
  Object.defineProperty(id("timelineGutter"), "offsetWidth", { value: 58 });
  scroll.getBoundingClientRect = () => ({ left: 0, right: 1094 });
  track.getBoundingClientRect = () => ({ left: 76 - scroll.scrollLeft });
  const pointer = (type, x, options = {}) => track.dispatchEvent(new doc.defaultView.MouseEvent(type,
    { clientX: x + 76, bubbles: true, cancelable: true, ...options }));
  const wheel = (x, deltaY, options = {}) => track.dispatchEvent(new doc.defaultView.WheelEvent("wheel",
    { clientX: x + 76, deltaY, bubbles: true, cancelable: true, ...options }));
  id("tab-record").click();
  return { scroll, track, pointer, wheel };
}

test("one pointer-anchored viewport follows playback across Record and Tab, with manual pan and fit", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, splits: [] }));
  const { id, doc, takeEvent } = studio;
  const { scroll, track, wheel } = timelineFixture(studio);
  assert.equal(track.style.width, "1000px");
  assert.equal(wheel(350, -200), false);
  const width = parseFloat(track.style.width);
  assert.ok(width > 1000);
  assert.ok(Math.abs((scroll.scrollLeft + 350) / width - 0.35) < 0.001);
  const offset = scroll.scrollLeft;
  id("tab-tablature").click();
  assert.equal(scroll.scrollLeft, offset);
  assert.ok(track.contains(id("scoreNotes")) && track.contains(id("takeEnvelope")));
  takeEvent({ revision: 4, playing: true, positionSec: 9.7 });
  assert.ok(scroll.scrollLeft > offset);
  assert.equal(id("takeHead").style.left, "97%");
  assert.equal(id("scoreHead").style.left, "97%");
  wheel(400, -180, { shiftKey: true });
  assert.equal(id("takeFollow").getAttribute("aria-pressed"), "false");
  const panned = scroll.scrollLeft;
  takeEvent({ revision: 4, playing: true, positionSec: 0.5 });
  assert.equal(scroll.scrollLeft, panned);
  id("tab-record").click();
  id("takeFollow").click();
  assert.equal(scroll.scrollLeft, 0);
  takeEvent({ revision: 4, playing: true, positionSec: 9.8 });
  assert.ok(scroll.scrollLeft > 0);
  keyDown(doc.body, "f");
  assert.equal(track.style.width, "1000px");
  assert.equal(scroll.scrollLeft, 0);
  keyDown(doc.body, "+", { shiftKey: true });
  assert.equal(track.style.width, "1500px");
  keyDown(doc.body, "-");
  assert.equal(track.style.width, "1000px");
});

test("zoom and play from a range keep the original selection intact", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, splits: [] }));
  const { id, calls, doc, replies } = studio;
  const { scroll, track, pointer } = timelineFixture(studio);
  assert.ok(id("clipCut").hidden && id("zoomRange").hidden && id("takeReplay").hidden);
  pointer("pointerdown", 650);
  pointer("pointermove", 450);
  pointer("pointerup", 450);
  assert.equal(id("clipCut").hidden, false);
  assert.equal(id("replayLabel").textContent, "From range");
  keyDown(doc.body, "z");
  const width = parseInt(track.style.width);
  assert.ok(width > 4000 && width < 4300);
  assert.ok(Math.abs(width * .55 - scroll.scrollLeft - 500) < 1);
  replies.takeCommand = { phase: "ready", revision: 5, positionSec: 4.5 };
  keyDown(doc.body, " ", { shiftKey: true });
  await settle();
  const commands = calls.filter(call => call.name === "takeCommand").map(call => call.params[0]);
  assert.deepEqual(JSON.parse(JSON.stringify(commands)), [{ action: "seek", seconds: 4.5 }, { action: "play" }]);
  assert.equal(id("clipRange").hidden, false);
  keyDown(doc.body, "Escape");
  assert.ok(id("takeReplay").hidden);
});

test("note navigation and replay preserve edits, playback ownership and keyboard focus", async t => {
  const { id, doc, calls, replies, takeEvent } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const notes = [...id("scoreNotes").querySelectorAll("button")];
  assert.equal(id("noteIndex").textContent, "1 / 3");
  assert.ok(id("prevNote").disabled);
  replies.takeCommand = { phase: "ready", revision: 5, positionSec: 1.3 };
  id("nextNote").click();
  await settle();
  assert.equal(doc.activeElement, notes[1]);
  assert.equal(id("noteIndex").textContent, "2 / 3");
  replies.takeCommand = { phase: "ready", revision: 6, playing: true, positionSec: 1.2 };
  id("takeReplay").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 1.2 });
  takeEvent({ revision: 6, playing: true, positionSec: 1.34 });
  assert.deepEqual(notes.map(note => note.classList.contains("sounding")), [false, true, true]);
  takeEvent({ revision: 6, playing: true, positionSec: 0.32 });
  assert.deepEqual(notes.map(note => note.classList.contains("sounding")), [true, false, false]);
  takeEvent({ revision: 6, playing: false });
  assert.equal(id("scoreNotes").querySelector(".sounding"), null);
  assert.equal(doc.activeElement, notes[1]);
  replies.takeCommand = { phase: "ready", revision: 7, error: "Seek failed" };
  keyDown(notes[1], " ", { shiftKey: true });
  await settle();
  assert.equal(lastRequest(calls).action, "seek");
  assert.equal(id("takeError").textContent, "Seek failed");
  keyDown(notes[1], "ArrowUp", { shiftKey: true });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 9, stringNumber: 3, fret: 10 });
});

test("shortcut reference reflects native clip support and keeps edits out of dialogs", async t => {
  const { id, doc, calls } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  keyDown(id("tabFret"), "?", { shiftKey: true });
  assert.equal(id("shortcutDialog").open, false);
  keyDown(doc.body, "?", { shiftKey: true });
  assert.ok(id("shortcutDialog").open);
  assert.ok(id("clipKeys").hidden);
  const before = calls.length;
  keyDown(doc.body, "Delete");
  keyDown(doc.body, " ", { shiftKey: true });
  keyDown(doc.body, "ArrowUp", { shiftKey: true });
  assert.equal(calls.length, before);
  id("closeKeys").click();
  assert.equal(id("shortcutDialog").open, false);
});

test("wheel zoom away from playback keeps the pointer anchor and skips offscreen note focus", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, splits: [] }));
  const { id, doc, takeEvent } = studio;
  const { scroll, track, wheel } = timelineFixture(studio);
  takeEvent({ revision: 4, playing: true, positionSec: 0.5 });
  wheel(900, -300);
  const offset = scroll.scrollLeft;
  assert.ok(offset > 1000);
  assert.equal(id("takeFollow").getAttribute("aria-pressed"), "false");
  takeEvent({ revision: 4, playing: true, positionSec: 0.6 });
  assert.equal(scroll.scrollLeft, offset);
  id("takeOpen").click();
  assert.equal(doc.activeElement, track);
  assert.equal(scroll.scrollLeft, offset);
});

test("range edits use ordered native seconds, preserve selection on copy and use the original move destination", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({
    durationSec: 10, positionSec: 1, splits: [2, 6], clipboardSeconds: 0
  }));
  const { id, doc, replies, calls } = studio;
  const { pointer } = timelineFixture(studio);
  assert.equal(id("clipMarkers").children.length, 2);
  assert.equal(id("clipPaste").disabled, true);
  assert.equal(id("clipCut").disabled, true);
  let revision = 4;
  const expect = async (run, expected, result = {}) => {
    replies.takeCommand = { phase: "ready", revision: ++revision, ...result };
    const count = calls.length;
    run();
    await settle();
    assert.ok(calls.length > count);
    assert.deepEqual(lastRequest(calls), expected);
  };
  await expect(() => keyDown(doc.body, "s"), { action: "split", seconds: 1 }, { splits: [1, 2, 6], canUndo: true });
  assert.equal(id("clipMarkers").children.length, 3);
  pointer("pointerdown", 600);
  pointer("pointermove", 200);
  pointer("pointerup", 200);
  const bounds = { startSec: 2, endSec: 6 };
  assert.equal(id("clipRange").style.left, "20%");
  assert.equal(id("clipRange").style.width, "40%");
  await expect(() => keyDown(doc.body, "c", { ctrlKey: true }), { action: "copy", ...bounds }, { clipboardSeconds: 4 });
  assert.equal(id("clipRange").hidden, false);
  id("tab-tablature").click();
  id("clipMove").click();
  await expect(() => { pointer("pointerdown", 900); pointer("pointerup", 900); }, { action: "move", ...bounds, seconds: 9 });
  assert.equal(id("clipRange").hidden, true);
  await expect(() => keyDown(doc.body, "v", { metaKey: true }), { action: "paste", seconds: 1 });
  for (const [button, action] of [["clipCut", "cut"], ["clipTrim", "trim"], ["clipDelete", "deleteRange"]]) {
    pointer("dblclick", 400);
    await expect(() => button === "clipDelete" ? keyDown(doc.body, "Delete") : id(button).click(), { action, ...bounds });
  }
  id("tab-record").click();
  await expect(() => keyDown(doc.body, "z", { ctrlKey: true }), { action: "undo" }, { canRedo: true });
  await expect(() => id("tabRedo").click(), { action: "redo" });
  await expect(() => { pointer("pointerdown", 350); pointer("pointerup", 350); }, { action: "seek", seconds: 3.5 });
});

test("scrubbing the ruler previews both heads, preserves the range, and commits one seek on release", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, splits: [4] }));
  const { id, doc, calls, replies, takeEvent } = studio;
  const { pointer } = timelineFixture(studio);
  pointer("dblclick", 300);
  id("scoreRuler").dispatchEvent(new doc.defaultView.MouseEvent("pointerdown",
    { bubbles: true, cancelable: true, clientX: 176 }));
  pointer("pointermove", 650);
  takeEvent({ revision: 4, positionSec: 1.5 });
  assert.equal(id("takeHead").style.left, "65%");
  assert.equal(id("scoreHead").style.left, "65%");
  assert.equal(id("takePosition").textContent, "00:06.50");
  assert.equal(calls.filter(c => c.name === "takeCommand").length, 0);
  replies.takeCommand = { phase: "ready", revision: 5, positionSec: 7.5 };
  pointer("pointerup", 750);
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 7.5 });
  assert.equal(id("clipRange").style.width, "40%");
  assert.equal(id("clipRange").hidden, false);
});

test("a dense score opens legibly, then respects explicit Fit across both workspaces", async t => {
  const notes = Array.from({ length: 80 }, (_, i) => ({
    ...readyTake().notes[0], id: i, onsetSec: i * 0.125, offsetSec: i * 0.125 + 0.1
  }));
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, notes }));
  const { id } = studio;
  const { track } = timelineFixture(studio);
  id("tab-tablature").click();
  assert.equal(track.style.width, "2560px");
  assert.equal(id("scoreNotes").querySelectorAll(".dense").length, 0);
  id("zoomFit").click();
  id("tab-record").click();
  id("tab-tablature").click();
  assert.equal(track.style.width, "1000px");
  assert.equal(id("scoreNotes").querySelectorAll(".dense").length, 80);
});

test("A five-minute part keeps playback, bar jumps and offscreen edits linked with bounded DOM work", async t => {
  const first = readyTake().notes[0];
  const notes = Array.from({ length: 2400 }, (_, id) => ({
    ...first, id, onsetSec: id * .125, offsetSec: id * .125 + .1, confidence: id === 2399 ? .5 : 1
  }));
  const studio = await openStudio(t, "standalone", false, readyTake({ notes, durationSec: 300, bpm: 120, beatsPerBar: 4 }));
  const { id, calls, doc, replies } = studio;
  const { scroll, wheel } = timelineFixture(studio);
  const buttons = () => id("scoreNotes").querySelectorAll("button");
  const bars = () => id("tabMap").querySelector(".bar-window").textContent;
  assert.equal(bars(), "Bars 1–150");
  id("tab-tablature").click();
  assert.equal(bars(), "Bars 1–2");
  assert.ok(buttons().length >= 32 && buttons().length < 40);
  assert.ok(id("scoreRuler").childElementCount < 10);
  keyDown(doc.body, "PageDown");
  assert.equal(bars(), "Bars 3–4");
  assert.ok(Math.abs(scroll.scrollLeft - 1000) < 0.001);
  assert.equal(calls.filter(c => c.name === "takeCommand").length, 0);
  keyDown(doc.body, "g");
  const field = id("tabMap").querySelector("input");
  assert.equal(doc.activeElement, field);
  field.value = 115;
  replies.takeCommand = { phase: "ready", revision: 5, positionSec: 228 };
  keyDown(field, "Enter");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 228 });
  assert.equal(bars(), "Bars 115–116");
  assert.equal(id("noteIndex").textContent, "1825 / 2400");
  id("tab-record").click();
  assert.equal(bars(), "Bars 115–116");
  id("tab-tablature").click();
  replies.takeCommand = { phase: "ready", revision: 6, positionSec: notes.at(-1).onsetSec };
  id("tabReview").click();
  await settle();
  assert.equal(bars(), "Bars 149–150");
  assert.equal(id("noteIndex").textContent, "2400 / 2400");
  assert.ok(buttons().length < 40);
  keyDown(doc.body, "8");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 2399, stringNumber: 2, fret: 8 });
  id("tab-record").click();
  for (let i = 0; i < 4; ++i) wheel(999, -650);
  assert.ok(id("scoreRuler").childElementCount < 25);
});

test("Section edits use the current take and update the shared navigator from the native response", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({
    durationSec: 180, positionSec: 18, takeId: 3, sections: [], bpm: 120, beatsPerBar: 4
  }));
  const { id, calls, doc, replies, takeEvent } = studio;
  timelineFixture(studio);
  const nav = id("tabMap").querySelector(".section-nav");
  nav.querySelector("button").click();
  const name = id("sectionDialog").querySelector("input");
  name.value = "Verse";
  name.dispatchEvent(new doc.defaultView.Event("input"));
  replies.takeCommand = { phase: "ready", revision: 5, sections: [{ bar: 10, name: "Verse" }] };
  id("sectionDialog").querySelector("button[type=submit]").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "section", bar: 10, name: "Verse", expectedTakeId: 3 });
  id("tab-tablature").click();
  const picker = nav.querySelector("select");
  assert.equal(picker.options[1].text, "10 · Verse");
  picker.value = 10;
  picker.dispatchEvent(new doc.defaultView.Event("change"));
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 18, expectedTakeId: 3 });
  nav.querySelector("button").click();
  assert.equal(id("sectionDialog").open, true);
  takeEvent(readyTake({ revision: 6, takeId: 4, sections: [] }));
  assert.equal(id("sectionDialog").open, false);
  assert.equal(picker.disabled, true);
});

test("keyboard selection, cancellation and host errors keep audio edits separate from fret edits", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ splits: [], positionSec: 1 }));
  const { id, doc, calls, replies, takeEvent } = studio;
  timelineFixture(studio);
  id("tab-tablature").click();
  keyDown(doc.body, "ArrowLeft", { shiftKey: true });
  replies.takeCommand = { phase: "ready", revision: 4, error: "Cannot edit." };
  keyDown(doc.body, "x", { ctrlKey: true });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "cut", startSec: 0.9, endSec: 1 });
  assert.equal(id("clipRange").hidden, false);
  assert.equal(id("takeError").textContent, "Cannot edit.");
  id("clipMove").click();
  keyDown(doc.body, "Escape");
  assert.equal(id("moveTarget").hidden, true);
  assert.equal(id("clipRange").hidden, false);
  takeEvent({ revision: 5, playing: true });
  assert.equal(id("clipCut").disabled, true);
  keyDown(doc.body, "Escape");
  assert.equal(id("clipRange").hidden, true);
  takeEvent(takeState({ revision: 6 }));
  assert.equal(id("timelineTools").hidden, true);
  assert.equal(id("clipMarkers").children.length, 0);
});

test("PDF form validates tempo, isolates shortcuts and sends typed engraving settings through exportTake", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  id("tabPdf").click();
  assert.ok(id("pdfDialog").open);
  const count = calls.length;
  keyDown(doc.body, "Delete");
  keyDown(doc.body, " ");
  id("pdfBpm").value = "0";
  id("pdfForm").requestSubmit();
  assert.equal(calls.length, count);
  assert.ok(id("pdfDialog").open);
  id("pdfArtist").value = "  Lune  ";
  id("pdfTitle").value = "  Nocturne  ";
  id("pdfBpm").value = "96";
  id("pdfBeats").value = "3";
  id("pdfStaff").checked = false;
  id("pdfLeadIn").checked = true;
  replies.exportTake = { cancelled: true };
  id("pdfForm").requestSubmit();
  assert.equal(id("tabPdf").disabled, true);
  await settle();
  assert.equal(id("pdfDialog").open, false);
  assert.equal(calls.at(-1).name, "exportTake");
  assert.deepEqual(JSON.parse(JSON.stringify(calls.at(-1).params[0])),
    { format: "pdf", title: "Nocturne", artist: "Lune", bpm: 96, beatsPerBar: 3, showStaff: false, keepLeadIn: true });
  assert.equal(id("tabPdf").disabled, false);
  id("tabPdf").click();
  assert.equal(id("pdfBpm").value, "96");
  id("pdfCancel").click();
  assert.equal(id("pdfDialog").open, false);
});

test("the browser, plug-in and older standalone hosts expose no take shortcuts", async t => {
  for (const mode of ["preview", "plugin", "standalone"]) {
    const { id, calls, doc } = await openStudio(t, mode, false, mode === "plugin" ? readyTake() : undefined);
    id("tab-record").click();
    keyDown(doc.body, "r");
    assert.equal(id("takeTransport").hidden, true);
    assert.equal(id("tabTools").hidden, true);
    assert.equal(id("recordUnavailable").hidden, false);
    assert.equal(calls.some(c => c.name === "takeCommand"), false);
  }
});

test("single-string recording locks the source for the take and restores chord detection on discard", async t => {
  const { id, doc, calls, replies, telemetry, takeEvent } = await openStudio(t, "standalone", false, takeState());
  id("tab-record").click();
  const source = id("takeSingleString");
  assert.equal(id("takeStrings").hidden, false);
  assert.equal(source.labels[0].textContent, "Transcribe");
  assert.equal(source.getAttribute("aria-describedby"), "takeStringHint");
  assert.equal(source.value, "0");
  assert.deepEqual(Array.from(source.options, o => o.textContent), ["All strings", "1 · E4 only", "2 · B3 only",
    "3 · G3 only", "4 · D3 only", "5 · A2 only", "6 · E2 only"]);
  change(source, "3");
  assert.match(id("takeStringHint").textContent, /one note at a time on this string/);
  keyDown(source, "r");
  assert.equal(calls.some(c => c.name === "takeCommand"), false);
  telemetry({ inputChannelActive: false });
  telemetry({ inputChannelActive: true });
  assert.equal(source.value, "3");
  replies.takeCommand = takeState({ phase: "recording", revision: 1, singleString: 3 });
  keyDown(doc.body, "r");
  assert.ok(source.disabled);
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record", singleString: 3 });
  takeEvent({ revision: 1, durationSec: 2 });
  assert.equal(source.value, "3");
  assert.ok(source.disabled);
  replies.takeCommand = { phase: "transcribing", revision: 2 };
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "stop" });
  assert.ok(source.disabled);
  assert.equal(source.value, "3");
  takeEvent({ phase: "ready", revision: 3 });
  id("takeOpen").click();
  assert.ok(id("takeStrings").hidden);
  id("tab-record").click();
  assert.equal(id("takeStrings").hidden, false);
  assert.ok(source.disabled);
  assert.equal(source.value, "3");
  replies.takeCommand = takeState({ revision: 4 });
  id("takeClear").click();
  id("discardTake").click();
  await settle();
  assert.equal(source.disabled, false);
  assert.equal(source.value, "0");
  assert.match(id("takeStringHint").textContent, /Chords/);
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record" });
});

test("the string selector uses recorded tuning until discard, then follows the active guitar", async t => {
  const { id, calibration, takeEvent } = await openStudio(t, "standalone", false, readyTake({ singleString: 7 }));
  id("tab-record").click();
  const source = id("takeSingleString");
  assert.equal(source.selectedOptions[0].textContent, "7 · A1 only");
  assert.ok(source.disabled);
  takeEvent(takeState({ revision: 5 }));
  assert.equal(source.options.length, 7);
  const load = midis => calibration({ phase: "completed", active: false, profile: {
    stringCount: midis.length, strings: midis.map((midiNote, i) => ({ stringIndex: i + 1, midiNote }))
  } });
  load([64, 59, 54, 50, 45, 40, 35]);
  assert.equal(source.options[3].textContent, "3 · F#3 only");
  assert.equal(source.options[7].textContent, "7 · B1 only");
  change(source, "7");
  load([64, 59, 55, 50, 45, 40]);
  assert.equal(source.options.length, 7);
  assert.equal(source.value, "0");
});

test("hosts without single-string support keep the original recording controls", async t => {
  const { id } = await openStudio(t, "standalone", false, takeState({ singleString: undefined }));
  id("tab-record").click();
  assert.ok(id("takeStrings").hidden);
  assert.equal(id("takeRecord").disabled, false);
});

test("recording follows host input, elapsed audio, automatic transcription and explicit discard", async t => {
  const { id, calls, replies, takeEvent, telemetry, doc } = await openStudio(t, "standalone", false, takeState());
  id("tab-record").click();
  telemetry({ inputChannelActive: false });
  assert.ok(id("takeRecord").disabled);
  telemetry({ inputChannelActive: true });
  replies.takeCommand = takeState({ phase: "recording", revision: 1 });
  keyDown(doc.body, "r");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record" });
  assert.equal(id("takeLive").hidden, false);
  assert.ok(id("calStartBtn").disabled);
  takeEvent({ revision: 1, durationSec: 11.27 });
  assert.equal(id("takePosition").textContent, "00:11.27");
  assert.equal(id("takeLimit").textContent, "/ 05:00.00");
  replies.takeCommand = takeState({ phase: "transcribing", revision: 2, durationSec: 11.27 });
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "stop" });
  assert.equal(id("takePhase").textContent, "Transcribing");
  assert.ok(id("takeClear").hidden);
  takeEvent(readyTake());
  assert.equal(id("takeOpen").hidden, false);
  keyDown(doc.body, "r");
  id("takeClear").click();
  assert.ok(id("takeConfirm").open);
  id("keepTake").click();
  assert.deepEqual(lastRequest(calls), { action: "stop" });
  id("takeClear").click();
  replies.takeCommand = takeState({ revision: 5 });
  id("discardTake").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "clear" });
  assert.equal(id("takeRecord").hidden, false);
  assert.equal(id("takeEnvelope").getAttribute("d"), "");
});

test("partial transport events keep the score, tuning, selection and scrub position intact", async t => {
  const { id, doc, calls, replies, takeEvent } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const note = id("scoreNotes").querySelector("button");
  assert.equal(id("scoreLabels").children.length, 7);
  assert.match(id("tabTuningChip").textContent, /A1 E2 A2/);
  assert.ok(id("takeEnvelope").getAttribute("d").length);
  replies.takeCommand = readyTake({ playing: true, revision: 5 });
  keyDown(note, " ");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "play" });
  takeEvent({ revision: 5, playing: true, positionSec: 1.75 });
  assert.equal(id("takePosition").textContent, "00:01.75");
  assert.equal(id("scoreHead").style.left, "50%");
  const seek = id("takeSeek");
  seek.value = 2;
  seek.dispatchEvent(new doc.defaultView.Event("input"));
  takeEvent({ revision: 5, playing: true, positionSec: 1.8 });
  assert.equal(seek.value, "2");
  replies.takeCommand = readyTake({ revision: 6, playing: true, positionSec: 2 });
  change(seek, 2);
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 2 });
  replies.takeCommand = readyTake({ revision: 7, positionSec: 2 });
  id("takePlay").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "pause" });
  takeEvent({ revision: 6, playing: true, positionSec: 2.6 });
  assert.equal(id("takePlayText").textContent, "Play");
  assert.equal(note, id("scoreNotes").querySelector("button"));
  doc.defaultView.ChoralimUI.setTheme("obsidian-amber");
  assert.equal(doc.documentElement.dataset.theme, "obsidian-amber");
  assert.equal(note, id("scoreNotes").querySelector("button"));
});

test("fretboard tuning, selected fret and alternatives use the inspector's pitch spelling", async t => {
  const take = readyTake();
  take.strings.find(s => s.stringNumber === 2).midiNote = 58;
  const { id } = await openStudio(t, "standalone", false, take);
  id("tab-tablature").click();
  const board = id("tabFretboard");
  const pitch = id("tabPitch").textContent;
  assert.equal(pitch, "Eb4");
  assert.equal(board.querySelectorAll(".neck-tuning")[1].textContent, "Bb3");
  const cells = board.querySelectorAll('[aria-selected="true"], .is-alternative');
  assert.ok(cells.length > 1);
  for (const cell of cells) {
    assert.equal(cell.getAttribute("aria-label").split(" ")[0], pitch);
    assert.equal(cell.title.split(" ")[0], pitch);
  }
});

test("alternate voicings stay in the inspector and never add frets or onsets to the score", async t => {
  const primary = readyTake().notes[0];
  primary.alternatives.push({ stringNumber: 1, fret: 0 }, { stringNumber: 2, fret: 5 });
  const { id, takeEvent } = await openStudio(t, "standalone", false, readyTake({ notes: [primary] }));
  id("tab-tablature").click();
  const frets = () => Array.from(id("scoreNotes").querySelectorAll("button"), button => button.textContent);
  assert.deepEqual(frets(), ["5"]);
  assert.match(id("tabAlternatives").textContent, /String 3, fret 9/);
  assert.doesNotMatch(id("tabAlternatives").textContent, /String 2, fret 5/);
  takeEvent(readyTake({ revision: 5, notes: [{ ...primary, stringNumber: 1, fret: 0, edited: true }] }));
  assert.deepEqual(frets(), ["0"]);
  assert.equal(id("takeOnsets").getAttribute("d").match(/M/g).length, 1);
});

test("timed notes use the recorded tuning, skip occupied strings and only flag unedited guesses below 85%", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const buttons = id("scoreNotes").querySelectorAll("button");
  assert.deepEqual(Array.from(buttons, b => b.classList.contains("uncertain")), [false, true, false]);
  assert.equal(id("tabPitch").textContent, "E4");
  replies.takeCommand = readyTake({ revision: 5, positionSec: 1.3 });
  keyDown(buttons[0], "]");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "seek", seconds: 1.3 });
  assert.equal(doc.activeElement, buttons[1]);
  assert.doesNotMatch(id("tabAlternatives").textContent, /String 2/);
  const notes = readyTake().notes;
  notes[1] = { ...notes[1], stringNumber: 1, fret: 0, edited: true };
  replies.takeCommand = readyTake({ notes, canUndo: true, revision: 6 });
  keyDown(buttons[1], "ArrowUp", { altKey: true });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 9, stringNumber: 1, fret: 0 });
  assert.equal(id("tabReview").hidden, true);
  assert.equal(id("tabPitch").textContent, "E4");
  assert.equal(doc.activeElement.textContent, "0");
  replies.takeCommand = readyTake({ revision: 7 });
  id("tabAlternatives").querySelector("button").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 9, stringNumber: 3, fret: 9 });
});

test("two-digit fret entry is one native edit, and undo, redo and deletion use returned history", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const notes = readyTake().notes;
  notes[0].fret = 24;
  notes[0].edited = true;
  const edited = readyTake({ revision: 5, canUndo: true, notes });
  replies.takeCommand = edited;
  keyDown(doc.body, "2");
  keyDown(doc.body, "4");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 7, stringNumber: 2, fret: 24 });
  assert.equal(id("tabFret").value, "24");
  keyDown(doc.body, "2");
  keyDown(doc.body, "5");
  keyDown(id("tabFret"), "Delete");
  assert.equal(calls.filter(c => c.name === "takeCommand").length, 1);
  replies.takeCommand = readyTake({ revision: 6, canRedo: true });
  keyDown(doc.body, "z", { metaKey: true });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "undo" });
  assert.equal(id("tabFret").value, "5");
  replies.takeCommand = { ...edited, revision: 7 };
  keyDown(doc.body, "y", { ctrlKey: true });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "redo" });
  replies.takeCommand = { ...edited, notes: notes.slice(1), revision: 8 };
  keyDown(doc.body, "Delete");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "delete", id: 7 });
  assert.equal(id("scoreNotes").querySelectorAll("button").length, 2);
});

test("save picker cancellation is silent, failed audio is recoverable, and exports use native data", async t => {
  const error = takeState({ phase: "error", error: "Cannot transcribe.", durationSec: 2 });
  const { id, doc, calls, replies, takeEvent } = await openStudio(t, "standalone", false, error);
  id("tab-record").click();
  assert.equal(id("takeWav").hidden, false);
  assert.ok(id("tabMidi").disabled);
  replies.exportTake = { ok: false, cancelled: true, error: "" };
  id("takeWav").click();
  await settle();
  assert.equal(calls.at(-1).params[0].format, "wav");
  assert.equal(id("takeError").textContent, error.error);
  replies.takeCommand = takeState({ phase: "transcribing", revision: 1 });
  id("takeRetry").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "retry" });
  takeEvent(readyTake());
  id("takeOpen").click();
  replies.exportTake = { ok: false, cancelled: false, error: "Disk full." };
  id("tabMidi").click();
  await settle();
  assert.equal(calls.at(-1).name, "exportTake");
  assert.equal(calls.at(-1).params[0].format, "midi");
  assert.equal(id("takeError").textContent, "Disk full.");
  const navigator = doc.defaultView.navigator;
  let copied;
  navigator.clipboard = { writeText: async text => { copied = text; } };
  id("tabCopy").click();
  await settle();
  assert.equal(copied, readyTake().ascii);
  delete navigator.clipboard;
  id("tabCopy").click();
  await settle();
  assert.ok(id("tabTextDialog").open);
  assert.equal(id("tabText").value, copied);
  takeEvent(readyTake({ revision: 5, notes: [], ascii: "" }));
  assert.ok(id("tabMidi").disabled);
  assert.ok(id("tabCopy").disabled);
  assert.equal(id("takeWav").hidden, false);
});

test("a quick note selection followed by typing queues the edit and restores the score after hiding", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const note = id("scoreNotes").querySelectorAll("button")[1];
  replies.takeCommand = readyTake({ revision: 5, positionSec: 1.3 });
  note.click();
  keyDown(note, "0");
  await settle();
  const requests = calls.filter(c => c.name === "takeCommand");
  assert.deepEqual(requests.map(c => c.params[0].action), ["seek", "edit"]);
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 9, stringNumber: 3, fret: 0 });
  // The mock didn't accept the edit. Keep the native value on screen.
  assert.equal(id("tabFret").value, "9");
  replies.takeCommand = readyTake({ revision: 6, notes: [], ascii: "" });
  doc.dispatchEvent(new doc.defaultView.Event("visibilitychange"));
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "get" });
  assert.equal(id("scoreEmpty").hidden, false);
});

test("B5 to B8 drag previews the new pitch and alternatives, commits once and restores E4 on undo", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const board = id("tabFretboard");
  board.querySelector('[role="grid"]').setPointerCapture = () => {}; // jsdom has no pointer capture.
  const cell = (s, f) => board.querySelector('[data-string="' + s + '"][data-fret="' + f + '"]');
  const ring = (s, f) => cell(s, f).classList.contains("is-alternative");
  const pointer = (type, target) => {
    doc.elementFromPoint = () => target;
    const event = new doc.defaultView.MouseEvent(type, { bubbles: true, cancelable: true });
    Object.defineProperty(event, "pointerId", { value: 8 });
    target.dispatchEvent(event);
  };
  const edits = () => calls.filter(c => c.name === "takeCommand" && c.params[0].action === "edit");
  assert.ok(ring(1, 0));
  pointer("pointerdown", cell(2, 5));
  pointer("pointermove", cell(2, 8));
  assert.equal(id("tabPitch").textContent, "G4");
  assert.equal(id("tabFret").value, "8");
  assert.ok(ring(1, 3) && ring(3, 12) && !ring(1, 0));
  assert.deepEqual(Array.from(id("tabAlternatives").children, b => b.textContent),
    ["String 1, fret 3", "String 3, fret 12", "String 4, fret 17", "String 5, fret 22"]);
  assert.equal(edits().length, 0);
  const notes = readyTake().notes;
  notes[0].fret = 8; // Leave stale recommendations on purpose.
  replies.takeCommand = readyTake({ notes, canUndo: true, revision: 5 });
  pointer("pointerup", cell(2, 8));
  await settle();
  assert.equal(edits().length, 1);
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 7, stringNumber: 2, fret: 8 });
  assert.ok(ring(3, 12));
  replies.takeCommand = readyTake({ revision: 6 });
  id("tabUndo").click();
  await settle();
  assert.ok(ring(1, 0) && ring(3, 9));
  assert.equal(id("tabPitch").textContent, "E4");
  cell(3, 9).click();
  assert.deepEqual(lastRequest(calls), { action: "edit", id: 7, stringNumber: 3, fret: 9 });
});

test("clicking an empty string snaps a new note and selects it for techniques and fret entry", async t => {
  const blank = readyTake({ durationSec: 10, notes: [], splits: [], ascii: "" });
  const studio = await openStudio(t, "standalone", false, blank);
  const { id, doc, calls, replies } = studio;
  const { pointer } = timelineFixture(studio);
  id("tab-tablature").click();
  const staff = id("scoreNotes");
  const inserted = { id: 42, inserted: true, onsetSec: 1.125, offsetSec: 1.25, stringNumber: 3, fret: 0, edited: true };
  replies.takeCommand = { ...blank, revision: 5, insertedId: 42, notes: [inserted] };
  staff.children[2].dispatchEvent(new doc.defaultView.MouseEvent("pointerdown", { clientX: 188, bubbles: true }));
  pointer("pointerup", 112);
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "insert", onsetSec: 1.125, offsetSec: 1.25, stringNumber: 3, fret: 0 });
  assert.equal(doc.activeElement, staff.querySelector("button"));
  replies.takeCommand = { ...blank, revision: 6, notes: [{ ...inserted, technique: "h" }] };
  keyDown(doc.activeElement, "h");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "technique", id: 42, technique: "h" });
  assert.equal(staff.querySelector("button").dataset.technique, "h");
  const hammer = id("techniques").querySelector('[data-technique="h"]');
  assert.equal(hammer.getAttribute("aria-pressed"), "true");
  hammer.click();
  assert.deepEqual(lastRequest(calls), { action: "technique", id: 42, technique: "" });
});

test("note lengths use take BPM, respect the next attack on that string and retain played timing", async t => {
  const take = readyTake({ bpm: 100 });
  const studio = await openStudio(t, "standalone", false, take);
  const { id, doc, calls, replies } = studio;
  timelineFixture(studio);
  id("tab-tablature").click();
  const field = id("tabDuration");
  assert.equal(field.selectedOptions[0].textContent, "400 ms");
  assert.equal(field.querySelector('[value="2"]').disabled, true);
  assert.equal(field.querySelector('[value="1.5"]').disabled, false);
  assert.deepEqual(Array.from(field.options, o => o.value), ["", "4", "3", "2", "1.5", "1", "0.75", "0.5", "0.25"]);
  const span = () => id("scoreNotes").querySelector(".note-span");
  const release = span().style.width;
  replies.takeCommand = { ...take, revision: 5, canUndo: true, notes: take.notes.map((n, i) =>
    i === 0 ? { ...n, offsetSec: 1.2 } : n) };
  field.value = "1.5";
  field.dispatchEvent(new doc.defaultView.Event("change", { bubbles: true }));
  // A transport-only event may beat the complete command response.
  studio.takeEvent({ phase: "ready", revision: 5, positionSec: 0.3 });
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "duration", id: 7, durationSec: 0.9 });
  assert.equal(field.value, "1.5");
  assert.equal(field.parentElement.dataset.length, "4");
  assert.equal(field.parentElement.classList.contains("dotted"), true);
  assert.ok(parseFloat(span().style.width) > parseFloat(release));
  replies.takeCommand = { ...take, revision: 6 };
  id("tabUndo").click();
  await settle();
  assert.equal(field.selectedOptions[0].textContent, "400 ms");
  assert.equal(span().style.width, release);
});

test("a detected bend describes its finger and interval while the score keeps the starting fret", async t => {
  const n = { ...readyTake().notes[0], fret: 15, stringNumber: 1, technique: "b", finger: 3, bendSemitones: 2 };
  const studio = await openStudio(t, "standalone", false, readyTake({ notes: [n], splits: [] }));
  timelineFixture(studio);
  studio.id("tab-tablature").click();
  const button = studio.id("scoreNotes").querySelector("button");
  assert.equal(button.textContent, "15");
  assert.equal(button.dataset.technique, "b");
  assert.match(button.title, /Bend up 2 semitones, ring finger/);
  assert.equal(button.getAttribute("aria-label"), button.title);
});

test("X toggles an unpitched dead note without a fret, guessed alternative or review underline", async t => {
  const n = { ...readyTake().notes[0], confidence: 0.35 };
  const take = readyTake({ notes: [n], splits: [] });
  const studio = await openStudio(t, "standalone", false, take);
  const { id, calls, replies } = studio;
  timelineFixture(studio);
  id("tab-tablature").click();
  const button = () => id("scoreNotes").querySelector("button");
  replies.takeCommand = { ...take, revision: 5, notes: [{ ...n, technique: "x" }] };
  keyDown(button(), "x");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "technique", id: 7, technique: "x" });
  assert.equal(button().textContent, "x");
  assert.match(button().title, /^Dead note, string 2 at /);
  assert.equal(id("tabFret").disabled, true);
  assert.equal(id("tabReview").hidden, true);
  assert.equal(button().classList.contains("uncertain"), false);
  assert.equal(id("tabAlternatives").childElementCount, 0);
  assert.equal(id("tabFretboard").hasAttribute("inert"), true);
  assert.equal(id("tabFretboard").querySelector(".is-alternative"), null);
  replies.takeCommand = { ...take, revision: 6 };
  keyDown(button(), "x");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "technique", id: 7, technique: "" });
  assert.equal(button().textContent, "5");
  assert.equal(id("tabFret").disabled, false);
  assert.equal(id("tabPitch").textContent, "E4");
  assert.ok(id("tabAlternatives").childElementCount > 0);
  assert.equal(id("tabFretboard").hasAttribute("inert"), false);
  keyDown(button(), "M", { shiftKey: true });
  assert.deepEqual(lastRequest(calls), { action: "technique", id: 7, technique: "PM" });
});

test("legato, slides and palm mute runs connect only to related notes on their string", async t => {
  const notes = ["h", "p", "/", "\\", "PM", "PM", "PM", "h", "x", "p", ""].map((technique, i) => ({
    ...readyTake().notes[0], id: i + 1, onsetSec: i / 4, offsetSec: (i + 1) / 4,
    fret: [5, 7, 5, 10, 8, 8, 8, 5, 7, 5, 7][i], technique
  }));
  notes.push({ ...notes[0], id: 14, onsetSec: 0.1, stringNumber: 1 });
  const studio = await openStudio(t, "standalone", false, readyTake({ notes }));
  const { id } = studio;
  timelineFixture(studio);
  id("tab-tablature").click();
  const staff = id("scoreNotes");
  assert.equal(staff.querySelectorAll("button").length, notes.length);
  assert.deepEqual(Array.from(staff.querySelectorAll(".note-link"), l => l.dataset.kind), ["h", "p", "/", "\\", "PM", "PM"]);
  assert.equal(staff.querySelectorAll(".note-link svg").length, 2);
  assert.equal(staff.querySelectorAll(".pm-continued").length, 2);
});

test("tempo, meter, grid and click follow the take, leaving original onset times alone", async t => {
  const studio = await openStudio(t, "standalone", false, readyTake({ durationSec: 10, splits: [] }));
  const { id, doc, calls, replies } = studio;
  timelineFixture(studio);
  id("tab-tablature").click();
  const change = name => id(name).dispatchEvent(new doc.defaultView.Event("change"));
  const time = () => id("scoreNotes").querySelector("button").style.left;
  const original = time();
  assert.equal(id("scoreRuler").children.length, 5);
  const state = readyTake({ bpm: 90, beatsPerBar: 4, durationSec: 10, revision: 5 });
  replies.takeCommand = state;
  id("takeBpm").value = 90;
  change("takeBpm");
  await settle();
  assert.equal(id("scoreRuler").children.length, 4);
  replies.takeCommand = { ...state, revision: 6, beatsPerBar: 3 };
  id("takeMeter").value = "3";
  change("takeMeter");
  await settle();
  replies.takeCommand = { ...state, revision: 7, beatsPerBar: 3, metronome: true };
  keyDown(id("scoreTrack"), "m");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "rhythm", bpm: 90, beatsPerBar: 3, enabled: true });
  assert.equal(id("takeClick").getAttribute("aria-pressed"), "true");
  assert.equal(id("scoreRuler").children.length, 5);
  assert.equal(id("pdfBpm").value, "90");
  assert.equal(id("pdfBeats").value, "3");
  id("tabGrid").value = "8";
  change("tabGrid");
  assert.match(id("tabMap").textContent, /3\/4.*8th/);
  assert.equal(time(), original);
});

test("typing a fret previews its new voicings and Escape restores the original without an edit", async t => {
  const { id, doc, calls } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const input = id("tabFret");
  input.focus();
  input.value = "8";
  input.dispatchEvent(new doc.defaultView.Event("input"));
  assert.equal(id("tabPitch").textContent, "G4");
  assert.match(id("tabAlternatives").textContent, /String 3, fret 12/);
  assert.ok(id("tabFretboard").querySelector('[aria-selected="true"][data-string="2"][data-fret="8"]'));
  keyDown(input, "Escape");
  assert.equal(input.value, "5");
  assert.equal(id("tabPitch").textContent, "E4");
  assert.ok(id("tabFretboard").querySelector('[aria-selected="true"][data-string="2"][data-fret="5"]'));
  assert.equal(calls.filter(c => c.name === "takeCommand").length, 0);
});

test("Open project works offline and brings the saved take into Tablature without transcription", async t => {
  const { id, doc, calls, replies, state, takeEvent } = await openStudio(t, "standalone", false, takeState());
  state({ deviceOpen: false });
  id("tab-record").click();
  assert.ok(id("takeRecord").disabled);
  assert.equal(id("recordProject").disabled, false);
  const name = "Night <3.choralim";
  replies.projectFile = { ok: true, name, take: readyTake({ projectName: name, projectDirty: false }) };
  keyDown(doc.body, "o", { ctrlKey: true });
  keyDown(doc.body, "r");
  await settle();
  assert.deepEqual(calls.filter(c => c.name === "takeCommand"), []);
  assert.deepEqual(calls.filter(c => c.name === "projectFile").map(c => c.params[0].action), ["open"]);
  assert.equal(id("workspace-tablature").hidden, false);
  assert.equal(id("tabProjectName").textContent, name);
  assert.equal(id("tabProjectName").classList.contains("unsaved"), false);
  assert.equal(id("tabProject").textContent, "Save project");
  assert.equal(id("takeClear").textContent, "Close project");
  assert.equal(id("scoreNotes").querySelectorAll("button").length, 3);
  assert.equal(id("takePlay").disabled, true);
  replies.projectFile = { cancelled: true };
  keyDown(doc.body, "o", { metaKey: true });
  await settle();
  assert.equal(calls.filter(c => c.name === "projectFile").length, 2);
  assert.equal(id("tabProjectName").textContent, name);
  takeEvent(readyTake({ revision: 5, projectName: name, projectDirty: true }));
  assert.equal(id("tabProjectName").classList.contains("unsaved"), true);
  assert.match(id("discardText").textContent, /last save/);
});

test("Record and Tablature keep Open, Save and Close together after a recording", async t => {
  const row = { id: 1, name: "", dirty: true, durationSec: 3.5 };
  const { id, calls, replies, takeEvent } = await openStudio(t, "standalone", false, takeState());
  id("tab-record").click();
  takeEvent(readyTake({ takeId: 1, takes: [row], canAddTake: true, projectDirty: true }));
  for (const key of ["recordOpenProject", "recordProject", "takeClear", "tabOpenProject", "tabProject", "tabCloseProject"]) {
    assert.equal(id(key).hidden, false);
    assert.equal(id(key).disabled, false);
  }
  replies.projectFile = { cancelled: true };
  id("recordOpenProject").click();
  await settle();
  assert.equal(id("recordTakePicker").value, "1");
  assert.equal(id("recordProject").textContent, "Save project");
  id("tab-tablature").click();
  replies.projectFile = { error: "Damaged project" };
  id("tabOpenProject").click();
  await settle();
  assert.equal(id("takeError").textContent, "Damaged project");
  assert.equal(id("scoreNotes").querySelectorAll("button").length, 3);
  replies.projectFile = { ok: true, name: "Second.choralim", take: readyTake({
    revision: 5, takeId: 2, takes: [row, { ...row, id: 2, name: "Second.choralim", dirty: false }]
  }) };
  id("tabOpenProject").click();
  await settle();
  assert.equal(id("tabTakePicker").value, "2");
  assert.match(id("tabTakePicker").options[0].text, /\* Take 1/);
  assert.equal(calls.filter(c => c.name === "takeCommand").length, 0);
  id("tabCloseProject").click();
  assert.ok(id("saveAndClose").hidden);
  id("keepTake").click();
  assert.equal(id("takeConfirm").open, false);
});

test("Save and close clears only after a successful save of this take", async t => {
  const { id, calls, replies } = await openStudio(t, "standalone", false,
    readyTake({ takeId: 4, projectDirty: true }));
  id("tab-tablature").click();
  for (const response of [{ cancelled: true }, { error: "Disk full" }]) {
    replies.projectFile = response;
    id("tabCloseProject").click();
    assert.equal(id("saveAndClose").hidden, false);
    id("saveAndClose").click();
    await settle();
    assert.equal(calls.filter(c => c.name === "takeCommand").length, 0);
    assert.equal(id("scoreNotes").querySelectorAll("button").length, 3);
  }
  replies.projectFile = { ok: true, name: "Saved.choralim", take: readyTake({ takeId: 4, projectDirty: false, revision: 5 }) };
  replies.takeCommand = takeState({ revision: 6, takeId: 0 });
  id("tabCloseProject").click();
  id("saveAndClose").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "clear", expectedTakeId: 4 });
  assert.equal(id("tabProject").textContent, "Open project");
  assert.ok(id("tabCloseProject").hidden);
});

test("project cancellation and file errors leave a zero-note take editable from either workspace", async t => {
  const { id, doc, replies, calls } = await openStudio(t, "standalone", false, readyTake({ notes: [], ascii: "" }));
  id("tab-record").click();
  replies.projectFile = { cancelled: true };
  id("recordProject").click();
  id("recordProject").click();
  await settle();
  assert.equal(id("recordProjectName").textContent, "Untitled");
  assert.equal(id("recordProjectName").classList.contains("unsaved"), true);
  assert.equal(calls.filter(c => c.name === "projectFile").length, 1);
  id("tab-tablature").click();
  replies.projectFile = { error: "Disk full" };
  keyDown(doc.body, "s", { metaKey: true });
  await settle();
  assert.equal(id("takeError").textContent, "Disk full");
  assert.equal(id("tabProjectName").classList.contains("unsaved"), true);
  replies.projectFile = { ok: true, name: "New.choralim" };
  id("tabProject").click();
  await settle();
  assert.equal(id("takeNotice").hidden, true);
  assert.equal(id("recordProjectName").textContent, "New.choralim");
  assert.equal(id("tabProjectName").classList.contains("unsaved"), false);
  assert.equal(id("workspace-tablature").inert, false);
});

test("save snapshots the pending fret and prevents another edit during file selection", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake());
  id("tab-tablature").click();
  const notes = readyTake().notes;
  notes[0].fret = 1;
  replies.takeCommand = readyTake({ notes, revision: 5 });
  replies.projectFile = { ok: true, name: "Line.choralim",
    take: readyTake({ notes, revision: 6, projectName: "Line.choralim", projectDirty: false }) };
  keyDown(doc.body, "1");
  keyDown(doc.body, "s", { ctrlKey: true });
  keyDown(doc.body, "8");
  await settle();
  assert.deepEqual(calls.filter(c => ["takeCommand", "projectFile"].includes(c.name))
    .map(c => [c.name, c.params[0].action]), [["takeCommand", "edit"], ["projectFile", "save"]]);
  assert.equal(id("tabFret").value, "1");
  assert.equal(id("tabProjectName").textContent, "Line.choralim");
});

test("Save all takes uses one file dialog and keeps both project names and the active take", async t => {
  const takes = [
    { id: 1, name: "Verse.choralim", dirty: true, durationSec: 10 },
    { id: 2, name: "Bridge.choralim", dirty: true, durationSec: 3.5 }
  ];
  const bank = { takes, takeId: 2, projectName: takes[1].name, projectDirty: true, canSaveAll: true };
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, readyTake(bank));
  id("tab-record").click();
  assert.equal(id("recordSaveAll").hidden, false);
  assert.match(id("projectHint").textContent, /Save all takes together/);
  replies.projectFile = { cancelled: true };
  id("recordSaveAll").click();
  keyDown(doc.body, "S", { ctrlKey: true, shiftKey: true });
  assert.equal(id("tabSaveAll").disabled, true);
  await settle();
  assert.match(id("recordTakePicker").options[0].textContent, /^\* Take 1/);
  id("tab-tablature").click();
  replies.projectFile = { error: "Disk full" };
  keyDown(doc.body, "S", { metaKey: true, shiftKey: true });
  await settle();
  assert.equal(id("takeError").textContent, "Disk full");
  assert.match(id("tabTakePicker").options[1].textContent, /^\* Take 2/);
  replies.projectFile = { ok: true, name: "Rehearsal.choralimset", take: readyTake({
    revision: 5, takeId: 2, takes: takes.map(row => ({ ...row, dirty: false })), projectDirty: false, canSaveAll: true
  }) };
  id("tabSaveAll").click();
  await settle();
  for (const view of ["record", "tab"]) {
    const picker = id(view + "TakePicker");
    assert.equal(picker.value, "2");
    assert.match(picker.options[0].textContent, /^Take 1 .*Verse/);
    assert.match(picker.options[1].textContent, /^Take 2 .*Bridge/);
    assert.equal(id(view + "ProjectName").textContent, "Bridge.choralim");
    assert.equal(id(view + "SaveAll").disabled, false);
  }
  assert.deepEqual(calls.filter(c => c.name === "projectFile").map(c => c.params[0].action),
    ["saveAll", "saveAll", "saveAll"]);
});

test("Save all takes checks native support, multiple takes and file limits before invoking the host", async t => {
  const takes = [1, 2].map(id => ({ id, name: "", dirty: true, durationSec: 3.5 }));
  const bank = { takes, takeId: 1, projectDirty: true };
  const { id, doc, calls, takeEvent, replies } = await openStudio(t, "standalone", false, readyTake(bank));
  id("tab-tablature").click();
  const shortcut = () => keyDown(doc.body, "S", { ctrlKey: true, shiftKey: true });
  assert.equal(id("tabSaveAll").hidden, true);
  shortcut();
  takeEvent(readyTake({ ...bank, revision: 5, canSaveAll: false }));
  assert.equal(id("tabSaveAll").hidden, false);
  assert.equal(id("tabSaveAll").disabled, true);
  shortcut();
  takeEvent(readyTake({ ...bank, revision: 6, canSaveAll: false, takes: takes.slice(0, 1) }));
  assert.equal(id("tabSaveAll").hidden, true);
  shortcut();
  assert.equal(calls.some(c => c.name === "projectFile"), false);
  replies.projectFile = { ok: true, name: "Chorus.choralimset", take: readyTake({
    revision: 7, takeId: 3, takes: [...takes, { ...takes[0], id: 3, dirty: false }],
    projectName: "", projectDirty: false, canSaveAll: true
  }) };
  id("tabOpenProject").click();
  await settle();
  assert.equal(id("tabTakePicker").value, "3");
  assert.match(id("tabTakePicker").options[0].textContent, /^\* Take 1/);
  assert.equal(id("tabProjectName").textContent, "Untitled");
  replies.projectFile = { cancelled: true };
  shortcut();
  await settle();
  keyDown(doc.body, "s", { ctrlKey: true });
  await settle();
  assert.deepEqual(calls.filter(c => c.name === "projectFile").map(c => c.params[0].action), ["open", "saveAll", "save"]);
});

test("Take chooser switches the same bank in Record and Tab and parks edits for a new take", async t => {
  const takes = [
    { id: 1, name: "Verse.choralim", dirty: true, durationSec: 182.3 },
    { id: 2, name: "Chorus.choralim", dirty: false, durationSec: 3.5 }
  ];
  const bank = { takes, canAddTake: true, takeId: 1 };
  const { id, calls, replies, takeEvent } = await openStudio(t, "standalone", false, readyTake(bank));
  id("tab-tablature").click();
  const record = id("recordTakePicker"), tab = id("tabTakePicker");
  assert.equal(record.value, "1");
  assert.equal(tab.options.length, 3);
  assert.match(tab.options[0].textContent, /\* Take 1 .*Verse.*03:02/);
  replies.takeCommand = readyTake({ ...bank, takeId: 2, revision: 5, notes: [], ascii: "" });
  change(tab, "2");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "selectTake", takeId: 2, expectedTakeId: 1 });
  assert.equal(record.value, "2");
  assert.equal(id("scoreNotes").querySelectorAll("button").length, 0);
  replies.takeCommand = takeState({ ...bank, takeId: 0, revision: 6 });
  change(tab, "0");
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "selectTake", takeId: 0, expectedTakeId: 2 });
  assert.equal(id("workspace-record").hidden, false);
  assert.equal(id("takeRecord").hidden, false);
  assert.equal(record.value, "0");
  assert.equal(record.options.length, 3);
  replies.takeCommand = readyTake({ ...bank, revision: 7, canAddTake: false });
  change(record, "1");
  await settle();
  assert.equal(tab.value, "1");
  assert.equal(tab.options[2].disabled, true);
  assert.equal(id("scoreNotes").querySelectorAll("button").length, 3);
  takeEvent(takeState({ ...bank, revision: 8, phase: "recording" }));
  assert.equal(record.disabled, true);
});

test("Record exposes import without an audio device and connects the pitch panel to the native tuner", async t => {
  const { id, doc, replies, calls, telemetry, calibration, takeEvent } =
    await openStudio(t, "standalone", false, takeState({ takeId: 0 }));
  id("tab-record").click();
  assert.equal(id("takePart"), null);
  doc.querySelector('[data-preset="Pitch"]').click();
  assert.equal(id("performancePanel").hidden, false);
  calibration({ liveTuner: { valid: true, frequencyHz: 440 } });
  assert.equal(doc.querySelector(".perf-meter strong").textContent, "A4");
  telemetry({ inputChannelActive: false });
  assert.equal(id("takeRecord").disabled, true);
  assert.equal(id("takeImport").disabled, false);
  replies.mediaCommand = { ok: true, video: false, take: takeState({ takeId: 1, phase: "transcribing", revision: 1 }) };
  id("takeImport").click();
  await settle();
  assert.deepEqual(calls.filter(c => c.name === "mediaCommand").map(c => c.params[0].action), ["choose", "import"]);
  assert.equal(id("takePhase").textContent, "Transcribing");
  takeEvent(readyTake({ takeId: 1, wetPlayback: true }));
  assert.equal(id("takeWav").textContent, "Save dry WAV");
  assert.match(id("takeSource").textContent, /Recorded tone/);
});

test("Part defaults to original for recording and audio, and single-string bypasses an explicit choice", async t => {
  const { id, calls, replies, takeEvent } = await openStudio(t, "standalone", false, takeState(), { guitarIsolation: true });
  id("tab-record").click();
  const part = id("takePart");
  assert.equal(part.value, "auto");
  assert.equal(part.labels[0].htmlFor, "takePart");
  assert.equal(part.getAttribute("aria-describedby"), "takeStringHint");
  assert.match(id("takeStringHint").textContent, /Original for audio/);
  assert.deepEqual(Array.from(part.options, item => item.textContent), ["Auto", "Lead + backing", "Guitar + backing", "Original"]);
  replies.takeCommand = takeState({ phase: "recording", revision: 1 });
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record" });
  assert.ok(part.parentElement.hidden);
  takeEvent(takeState({ revision: 2 }));
  change(part, "guitar");
  assert.match(id("takeStringHint").textContent, /including chords/);
  replies.takeCommand = takeState({ phase: "recording", revision: 3, part: "guitar" });
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record", part: "guitar" });
  takeEvent({ revision: 4, phase: "transcribing" });
  assert.match(id("takeHint").textContent, /Isolating guitar.*chords/);
  takeEvent(takeState({ revision: 5 }));
  change(id("takeSingleString"), "2");
  assert.ok(part.disabled);
  replies.takeCommand = takeState({ phase: "recording", revision: 6, singleString: 2 });
  id("takeRecord").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "record", singleString: 2 });
  takeEvent(takeState({ revision: 7 }));
  assert.equal(part.disabled, false);
  assert.equal(part.value, "guitar");
  change(part, "auto");
  replies.mediaCommand = { ok: true, video: false, take: takeState({ phase: "transcribing", revision: 8 }) };
  id("takeImport").click();
  await settle();
  assert.equal("part" in calls.filter(c => c.name === "mediaCommand").at(-1).params[0], false);
});

test("Review explains Auto before sending an imported movie for lead transcription", async t => {
  const { id, doc, calls, replies } = await openStudio(t, "standalone", false, takeState(), { guitarIsolation: true });
  id("tab-record").click();
  doc.defaultView.URL.createObjectURL = () => "blob:clip";
  doc.defaultView.URL.revokeObjectURL = () => {};
  replies.mediaCommand = { ok: true, video: true, name: "Solo.mp4", bytes: 1, data: "AA==", mime: "video/mp4" };
  id("takeImport").click();
  await settle();
  assert.match(id("takeMediaNote").textContent, /Auto isolates the lead.*For chords, choose Guitar \+ backing/);
  assert.equal(id("takePart").disabled, false);
  replies.mediaCommand = { ok: true, take: takeState({ phase: "transcribing", revision: 1, part: "lead" }) };
  id("takeTranscribe").click();
  await settle();
  const request = calls.filter(c => c.name === "mediaCommand").at(-1).params[0];
  assert.equal(request.action, "import");
  assert.equal(request.part, "lead");
  assert.match(id("takeHint").textContent, /lead guitar.*one note at a time/);
  assert.equal(id("takeHint").textContent, id("tabCaption").textContent);
});

test("New camera take parks the previous take and only enables preview after a successful switch", async t => {
  const bank = { takes: [{ id: 1, name: "Solo", dirty: true, durationSec: 3.5 }], canAddTake: true };
  const { id, doc, calls, replies, takeEvent } = await openStudio(t, "standalone", false, takeState());
  doc.defaultView.URL.createObjectURL = () => "blob:clip";
  doc.defaultView.URL.revokeObjectURL = () => {};
  replies.mediaCommand = { ok: true, camera: true, bytes: 1, data: "AA==", mime: "video/mp4" };
  const clip = readyTake({ ...bank, takeId: 1, hasVideo: true });
  takeEvent(clip);
  await settle();
  id("tab-tablature").click();
  const actions = () => calls.filter(c => c.name === "mediaCommand").map(c => c.params[0].action);
  assert.equal(id("takeCameraAgain").hidden, false);
  replies.takeCommand = { ...clip, revision: 5, error: "Can't add another take." };
  id("takeCameraAgain").click();
  await settle();
  assert.deepEqual(actions(), ["info", "chunk"]);
  replies.takeCommand = takeState({ ...bank, takeId: 0, revision: 6 });
  replies.mediaCommand = { ok: true, ready: true };
  id("takeCameraAgain").click();
  await settle();
  assert.deepEqual(lastRequest(calls), { action: "selectTake", takeId: 0, expectedTakeId: 1 });
  assert.deepEqual(actions(), ["info", "chunk", "enable", "preview"]);
  assert.equal(id("workspace-record").hidden, false);
  assert.equal(id("recordTakePicker").value, "0");
  assert.match(id("recordTakePicker").options[0].textContent, /Solo/);
  assert.equal(id("takeCamera").getAttribute("aria-pressed"), "true");
  assert.equal(id("takeRecord").disabled, false);
});
