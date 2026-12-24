// SPDX-License-Identifier: Apache-2.0
// npm run coverage. Instrument once, including files no test currently loads.
const fs = require("node:fs");
const path = require("node:path");
const { spawnSync } = require("node:child_process");
const { createInstrumenter } = require("istanbul-lib-instrument");
const { createCoverageMap } = require("istanbul-lib-coverage");
const { createContext } = require("istanbul-lib-report");
const reports = require("istanbul-reports");

const root = path.resolve(__dirname, "../..");
const dir = path.join(__dirname, ".cache/coverage");
const temp = fs.mkdtempSync(path.join(require("node:os").tmpdir(), "choralim-ui-"));
const map = createCoverageMap({});
const scripts = {};
try {
  const instrumenter = createInstrumenter({ coverageGlobalScope: "globalThis", coverageGlobalScopeFunc: false });
  const ui = path.join(root, "ui/src");
  const files = fs.readdirSync(ui, { recursive: true }).filter(file => file.endsWith(".js"))
    .map(file => path.join(ui, file));
  files.push(path.join(root, "plugin/insert.js"));
  for (const file of files) {
    const output = path.join(temp, Object.keys(scripts).length + ".js");
    fs.writeFileSync(output, instrumenter.instrumentSync(fs.readFileSync(file, "utf8"), file));
    scripts[file] = output;
    map.addFileCoverage(instrumenter.lastFileCoverage());
  }
  fs.writeFileSync(path.join(temp, "scripts.json"), JSON.stringify(scripts));
  const run = spawnSync(process.execPath, ["--require", "./coverage-preload.cjs", "--test", ...process.argv.slice(2)], {
    cwd: __dirname, stdio: "inherit", env: { ...process.env, CHORALIM_COVERAGE: temp }
  });
  if (run.error) throw run.error;
  process.exitCode = run.status ?? 1;
  for (const file of fs.readdirSync(temp).filter(name => name.endsWith(".hits.json"))) {
    map.merge(JSON.parse(fs.readFileSync(path.join(temp, file), "utf8")));
  }
  const context = createContext({ dir, coverageMap: map });
  for (const type of ["text", "html", "json", "json-summary", "lcovonly"]) {
    reports.create(type, { projectRoot: root, maxCols: 110 }).execute(context);
  }
  const { covered, total, pct } = map.getCoverageSummary().lines;
  console.log(`UI line coverage ${covered}/${total} (${pct}%). Report: ${dir}/index.html`);
  if (!covered) process.exitCode = 1;
} finally {
  fs.rmSync(temp, { recursive: true, force: true });
}
