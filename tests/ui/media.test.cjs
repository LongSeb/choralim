// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { JSDOM } = require("jsdom");

const script = fs.readFileSync(path.join(__dirname, "../../ui/src/media.js"), "utf8");
const empty = { phase: "empty", takeId: 0 };
const ready = { phase: "ready", takeId: 4, hasVideo: true };
const line = { x0: 0.1, y0: 0.3, x12: 0.7, y12: 0.4 };
const clip = { ok: true, video: true, bytes: 5, mime: "video/mp4", name: "Study.mp4" };
const chunk = (...bytes) => ({ ok: true, data: Buffer.from(bytes).toString("base64") });
const settle = () => new Promise(resolve => setImmediate(resolve));

function studio(t, respond, options = {}) {
  const { window } = new JSDOM(`
    <div id="takeTransport"><div class="take-controls">
      <button id="takeRecord">Record</button><div class="take-clock"></div>
    </div></div>`, { runScripts: "outside-only" });
  t.after(() => window.close());
  const el = id => window.document.getElementById("take" + id);
  const calls = [], videos = [], frames = [], announcements = [], updates = [];
  let state = empty, busy = false, string = 0, mode = "pitch", neck = line, timer;
  window.setTimeout = (callback, delay) => { timer = { callback, delay }; return timer; };
  window.clearTimeout = token => { if (timer === token) timer = null; };
  window.Blob = Blob;
  window.HTMLDialogElement.prototype.showModal = function () { this.open = true; };
  window.HTMLDialogElement.prototype.close = function () {
    this.open = false;
    this.dispatchEvent(new window.Event("close"));
  };
  window.eval(script);

  function render(take = state, locked = busy, selected = string) {
    state = take;
    busy = locked;
    string = selected;
    media.render(take, locked, selected);
    el("Record").disabled = media.blocked();
  }

  const media = window.ChoralimMedia({
    async invoke(request) {
      calls.push({ ...request });
      return respond(request);
    },
    update(take) { updates.push(take); render(take); },
    announce(message) { announcements.push(message); },
    layouts: { mode: () => mode, show(value) { mode = value; } },
    view: {
      video(...args) { videos.push(args); },
      preview(frame) { frames.push(frame); },
      detecting: options.detecting,
      neck() { return neck; }
    },
    capabilities: { camera: true, video: true, tracking: true, ...options },
    newCameraTake: options.newCameraTake,
    refresh: () => render()
  });
  render();
  return {
    ...media, render, window, el, calls, videos, frames, announcements, updates,
    mark(value) { neck = value; },
    async attach(content, size = Buffer.byteLength(content), name = "hand.json") {
      const input = el("Annotations");
      const text = typeof content === "function" ? content : async () => content;
      Object.defineProperty(input, "files", { configurable: true, value: [{ name, size, text }] });
      input.dispatchEvent(new window.Event("change", { bubbles: true }));
      await settle();
    },
    mode: () => mode, timer: () => timer, actions: () => calls.map(c => c.action),
    async tick() {
      assert.equal(timer.delay, 100);
      const { callback } = timer;
      timer = null;
      callback();
      await settle();
    },
    async click(id) { el(id).click(); await settle(); }
  };
}

function movieStudio(t, options, info = {}) {
  return studio(t, ({ action }) => {
    if (action === "choose") return clip;
    if (action === "chunk") return chunk(1, 2, 3, 4, 5);
    if (action === "import") return { ok: true, take: ready };
    if (action === "info") return { ...clip, ...info };
    if (action === "reviewKey") return { ok: true, available: true };
    return { ok: true, ready: true };
  }, { openAIModel: "test-model", openAIAvailable: true, ...options });
}

test("Movie review can keep chords or use original audio, and always honors a single string", async t => {
  for (const [choice, string, expected] of [["guitar", 0, "guitar"], ["original", 0], ["auto", 2], ["lead", 3]]) {
    const ui = movieStudio(t, { guitarIsolation: true });
    await ui.click("Import");
    const part = ui.el("Part");
    part.value = choice;
    part.dispatchEvent(new ui.window.Event("change"));
    ui.render(empty, false, string);
    assert.equal(part.disabled, !!string);
    if (choice === "guitar") assert.match(ui.el("MediaNote").textContent, /including chords/);
    if (choice === "original") assert.match(ui.el("MediaNote").textContent, /without separating/);
    if (string) assert.doesNotMatch(ui.el("MediaNote").textContent, /isolate/i);
    await ui.click("Transcribe");
    assert.deepEqual(ui.calls[2], { action: "import", singleString: string, neck: line, ...(expected ? { part: expected } : {}) });
  }
});

test("Camera recordings use original audio on Auto and can opt in to lead isolation", async t => {
  const ui = movieStudio(t, { guitarIsolation: true });
  await ui.click("Camera");
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line });
  ui.el("Part").value = "lead";
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line, part: "lead" });
  ui.render(empty, false, 1);
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line });
});

test("OpenAI review needs a model and per-movie consent, with no manual mapping required", async t => {
  const legacy = movieStudio(t, { openAIModel: undefined });
  await legacy.click("Import");
  assert.equal(legacy.el("OpenAI"), null);

  const ui = movieStudio(t, { tracking: false }, { review: "OpenAI reviewed 8 frames.", warning: "Partial tracking" });
  assert.equal(ui.el("OpenAI").hidden, true);
  ui.mark(null);
  await ui.click("Import");
  assert.equal(ui.el("OpenAI").hidden, false);
  await ui.click("OpenAI");
  const dialog = ui.window.document.querySelector("dialog[open]");
  for (const phrase of ["Study.mp4", "32 JPEG frames", "fretboard coordinates", "directly to the OpenAI API",
    "test-model", "faces", "No audio", "API charges"]) assert.ok(dialog.textContent.includes(phrase), phrase);
  assert.equal(ui.el("ReviewOff").checked, true);
  await ui.click("ReviewAPI");
  await ui.click("ReviewCancel");
  await ui.click("OpenAI");
  assert.equal(ui.el("ReviewAPI").checked, false);
  await ui.click("ReviewAPI");
  await ui.click("ReviewApply");
  assert.match(ui.el("MediaNote").textContent, /send frames to OpenAI/);
  assert.deepEqual(ui.actions(), ["choose", "chunk"]);
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls[2], { action: "import", singleString: 0, neck: null, openAI: true });
  assert.match(ui.announcements.at(-1), /OpenAI reviewed 8 frames.*Partial tracking/);
  assert.equal(ui.el("OpenAI").hidden, true);

  ui.render(empty);
  await ui.click("Import");
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls.filter(c => c.action === "import").at(-1), { action: "import", singleString: 0, neck: null });
});

test("Without an API key, local observations still import with the current manual mapping", async t => {
  const ui = movieStudio(t, { openAIAvailable: false });
  await ui.click("Import");
  await ui.click("OpenAI");
  assert.equal(ui.el("ReviewAPI").disabled, true);
  assert.match(ui.window.document.querySelector("dialog").textContent, /OPENAI_API_KEY/);
  const annotations = [{ timeSec: 0.1, contacts: [{ finger: 1, fret: 5, stringNumber: 2, confidence: 0.9 }] }];
  await ui.attach(JSON.stringify(annotations), 2 * 1024 * 1024);
  await ui.click("ReviewApply");
  assert.match(ui.el("MediaNote").textContent, /Local annotations.*hand.json/);
  assert.deepEqual(ui.actions(), ["choose", "chunk"]);
  await ui.click("Transcribe");
  assert.deepEqual(JSON.parse(JSON.stringify(ui.calls[2])), { action: "import", singleString: 0, neck: line, annotations });
});

test("A local file replaces API consent and supplies a neck map only for its own import", async t => {
  const ui = movieStudio(t);
  await ui.click("Import");
  await ui.click("OpenAI");
  await ui.click("ReviewAPI");
  await ui.click("ReviewApply");
  await ui.click("OpenAI");
  const neck = { ...line, x0: 0.25 };
  await ui.attach(JSON.stringify({ neck, observations: [] }));
  assert.equal(ui.el("ReviewAPI").checked, false);
  await ui.click("ReviewApply");
  await ui.click("Transcribe");
  assert.deepEqual(JSON.parse(JSON.stringify(ui.calls[2])), { action: "import", singleString: 0, neck, annotations: [] });
  ui.render(empty);
  await ui.click("Camera");
  assert.equal(ui.el("OpenAI").hidden, true);
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line });
});

test("Invalid files block Apply and oversized files are rejected before reading", async t => {
  const ui = movieStudio(t);
  await ui.click("Import");
  await ui.click("OpenAI");
  let reads = 0;
  for (const size of [0, -1, NaN, 2 * 1024 * 1024 + 1]) {
    await ui.attach(() => { reads++; return "[]"; }, size);
    assert.equal(ui.el("ReviewApply").disabled, true);
    assert.match(ui.window.document.querySelector('[role="status"]').textContent, /2 MiB/);
  }
  assert.equal(reads, 0);
  for (const content of ["{", "null", "{}", '{"observations":42}', '{"observations":[],"neck":[]}']) {
    await ui.attach(content);
    assert.equal(ui.el("ReviewApply").disabled, true);
  }
  await ui.click("ReviewOff");
  await ui.click("ReviewApply");
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls[2], { action: "import", singleString: 0, neck: line });
});

test("Review can be turned off or discarded before Transcribe without carrying over consent", async t => {
  const ui = movieStudio(t);
  for (const discard of [true, false]) {
    await ui.click("Import");
    await ui.click("OpenAI");
    assert.equal(ui.el("ReviewOff").checked, true);
    await ui.click("ReviewAPI");
    await ui.click("ReviewApply");
    if (discard) await ui.click("CancelImport");
  }
  await ui.click("OpenAI");
  assert.equal(ui.el("ReviewAPI").checked, true);
  await ui.click("ReviewOff");
  await ui.click("ReviewApply");
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls.filter(c => c.action === "import"), [{ action: "import", singleString: 0, neck: line }]);
});

test("Replacing a file or leaving movie review invalidates unfinished reads", async t => {
  const ui = movieStudio(t);
  await ui.click("Import");
  await ui.click("OpenAI");
  let finish, late;
  await ui.attach(() => new Promise(resolve => { finish = resolve; }), 2);
  assert.equal(ui.el("ReviewApply").disabled, true);
  await ui.attach("[]", 2, "current.json");
  finish("{}");
  await settle();
  assert.equal(ui.el("ReviewApply").disabled, false);
  assert.match(ui.window.document.querySelector('[role="status"]').textContent, /current.json/);
  await ui.attach(() => new Promise(resolve => { late = resolve; }), 2);
  ui.render({ phase: "ready", takeId: 9, hasVideo: false });
  await settle();
  assert.equal(ui.window.document.querySelector("dialog[open]"), null);
  ui.render(empty);
  await ui.click("Import");
  late("[]");
  await settle();
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls.find(c => c.action === "import"), { action: "import", singleString: 0, neck: line });
});

test("Audio-only sessions issue no media requests until Import and never request video data", async t => {
  const result = { phase: "transcribing", takeId: 2 };
  const ui = studio(t, ({ action }) => action === "choose" ? { ok: true, video: false } :
    { ok: true, take: result }, { camera: false, video: false });
  ui.render({ phase: "recording", takeId: 1 });
  ui.render({ phase: "ready", takeId: 1, hasVideo: false });
  ui.render(empty, true);
  assert.equal(ui.el("Import").disabled, true);
  assert.equal(ui.el("Camera").hidden, true);
  assert.deepEqual({ ...ui.recordFields() }, {});
  assert.deepEqual(ui.calls, []);
  ui.render(empty, false, 6);
  await ui.click("Import");
  assert.deepEqual(ui.calls, [{ action: "choose" }, { action: "import", singleString: 6, neck: null }]);
  assert.deepEqual(ui.updates, [result]);
  assert.deepEqual(ui.videos, []);
  assert.equal(ui.blocked(), false);
  assert.ok(ui.el("Import").closest("[hidden]"));
});

test("The chooser blocks Record and releases it on cancellation, failure and retry", async t => {
  let resolve;
  const ui = studio(t, () => new Promise(done => { resolve = done; }));
  await ui.click("Import");
  assert.equal(ui.el("Record").disabled, true);
  resolve({ cancelled: true });
  await settle();
  assert.equal(ui.el("Record").disabled, false);
  await ui.click("Import");
  resolve({ error: "Unsupported file" });
  await settle();
  assert.equal(ui.el("MediaNote").textContent, "Unsupported file");
  assert.equal(ui.blocked(), false);
  assert.deepEqual(ui.actions(), ["choose", "choose"]);
});

test("Review assembles exact bytes and passes the current string and optional neck on Transcribe", async t => {
  const ui = studio(t, ({ action, offset }) => {
    if (action === "choose") return clip;
    if (action === "chunk") return offset ? chunk(255, 1, 3) : chunk(0, 128);
    return { ok: true, take: { phase: "transcribing", takeId: 4 } };
  });
  await ui.click("Import");
  assert.deepEqual(ui.calls.slice(1), [
    { action: "chunk", takeId: 0, offset: 0 }, { action: "chunk", takeId: 0, offset: 2 }
  ]);
  assert.equal(ui.mode(), "split");
  const [[blob]] = ui.videos;
  assert.equal(blob.type, clip.mime);
  assert.deepEqual([...new Uint8Array(await blob.arrayBuffer())], [0, 128, 255, 1, 3]);
  assert.equal(ui.el("Record").disabled, true);
  assert.match(ui.el("MediaNote").textContent, /Study.mp4.*Check the detected frets/);
  assert.equal(ui.window.document.activeElement, ui.el("Transcribe"));
  ui.render(empty, false, 3);
  await ui.click("Transcribe");
  assert.deepEqual(ui.calls.at(-1), { action: "import", singleString: 3, neck: line });
  assert.equal(ui.videos.at(-1)[0], null);
  assert.equal(ui.blocked(), false);
});

test("Cancelling during transfer invalidates late chunks, even before native discard completes", async t => {
  let read, discarded;
  const ui = studio(t, ({ action }) => {
    if (action === "choose") return clip;
    if (action === "discard") return new Promise(done => { discarded = done; });
    return new Promise(done => { read = done; });
  });
  await ui.click("Import");
  await ui.click("CancelImport");
  read(chunk(1));
  await settle();
  discarded({ ok: true });
  await settle();
  assert.deepEqual(ui.actions(), ["choose", "chunk", "discard"]);
  assert.deepEqual(ui.videos, []);
  assert.equal(ui.blocked(), false);
});

test("A broken transfer releases the chosen file. Review can then be cancelled without importing", async t => {
  let first = true;
  const ui = studio(t, ({ action }) => {
    if (action === "choose") return clip;
    if (action === "chunk") return first ? chunk() : chunk(1, 2, 3, 4, 5);
    return { ok: true };
  }, { tracking: false });
  await ui.click("Import");
  assert.match(ui.el("MediaNote").textContent, /Incomplete/);
  assert.equal(ui.blocked(), false);
  first = false;
  await ui.click("Import");
  assert.doesNotMatch(ui.el("MediaNote").textContent, /Map two frets/);
  await ui.click("CancelImport");
  assert.equal(ui.mode(), "pitch");
  assert.equal(ui.videos.at(-1)[0], null);
  assert.equal(ui.window.document.activeElement, ui.el("Import"));
  assert.deepEqual(ui.actions(), ["choose", "chunk", "discard", "choose", "chunk", "discard"]);
});

test("Camera requires a click and a ready frame. Preview continues while recording and ends at transcription", async t => {
  let index = 0;
  const ui = studio(t, ({ action }) => action === "preview" ?
    { ok: true, ready: ++index > 1, jpeg: "frame" + index } : { ok: true });
  assert.deepEqual(ui.calls, []);
  assert.equal(ui.el("Camera").getAttribute("aria-pressed"), "false");
  await ui.click("Camera");
  assert.equal(ui.el("Camera").getAttribute("aria-pressed"), "true");
  assert.equal(ui.el("Record").disabled, true);
  assert.deepEqual({ ...ui.recordFields() }, {});
  await ui.tick();
  assert.equal(ui.blocked(), false);
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line });
  ui.render({ phase: "recording", takeId: 4 });
  await ui.tick();
  assert.deepEqual(ui.frames, ["frame1", "frame2", "frame3"]);
  ui.render({ phase: "transcribing", takeId: 4 });
  assert.ok(!ui.timer());
  assert.deepEqual({ ...ui.recordFields() }, {});
  assert.deepEqual(ui.actions(), ["enable", "preview", "preview", "preview"]);
  assert.equal(ui.videos.at(-1)[0], null);
});

test("Manual camera off drops a preview already in flight and does not restart polling", async t => {
  let resolve;
  const ui = studio(t, ({ action }) => action === "preview" ?
    new Promise(done => { resolve = done; }) : { ok: true });
  await ui.click("Camera");
  await ui.click("Camera");
  resolve({ ok: true, ready: true, jpeg: "late" });
  await settle();
  assert.deepEqual(ui.actions(), ["enable", "preview", "disable"]);
  assert.deepEqual(ui.frames, []);
  assert.ok(!ui.timer());
  assert.equal(ui.mode(), "pitch");
  assert.equal(ui.blocked(), false);
});

test("Camera failures are announced, allow retry and release the camera on a preview fault", async t => {
  let denied = true;
  const ui = studio(t, ({ action }) => {
    if (denied) return { error: "Permission denied" };
    if (action === "preview") throw new Error("Camera disconnected");
    return { ok: true };
  });
  await ui.click("Camera");
  assert.equal(ui.announcements.at(-1), "Permission denied");
  assert.equal(ui.blocked(), false);
  denied = false;
  await ui.click("Camera");
  assert.equal(ui.announcements.at(-1), "Camera disconnected");
  assert.equal(ui.blocked(), false);
  assert.deepEqual(ui.actions(), ["enable", "enable", "preview", "disable"]);
});

test("A ready camera movie loads once per take, keeps sync hints and can be saved separately", async t => {
  const hints = [{ timeSec: 0.05, fret: 5, confidence: 0.8 }];
  const ui = studio(t, ({ action }) => {
    if (action === "info") return { ...clip, camera: true, offsetSeconds: 0.19, hints, neck: line, warning: "Partial tracking" };
    if (action === "chunk") return chunk(1, 2, 3, 4, 5);
    return { ok: true };
  });
  ui.render(ready);
  ui.render(ready);
  await settle();
  ui.render({ ...ready, playing: true, revision: 19 });
  assert.deepEqual(ui.actions(), ["info", "chunk"]);
  assert.equal(ui.videos.length, 1);
  assert.deepEqual(ui.videos[0].slice(1), [0.19, hints, line]);
  assert.match(ui.el("MediaNote").textContent, /Session only.*without sound.*Partial tracking/);
  assert.equal(ui.el("SaveVideo").hidden, false);
  await ui.click("SaveVideo");
  assert.deepEqual(ui.calls.at(-1), { action: "saveVideo", takeId: 4 });
  ui.render({ ...ready, takeId: 5, hasVideo: false });
  assert.equal(ui.videos.at(-1)[0], null);
  assert.equal(ui.el("SaveVideo").hidden, true);
  assert.equal(ui.el("MediaNote").hidden, true);
});

test("Switching takes rejects stale chunks. Retry loads only the current movie", async t => {
  let oldRead, fail = true;
  const ui = studio(t, ({ action, takeId }) => {
    if (action === "info") return { ...clip, camera: false };
    if (takeId === 4) return new Promise(done => { oldRead = done; });
    if (fail) return { error: "Movie still closing" };
    return chunk(5, 4, 3, 2, 1);
  });
  ui.render(ready);
  await settle();
  ui.render({ ...ready, takeId: 8 });
  await settle();
  assert.equal(ui.el("RetryVideo").hidden, false);
  fail = false;
  await ui.click("RetryVideo");
  oldRead(chunk(1, 2));
  await settle();
  assert.equal(ui.videos.filter(([blob]) => blob).length, 1);
  assert.equal(ui.el("RetryVideo").hidden, true);
  assert.equal(ui.el("SaveVideo").hidden, true);
  assert.deepEqual(ui.calls.map(c => c.takeId), [4, 4, 8, 8, 8, 8]);
});

test("Video import can be retried with a new neck selection without reading the file again", async t => {
  let attempts = 0;
  const ui = studio(t, ({ action }) => {
    if (action === "choose") return clip;
    if (action === "chunk") return chunk(1, 2, 3, 4, 5);
    if (++attempts === 1) return { error: "Mark the neck again." };
    return { ok: true, take: { phase: "transcribing", takeId: 4 } };
  });
  await ui.click("Import");
  await ui.click("Transcribe");
  assert.match(ui.el("MediaNote").textContent, /Mark the neck again/);
  assert.equal(ui.el("Record").disabled, true);
  ui.mark(null);
  await ui.click("Transcribe");
  assert.deepEqual(ui.actions(), ["choose", "chunk", "import", "import"]);
  assert.equal(ui.calls.at(-1).neck, null);
  assert.equal(ui.blocked(), false);
});

test("Leaving the page releases live preview resources without disabling an active recording", async t => {
  for (const recording of [false, true]) {
    const ui = studio(t, () => ({ ok: true, ready: true, jpeg: "image" }));
    await ui.click("Camera");
    if (recording) ui.render({ phase: "recording", takeId: 4 });
    ui.window.dispatchEvent(new ui.window.Event("pagehide"));
    assert.equal(ui.actions().includes("disable"), !recording);
    assert.ok(!ui.timer());
    assert.equal(ui.videos.at(-1)[0], null);
  }
});

test("Native session key setup does not authorize a movie upload", async t => {
  const ui = movieStudio(t, { openAIAvailable: false, openAIKeyPrompt: true });
  await ui.click("Import");
  await ui.click("OpenAI");
  await ui.click("ReviewKey");
  assert.deepEqual(ui.calls.at(-1), { action: "reviewKey" });
  assert.equal(ui.el("ReviewAPI").disabled, false);
  assert.equal(ui.el("ReviewOff").checked, true);
  await ui.click("ReviewApply");
  await ui.click("Transcribe");
  assert.equal(ui.calls.find(r => r.action === "import").openAI, undefined);
});

test("New camera take keeps the previous recording and only opens preview after the switch", async t => {
  let resolve, requests = 0;
  const ui = movieStudio(t, { newCameraTake: () => {
    requests++;
    return new Promise(done => { resolve = done; });
  } }, { camera: true, neck: line });
  ui.render({ ...ready, canAddTake: true });
  await settle();
  assert.equal(ui.el("CameraAgain").hidden, false);
  await ui.click("CameraAgain");
  await ui.click("CameraAgain");
  assert.equal(requests, 1);
  assert.deepEqual(ui.actions(), ["info", "chunk"]);
  ui.render(empty);
  assert.equal(ui.blocked(), true);
  assert.equal(ui.el("Camera").disabled, true);
  resolve(true);
  await settle();
  assert.equal(ui.el("CameraAgain").hidden, true);
  assert.equal(ui.el("Camera").getAttribute("aria-pressed"), "true");
  assert.deepEqual(ui.actions(), ["info", "chunk", "enable", "preview"]);
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: line });
  assert.match(ui.el("MediaNote").textContent, /Neck map active/);
  ui.mark(null);
  await ui.tick();
  assert.doesNotMatch(ui.el("MediaNote").textContent, /Neck map active/);
  assert.deepEqual({ ...ui.recordFields() }, { camera: true, neck: null });
});

test("Only a fresh explicit camera request can start preview on an empty take", async t => {
  for (const outcome of ["import", "manual", "failed", "hidden", "busy", "full"]) {
    let requested = false;
    const ui = movieStudio(t, { newCameraTake: async () => {
      requested = true;
      if (outcome === "failed") return false;
      ui.render(empty);
      if (outcome === "hidden") ui.window.dispatchEvent(new ui.window.Event("pagehide"));
      return true;
    } }, { camera: outcome !== "import" });
    ui.render({ ...ready, canAddTake: outcome !== "full" }, outcome === "busy");
    await settle();
    if (outcome === "import") assert.equal(ui.el("CameraAgain").hidden, true);
    if (outcome === "manual") ui.render(empty);
    else await ui.click("CameraAgain");
    assert.equal(requested, outcome === "failed" || outcome === "hidden", outcome);
    assert.deepEqual(ui.actions(), ["info", "chunk"]);
    assert.equal(ui.blocked(), false);
  }
});


test("An immediate Transcribe waits for this movie's map, including custom wire spacing", async t => {
  let finish;
  const detection = new Promise(resolve => { finish = resolve; });
  const ui = movieStudio(t, { detecting: () => detection });
  ui.mark(null);
  await ui.click("Import");
  assert.equal(ui.videos[0][4], true);
  await ui.click("Transcribe");
  assert.deepEqual(ui.actions(), ["choose", "chunk"]);
  const map = { ...line, firstFret: 3, lastFret: 5, wires: [0, .63, 1] };
  ui.mark(map);
  finish();
  await settle();
  assert.equal(ui.calls[2].action, "import");
  assert.deepEqual(ui.calls[2].neck, map);
});

test("Local-only builds keep neck tracking and JSON review without a credential or network choice", async t => {
  const ui = movieStudio(t, { tracking: true, localAnnotations: true, openAIModel: undefined,
    openAIAvailable: false, openAIKeyPrompt: false });
  await ui.click("Import");
  assert.match(ui.announcements.at(-1), /On-device analysis.*No API key/);
  await ui.click("OpenAI");
  assert.equal(ui.el("ReviewAPI"), null);
  assert.equal(ui.el("ReviewKey"), null);
  assert.equal(ui.el("ReviewOff").checked, true);
  assert.ok(ui.el("ReviewLocal"));
  await ui.click("ReviewApply");
  await ui.click("Transcribe");
  assert.deepEqual(ui.actions(), ["choose", "chunk", "import", "info", "chunk"]);
  assert.deepEqual(ui.calls[2], { action: "import", singleString: 0, neck: line });
});
