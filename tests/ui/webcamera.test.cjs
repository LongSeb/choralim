// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const script = fs.readFileSync(path.join(__dirname, "../../ui/src/webcamera.js"), "utf8");
const empty = { phase: "empty", takeId: 0 };
const recording = { phase: "recording", takeId: 3, durationSec: 0.04, hasVideo: false };
const ready = { phase: "ready", takeId: 3, hasVideo: false };
const neck = { x0: 0, y0: 0.6, x12: 0.85, y12: 0.5 };

function studio(t) {
  const { window } = new JSDOM("", { runScripts: "outside-only" });
  const calls = [], requests = [], recorders = [], frames = [], timers = new Set();
  const track = { stops: 0, stop() { this.stops++; } };
  const stream = { getTracks: () => [track], getVideoTracks: () => [track], getAudioTracks: () => [] };
  window.navigator.mediaDevices = {
    async getUserMedia(options) { requests.push(options); return stream; }
  };
  const video = window.HTMLVideoElement.prototype;
  let playing;
  video.play = async function () { playing = this; };
  Object.defineProperties(video, {
    videoWidth: { value: 1280 }, videoHeight: { value: 720 }, readyState: { value: 2, writable: true }
  });
  const canvas = window.HTMLCanvasElement.prototype;
  canvas.getContext = () => ({ drawImage: (...args) => frames.push(args) });
  canvas.toDataURL = type => "data:" + type + ";base64,AAAA";
  window.setTimeout = (fn, delay) => {
    const token = { fn, delay };
    timers.add(token);
    return token;
  };
  window.clearTimeout = token => timers.delete(token);
  window.MediaRecorder = class {
    constructor(input, options) {
      this.stream = input;
      this.mimeType = options.mimeType;
      this.state = "inactive";
      this.stops = 0;
      recorders.push(this);
    }
    start(slice) { this.slice = slice; this.state = "recording"; }
    stop() { this.stops++; this.state = "inactive"; }
    data(...bytes) { this.ondataavailable?.({ data: new window.Blob([Uint8Array.from(bytes)]) }); }
    finish() { this.data(254, 255); this.onstop?.(); }
  };
  window.eval(script);
  const camera = window.ChoralimWebCamera(async request => { calls.push(request); return { native: true }; });
  t.after(() => { camera.dispose(); window.close(); });
  const command = (action, fields) => camera.invoke({ action, ...fields });
  async function start() {
    assert.equal((await command("enable")).ok, true);
    assert.equal((await command("preview")).ready, true);
    camera.recordFields({ camera: true, neck });
    camera.update(recording);
    return recorders.at(-1);
  }
  return { ...camera, command, start, calls, requests, recorders, frames, timers, track, stream, window,
    video: () => playing };
}

test("Only explicit enable accesses the camera. Native imports and native movies pass through intact", async t => {
  const ui = studio(t);
  assert.equal(ui.update(recording), recording);
  assert.equal(ui.update(ready), ready);
  const fields = { singleString: 6 };
  assert.equal(ui.recordFields(fields), fields);
  for (const action of ["choose", "import", "discard", "chunk", "info", "saveVideo", "other"]) {
    const request = { action, takeId: action === "chunk" ? 0 : 3, offset: 123 };
    assert.equal((await ui.invoke(request)).native, true);
    assert.equal(ui.calls.at(-1), request);
  }
  assert.equal((await ui.command("enable")).ok, false);
  assert.equal(ui.requests.length, 0);
  assert.equal(ui.recorders.length, 0);
});

test("A compact JPEG gates recording. Camera preview alone does not arm a native take", async t => {
  const ui = studio(t);
  await ui.command("enable");
  assert.equal(ui.requests[0].audio, false);
  assert.ok(ui.requests[0].video);
  assert.equal(ui.video().muted, true);
  ui.video().readyState = 1;
  assert.equal((await ui.command("preview")).ready, false);
  assert.equal(ui.frames.length, 0);
  ui.video().readyState = 2;
  assert.equal((await ui.command("preview")).jpeg, "AAAA");
  assert.deepEqual(ui.frames[0].slice(1), [0, 0, 480, 270]);
  ui.update(recording);
  assert.equal(ui.recorders.length, 0);
  assert.equal(ui.track.stops, 1);
  assert.equal(ui.video().srcObject, null);
});

test("Native start and stop run once. Info waits for the last bytes, including a fast ready transition", async t => {
  const ui = studio(t);
  await ui.command("enable");
  await ui.command("preview");
  const fields = Object.freeze({ singleString: 5, camera: true, neck });
  assert.deepEqual({ ...ui.recordFields(fields) }, { singleString: 5, neck });
  assert.equal(ui.recorders.length, 0);
  ui.update(recording);
  ui.update({ ...recording, durationSec: 0.6 });
  assert.equal(ui.recorders.length, 1);
  const [recorder] = ui.recorders;
  assert.equal(recorder.stream, ui.stream);
  assert.equal(recorder.slice, 1000);
  recorder.data(0, 128, 2);
  assert.equal((await ui.command("preview")).ready, true);
  ui.update({ phase: "transcribing", takeId: 3 });
  assert.equal(ui.update(ready).hasVideo, true);
  assert.equal(ready.hasVideo, false);
  assert.equal(recorder.stops, 1);
  assert.equal(ui.track.stops, 1);
  let resolved = false;
  const response = ui.command("info", { takeId: 3 }).then(info => { resolved = true; return info; });
  await Promise.resolve();
  assert.equal(resolved, false);
  recorder.finish();
  const info = await response;
  assert.ok(info.ok && info.video && info.camera);
  assert.equal(info.mime, "video/webm");
  assert.equal(info.bytes, 5);
  assert.equal(info.offsetSeconds, 0.04);
  assert.equal(info.neck, neck);
  assert.equal(info.hints.length, 0);
  for (const offset of [0, 2]) {
    const { data } = await ui.command("chunk", { takeId: 3, offset });
    assert.deepEqual([...Buffer.from(data, "base64")], [0, 128, 2, 254, 255].slice(offset));
  }
  for (const offset of [-1, 0.5, 5, "1", undefined])
    assert.equal((await ui.command("chunk", { takeId: 3, offset })).ok, false);
  assert.equal((await ui.command("chunk", { takeId: 0, offset: 0 })).native, true);
  assert.equal(ui.timers.size, 0);
});

test("An open alternate retains its video until the native roster drops it", async t => {
  const ui = studio(t);
  const recorder = await ui.start();
  ui.update(ready);
  recorder.finish();
  ui.update({ ...empty, takes: [{ id: 3 }] });
  assert.equal((await ui.command("info", { takeId: 3 })).ok, false);
  assert.equal(ui.update(ready).hasVideo, true);
  assert.equal((await ui.command("info", { takeId: 3 })).bytes, 2);
  ui.update({ ...empty, takes: [] });
  assert.equal(ui.update(ready).hasVideo, false);
  assert.equal((await ui.command("info", { takeId: 3 })).native, true);
});

test("Late permission results cannot revive a disabled or disposed preview", async t => {
  for (const action of ["disable", "dispose"]) {
    const ui = studio(t);
    let grant;
    ui.window.navigator.mediaDevices.getUserMedia = () => new Promise(resolve => { grant = resolve; });
    const pending = ui.command("enable");
    if (action === "disable") await ui.command("disable");
    else ui.dispose();
    grant(ui.stream);
    assert.equal((await pending).cancelled, true);
    assert.equal(ui.track.stops, 1);
    assert.equal(ui.video(), undefined);
  }
});

test("Missing APIs, denied permission and unexpected audio tracks fail before recording", async t => {
  const ui = studio(t);
  const devices = ui.window.navigator.mediaDevices;
  ui.window.navigator.mediaDevices = undefined;
  assert.match((await ui.command("enable")).error, /unavailable/);
  ui.window.navigator.mediaDevices = devices;
  devices.getUserMedia = async () => { throw new ui.window.DOMException("blocked", "NotAllowedError"); };
  assert.match((await ui.command("enable")).error, /Allow camera/);
  devices.getUserMedia = async () => ui.stream;
  ui.stream.getAudioTracks = () => [{}];
  assert.match((await ui.command("enable")).error, /video-only/);
  assert.equal(ui.track.stops, 1);
  assert.equal(ui.recorders.length, 0);
});

test("Encoder failure, disconnection and storage overflow leave native audio unchanged", async t => {
  for (const problem of ["error", "ended", "overflow"]) {
    const ui = studio(t);
    const recorder = await ui.start();
    if (problem === "error") recorder.onerror();
    if (problem === "ended") ui.track.onended();
    if (problem === "overflow") recorder.ondataavailable({ data: { size: 256 * 1024 * 1024 + 1 } });
    assert.equal(ui.track.stops, 1);
    assert.equal((await ui.command("preview")).ok, false);
    assert.equal(ui.update(recording).phase, "recording");
    recorder.finish();
    const take = ui.update(ready);
    if (problem === "ended") {
      assert.equal(take.hasVideo, true);
      assert.match((await ui.command("info", { takeId: 3 })).warning, /disconnected/);
    } else {
      assert.equal(take.hasVideo, false);
      assert.match(take.error, problem === "error" ? /failed/ : /256 MiB/);
    }
    assert.equal(ui.calls.length, 0);
    assert.equal(ui.timers.size, 0);
  }
});

test("A stalled recorder is bounded and disposal settles pending reads", async t => {
  for (const dispose of [true, false]) {
    const ui = studio(t);
    const recorder = await ui.start();
    recorder.data(1);
    const [limit] = ui.timers;
    assert.equal(limit.delay, 300000);
    limit.fn();
    assert.equal(ui.track.stops, 1);
    ui.update(ready);
    const pending = ui.command("info", { takeId: 3 });
    if (dispose) ui.dispose();
    else [...ui.timers][0].fn();
    assert.equal((await pending).ok, false);
    recorder.finish();
    assert.equal(ui.update(ready).hasVideo, false);
    assert.equal(ui.timers.size, 0);
  }
});

test("Save writes only on request and distinguishes cancellation from a completed write", async t => {
  const ui = studio(t);
  const recorder = await ui.start();
  ui.update(ready);
  recorder.finish();
  const writes = [];
  ui.window.showSaveFilePicker = async ({ suggestedName }) => {
    writes.push(suggestedName);
    return { createWritable: async () => ({
      write(blob) { writes.push(blob.size); }, close() { writes.push("closed"); }
    }) };
  };
  assert.equal((await ui.command("saveVideo", { takeId: 3 })).ok, true);
  assert.deepEqual(writes, ["Choralim Camera 3.webm", 2, "closed"]);
  ui.window.showSaveFilePicker = async () => { throw new ui.window.DOMException("cancelled", "AbortError"); };
  assert.equal((await ui.command("saveVideo", { takeId: 3 })).cancelled, true);
  let aborted = false;
  ui.window.showSaveFilePicker = async () => ({ createWritable: async () => ({
    write() { throw new Error("Disk full"); }, abort() { aborted = true; }
  }) });
  assert.match((await ui.command("saveVideo", { takeId: 3 })).error, /save/);
  assert.equal(aborted, true);
  delete ui.window.showSaveFilePicker;
  assert.match((await ui.command("saveVideo", { takeId: 3 })).error, /unavailable/);
  const downloads = [];
  ui.window.URL.createObjectURL = () => "blob:movie";
  ui.window.URL.revokeObjectURL = url => downloads.push(url);
  ui.window.HTMLAnchorElement.prototype.click = function () { downloads.push(this.download); };
  assert.equal((await ui.command("saveVideo", { takeId: 3 })).downloadRequested, true);
  ui.dispose();
  assert.deepEqual(downloads, ["Choralim Camera 3.webm", "blob:movie"]);
  assert.equal(ui.timers.size, 0);
});

test("The media controller loads a silent movie across chunk boundaries and releases it on close", async t => {
  const ui = studio(t);
  const { window } = ui;
  window.document.body.innerHTML = '<div id="takeTransport"><div class="take-controls"><div class="take-clock"></div></div></div>';
  window.eval(fs.readFileSync(path.join(__dirname, "../../ui/src/media.js"), "utf8"));
  let loaded, current = empty;
  const movie = new Promise(resolve => { loaded = resolve; });
  const media = window.ChoralimMedia({
    invoke: ui.invoke,
    announce() {},
    refresh: () => media.render(current, false, 0),
    layouts: { mode: () => "split" },
    view: { neck: () => null, preview() {}, video(blob) { if (blob) loaded(blob); } },
    capabilities: { camera: true, video: true }
  });
  function render(take) {
    current = ui.update(take);
    media.render(current, false, 0);
  }
  render(empty);
  window.document.getElementById("takeCamera").click();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(media.blocked(), false);
  assert.equal(media.recordFields().camera, true);
  assert.equal("camera" in ui.recordFields(media.recordFields()), false);
  render(recording);
  const [recorder] = ui.recorders;
  const size = 768 * 1024;
  recorder.ondataavailable({ data: new window.Blob([new Uint8Array(size)]) });
  render(ready);
  recorder.finish();
  const blob = await movie;
  assert.equal(blob.size, size + 2);
  assert.equal(blob.type, "video/webm");
  assert.equal(window.document.getElementById("takeSaveVideo").hidden, false);
  render(empty);
  assert.equal(window.document.getElementById("takeSaveVideo").hidden, true);
  assert.deepEqual(ui.calls, []);
});

test("A missing first frame times out. Page exit shuts down an active capture and ignores late data", async t => {
  const ui = studio(t);
  await ui.command("enable");
  const [startup] = ui.timers;
  startup.fn();
  assert.match((await ui.command("preview")).error, /preview/);
  assert.equal(ui.track.stops, 1);
  const recorder = await ui.start();
  ui.window.dispatchEvent(new ui.window.Event("pagehide"));
  recorder.finish();
  assert.equal(ui.track.stops, 2);
  assert.equal(recorder.stops, 1);
  assert.equal(ui.update(ready).hasVideo, false);
  assert.equal(ui.timers.size, 0);
});
