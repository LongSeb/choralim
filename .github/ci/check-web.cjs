// SPDX-License-Identifier: Apache-2.0
const fs = require("fs");
const path = require("path");
const vm = require("vm");
const { execFileSync } = require("child_process");

const ignoreDirs = new Set([".git", ".cache", "node_modules", "build", "dist", "out"]);
const htmlFiles = [];
const jsFiles = [];

function walk(dir) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (ignoreDirs.has(entry.name)) continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walk(full);
    else if (entry.name.endsWith(".html") || entry.name.endsWith(".htm")) htmlFiles.push(full);
    else if (entry.name.endsWith(".js") || entry.name.endsWith(".mjs") || entry.name.endsWith(".cjs")) jsFiles.push(full);
  }
}
walk(process.argv[2] || ".");

let failures = 0;

// 1. Check standalone JS files with `node --check`
for (const file of jsFiles) {
  try {
    execFileSync(process.execPath, ["--check", file], { stdio: "pipe" });
    console.log(`OK JS: ${file}`);
  } catch (err) {
    console.error(`::error file=${file}::JavaScript syntax error:\n${err.stderr?.toString() || err.message}`);
    failures++;
  }
}

// 2. Check HTML files: doctype/closing tag sanity, local src/href resolution, inline <script> syntax
const scriptRe = /<script(?![^>]*\bsrc=)[^>]*>([\s\S]*?)<\/script>/gi;
const assetRe = /\b(?:src|href)=["']([^"']+)["']/gi;

for (const file of htmlFiles) {
  const content = fs.readFileSync(file, "utf8");
  if (!/<!doctype html>/i.test(content)) {
    console.error(`::warning file=${file}::Missing <!DOCTYPE html> declaration`);
  }
  if (!/<\/html>/i.test(content)) {
    console.error(`::error file=${file}::Missing closing </html> tag`);
    failures++;
  }

  // Validate inline JavaScript syntax (non-module & module-tolerant)
  let scriptIdx = 0;
  let match;
  while ((match = scriptRe.exec(content)) !== null) {
    scriptIdx++;
    const code = match[1].trim();
    if (!code) continue;
    // Skip JSON-LD or non-JS script types
    const tagHead = match[0].slice(0, match[0].indexOf(">"));
    if (/type=["'](application\/json|application\/ld\+json|importmap)["']/i.test(tagHead)) continue;
    try {
      new vm.Script(code, { filename: `${file}#script-${scriptIdx}` });
      console.log(`OK Inline Script: ${file}#script-${scriptIdx}`);
    } catch (err) {
      console.error(`::error file=${file}::Inline script #${scriptIdx} syntax error: ${err.message}`);
      failures++;
    }
  }

  // Verify relative static asset references exist
  while ((match = assetRe.exec(content)) !== null) {
    const ref = match[1].split(/[?#]/)[0];
    if (!ref || ref.startsWith("http://") || ref.startsWith("https://") || ref.startsWith("//") || ref.startsWith("data:") || ref.startsWith("mailto:") || ref.startsWith("#")) {
      continue;
    }
    const resolved = path.resolve(path.dirname(file), ref);
    if (!fs.existsSync(resolved)) {
      console.error(`::error file=${file}::Missing local asset referenced in HTML: ${ref}`);
      failures++;
    }
  }
  console.log(`OK HTML: ${file}`);
}

console.log(`Checked ${htmlFiles.length} HTML file(s) and ${jsFiles.length} JS file(s).`);
process.exitCode = failures ? 1 : 0;
