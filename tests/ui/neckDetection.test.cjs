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
