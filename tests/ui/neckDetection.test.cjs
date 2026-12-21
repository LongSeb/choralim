// SPDX-License-Identifier: Apache-2.0
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

// Exercise precisely the functions serialized into the WebView worker.
const context = { window: {} };
for (const script of ["neckLocator", "neckDetection"]) {
  const file = path.join(__dirname, "../../ui/src", script + ".js");
  vm.runInNewContext(fs.readFileSync(file, "utf8"), context);
}
const locate = vm.runInThisContext("(" + context.window.ChoralimNeckStrips + ")");
const fit = vm.runInThisContext("(" + context.window.ChoralimFitNeck + ")");

function render(angle, reverse = false, occlusion = false, regular = false) {
  const width = 720,
    height = 500,
    gray = new Uint8Array(width * height);
  const u = Math.cos(angle),
    v = Math.sin(angle);
  const frets = Array.from({ length: 21 }, (_, i) =>
    regular ? 20 * i - 215 : 640 * (1 - 2 ** (-i / 12)) - 215
  );
  function project(x, y) {
    const dx = x - width / 2,
      dy = y - height / 2;
    return [dx * u + dy * v, dy * u - dx * v];
  }
  for (let y = 0; y < height; y++)
    for (let x = 0; x < width; x++) {
      const [t, s] = project(x, y);
      let value = 130;
      if (Math.abs(s) < 23 && t > -220 && t < 230) {
        value = 40;
        if (Math.abs(((s + 30) % 8) - 4) < 0.8) value = 85;
        if (frets.some(f => Math.abs(t - f) < 1.35)) value = 225;
        if (occlusion && t < 15 && t > -50) value = 140;
      }
      gray[y * width + x] = reverse ? 255 - value : value;
    }
  const neck = fit(gray, width, height, locate(gray, width, height));
  return { neck, frets, along: p => project(p.x * width, p.y * height)[0] };
}

test("Automatic neck detection recovers wire spacing, orientation and a partially covered neck", () => {
  for (const options of [[0], [0.35], [0.27, true], [0.25, false, true], [2.65]]) {
    const { neck, frets, along } = render(...options);
    assert.ok(neck, "expected geometry at angle " + options[0]);
    const { points, wires, firstFret, lastFret } = neck;
    assert.ok(lastFret - firstFret >= 16);
    assert.equal(wires.length, lastFret - firstFret + 1);
    assert.equal(wires[0], 0);
    assert.equal(wires.at(-1), 1);
    assert.ok(wires.every((x, i) => !i || x > wires[i - 1]));
    assert.ok(Math.abs(along(points[0]) - frets[firstFret]) < 4);
    assert.ok(Math.abs(along(points[2]) - frets[lastFret]) < 4);
    assert.ok(points[0].y > points[1].y);
    assert.ok(points[2].y > points[3].y);
  }
});

test("Blank frames, uniform slats and invalid image buffers cannot provide a neck", () => {
  assert.deepEqual(locate(new Uint8Array(512 * 384), 512, 384), []);
  assert.deepEqual(locate(new Uint8Array(10), 1024, 1024), []);
  assert.equal(fit(new Uint8Array(0), 0, 0, []), null);
  assert.equal(render(0, false, false, true).neck, null);
});

// Exercise the public scan path, including seeking and cleanup, with
// deterministic worker responses. The actual worker fit is tested above.
function candidate(score, y = 0.6, firstFret = 4) {
  const x = fret => 0.1 + 0.04 * fret;
  const lastFret = 18;
  return {
    score,
    firstFret,
    lastFret,
    points: [firstFret, lastFret].flatMap(fret => [
      { x: x(fret), y: y + 0.035 },
      { x: x(fret), y: y - 0.035 }
    ]),
    wires: Array.from({ length: lastFret - firstFret + 1 }, (_, i) => i / (lastFret - firstFret))
  };
}

async function scan(responses, { duration = 19, current = false, abortAfter } = {}) {
  const times = [];
  const controller = new AbortController();
  let terminated = false;
  let released = false;
  const video = Object.assign(new EventTarget(), {
    duration,
    videoWidth: 9,
    videoHeight: 16,
    readyState: 2,
    removeAttribute() {},
    load() {
      released = true;
    }
  });
  Object.defineProperties(video, {
    src: { set: () => video.dispatchEvent(new Event("loadedmetadata")) },
    currentTime: {
      set(time) {
        times.push(time);
        video.dispatchEvent(new Event("seeked"));
      }
    }
  });
  const media = { src: "blob:review", currentTime: 7, videoWidth: 9, videoHeight: 16 };
  const document = {
    createElement(tag) {
      return tag === "video"
        ? video
        : {
            getContext: () => ({ drawImage() {}, getImageData: () => ({ data: new Uint8Array(9 * 16 * 4) }) })
          };
    }
  };
  class Worker {
    postMessage() {
      if (times.length === abortAfter) controller.abort();
      else this.onmessage({ data: responses.shift() || null });
    }
    terminate() {
      terminated = true;
    }
  }
  const window = { ChoralimNeckStrips: locate };
  vm.runInNewContext(fs.readFileSync(path.join(__dirname, "../../ui/src/neckDetection.js"), "utf8"), {
    window,
    Worker,
    document,
    URL,
    Blob,
    AbortController,
    setTimeout,
    clearTimeout
  });
  const hit = await window.ChoralimDetectNeck(media, { current, signal: controller.signal });
  assert.equal(media.currentTime, 7);
  assert.equal(terminated, true);
  assert.equal(released, !current);
  return { hit, times };
}

test("Movie scans prefer repeatable wires to a higher scoring opening distraction", async () => {
  const { hit, times } = await scan([candidate(16, 0.1), candidate(13), candidate(15, 0.62, 7)]);
  assert.deepEqual(times, [0.1, 2, 4]);
  assert.equal(hit.timeSec, 4);
  assert.equal(hit.score, 15);
  assert.equal(hit.firstFret, 7);
  assert.equal(hit.points[0].y, 0.62 + 0.035);
});

test("An obscured opening gets two later chances within the clip", async () => {
  const { hit, times } = await scan([null, null, null, candidate(8), candidate(9)]);
  assert.deepEqual(times, [0.1, 2, 4, 9, 14]);
  assert.equal(hit.timeSec, 14);
  const recovered = await scan([null, null, candidate(8), candidate(9)], { duration: 3 });
  assert.deepEqual(recovered.times, [0.1, 0.75, 1.5, 2]);
  assert.equal(recovered.hit.timeSec, 2);
});

test("Weak unrelated grids need corroboration, a clear isolated view does not", async () => {
  assert.equal((await scan([candidate(7), candidate(8, 0.2), null, null, null])).hit, null);
  const flipped = candidate(8);
  flipped.points.push(...flipped.points.splice(0, 2));
  assert.equal((await scan([candidate(7), flipped])).hit, null);
  assert.equal((await scan([null, candidate(15), null, null, null])).hit.timeSec, 2);
  assert.equal((await scan([])).hit, null);
});

test("Very short clips never seek into an adjacent end frame for corroboration", async () => {
  const { hit, times } = await scan([], { duration: 0.25 });
  assert.equal(hit, null);
  assert.deepEqual(times, [0.025, 0.0625, 0.125]);
});

test("Find on the displayed frame never seeks or requires a second view", async () => {
  const { hit, times } = await scan([candidate(7)], { current: true });
  assert.deepEqual(times, []);
  assert.equal(hit.timeSec, 7);
});

test("Cancellation during fallback discards the earlier estimate and releases the decoder", async () => {
  const { hit, times } = await scan([candidate(13)], { abortAfter: 4 });
  assert.deepEqual(times, [0.1, 2, 4, 9]);
  assert.equal(hit, null);
});
