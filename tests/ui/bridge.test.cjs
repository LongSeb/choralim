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
async function openStudio(t, mode, manualFrames = false) {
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
  const calls = [];
  const listeners = new Map();
  const replies = {
    getInitialState: { mode, deviceOpen: true, theme: "royal-purple", sampleRate: 48000, bufferSize: 128 },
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
  window.eval(readUI("src/bridge.js"));
  await settle();
  const doc = window.document;
  return { doc, finishPluck, id: key => doc.getElementById(key), calls, replies, calibration: listeners.get("calibration"),
    telemetry: listeners.get("telemetry"), state: listeners.get("state") };
}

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
  assert.equal(id("tapALockLabel").textContent, "No input");
  state({ analysisWorkerRunning: true });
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
