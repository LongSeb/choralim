// SPDX-License-Identifier: Apache-2.0
// JSDOM tests read scripts as strings and eval them in fresh VM contexts.
// Redirect those reads only, and share counters across all realms per test file.
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const dir = process.env.CHORALIM_COVERAGE;
const scripts = JSON.parse(fs.readFileSync(path.join(dir, "scripts.json"), "utf8"));
const read = fs.readFileSync;
fs.readFileSync = function (file, ...args) {
  const source = typeof file === "string" && scripts[path.resolve(file)];
  return read(source || file, ...args);
};

const hits = {};
const create = vm.createContext;
vm.createContext = function (sandbox = {}, ...args) {
  sandbox.__coverage__ = hits;
  return create(sandbox, ...args);
};
const run = vm.runInNewContext;
vm.runInNewContext = function (code, sandbox = {}, ...args) {
  sandbox.__coverage__ = hits;
  const result = run(code, sandbox, ...args);
  // The neck worker tests serialize functions into the Node realm. Bring
  // along Istanbul's counter accessors so these calls still hit the source.
  for (const key of Object.keys(sandbox)) {
    if (key.startsWith("cov_") && typeof sandbox[key] === "function") globalThis[key] = sandbox[key];
  }
  return result;
};
process.on("exit", () => {
  if (Object.keys(hits).length) fs.writeFileSync(path.join(dir, process.pid + ".hits.json"), JSON.stringify(hits));
});
