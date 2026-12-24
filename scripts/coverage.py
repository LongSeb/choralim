#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Measure Choralim's native product with Xcode's source-based coverage tools.

From a macOS arm64 checkout with Python 3.10+, Ninja and CMake 3.22+:
    python3 scripts/coverage.py
    python3 scripts/coverage.py --deps build/macos-arm64-release/_deps --fail-under 95

Outputs live under build/coverage/report, including summary.md, summary.json,
tests.xml, coverage.info and html/index.html. Failures still produce diagnostics.
"""
import argparse
from html import escape
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build/coverage"
REPORT = BUILD / "report"
RAW = BUILD / "profiles"
AREAS = ("app", "core", "plugin", "host")
UNITS = {".c", ".cc", ".cpp", ".cxx", ".m", ".mm"}
NATIVE = UNITS | {".h", ".hh", ".hpp", ".hxx", ".inc", ".inl", ".ipp"}
WINDOWS = {"app/src/VideoAnalysisWin.cpp"}
SCOPE = (
    "LLVM source-based line coverage across app, core, plugin and host, including inline "
    "headers, Objective-C++, the CLI and unexecuted objects. Each distinct mapped file and "
    "line counts once across every object. A hit in any instantiation covers that line. "
    "macOS arm64, ONNX and guitar isolation enabled, offline app with mocked online review tests. "
    "Only mapped lines count. Inactive conditional code (including Windows), declarations "
    "and uninstantiated templates may have no mapping. Tests, developer tools, generated "
    "JUCE wrappers (including the AU transport patch), third-party code and non-native "
    "sources are out of scope. Headless shell tests substitute device, camera, file picker and "
    "WebView boundaries. No physical device or DAW session is launched. "
    "The Night Ferry example generator is omitted. External DI and monitor fixtures are unset."
)


def output(*cmd):
    return subprocess.check_output(cmd, cwd=ROOT, text=True).strip()


def source_state():
    # Refuse a moving baseline (for instance, a new test against an older CLI).
    inputs = NATIVE | {".py", ".cmake"}
    paths = [ROOT / "CMakeLists.txt"]
    for area in (*AREAS, "tests", "cmake"):
        paths.extend(p for p in (ROOT / area).rglob("*")
                     if p.suffix.lower() in inputs or p.name == "CMakeLists.txt")
    return {p: p.stat().st_mtime_ns for p in paths}


def build(deps):
    args = [
        "cmake", "-S", ROOT, "-B", BUILD, "-G", "Ninja",
        f"-DCMAKE_PROJECT_Choralim_INCLUDE={ROOT / 'cmake/coverage.cmake'}",
        "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O0 -DNDEBUG",
        f"-DCMAKE_C_COMPILER={output('xcrun', '--find', 'clang')}",
        f"-DCMAKE_CXX_COMPILER={output('xcrun', '--find', 'clang++')}",
        "-DCMAKE_OSX_ARCHITECTURES=arm64", "-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0",
        f"-DPython3_EXECUTABLE={sys.executable}",
        "-DCHORALIM_BUILD_APP=ON", "-DCHORALIM_BUILD_PLUGIN=ON", "-DCHORALIM_BUILD_HOST=ON",
        "-DCHORALIM_BUILD_TESTS=ON", "-DCHORALIM_ENABLE_OPENAI_REVIEW=OFF",
        "-DCHORALIM_ENABLE_ONNX=ON", "-DCHORALIM_TEST_GUITAR_ISOLATION=ON",
    ]
    for name in ("juce", "catch2", "choralim_ort"):
        src = deps.resolve() / f"{name}-src"
        args.append(f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={src if src.is_dir() else ''}")
    # JUCE builds juceaide during configuration and loads a VST3 during packaging.
    # Neither build-time execution belongs to the test profile.
    env = dict(os.environ, CMAKE_BUILD_PARALLEL_LEVEL="2", LLVM_PROFILE_FILE=os.devnull)
    subprocess.run(args, cwd=ROOT, env=env, check=True)
    subprocess.run(["cmake", "--build", BUILD, "--parallel", "2"], cwd=ROOT, env=env, check=True)


def objects():
    # Collect the *current* object list, including archive members the linker may
    # discard. Globbing for executables loses these and can pick up stale files.
    units = set()
    files = []
    for entry in json.loads((BUILD / "compile_commands.json").read_text()):
        directory = Path(entry["directory"])
        source = (directory / entry["file"]).resolve()
        if not source.is_relative_to(ROOT) or source.relative_to(ROOT).parts[0] not in (*AREAS, "tests"):
            continue
        if "-fcoverage-mapping" not in entry["command"]:
            raise RuntimeError(f"Missing instrumentation for {source}")
        command = shlex.split(entry["command"])
        files.append(directory / command[command.index("-o") + 1])
        units.add(source.relative_to(ROOT).as_posix())
    if not files:
        raise RuntimeError("No instrumented objects found")
    return files, units


def run_tests():
    env = os.environ.copy()
    for key in ("CHORALIM_DI_FIXTURE_DIR", "CHORALIM_TEST_GAIN_VST3", "CHORALIM_TEST_WET_VST3",
                "CHORALIM_TEST_EVENT_VST3", "CHORALIM_MONITOR_BENCH_VST3",
                "CHORALIM_SCORE_EXAMPLE_DIR", "OPENAI_API_KEY"):
        env.pop(key, None)
    # %m merges repeated invocations per instrumented binary, including children.
    env["LLVM_PROFILE_FILE"] = str(RAW / "%m.profraw")
    xml = REPORT / "tests.xml"
    result = subprocess.run([
        "ctest", "--test-dir", BUILD, "--parallel", "1", "--output-on-failure",
        "--no-tests=error", "--output-junit", xml, "-E", "^plugin[.]Night Ferry ",
    ], cwd=ROOT, env=env)
    passed, skipped, failed = [], [], []
    for case in ET.parse(xml).iter("testcase"):
        if case.find("skipped") is not None:
            skipped.append(case.get("name"))
        elif case.get("status") == "run" and case.find("failure") is None and case.find("error") is None:
            passed.append(case.get("name"))
        else:
            failed.append(case.get("name"))
    missing = [s for s in ("core.", "routing.", "plugin.", "bench.cli", "bench.lead_bends",
                           "bench.lead_cleanup", "media.openai-review")
               if not any(name.startswith(s) for name in passed)]
    return dict(passed=len(passed), skipped=skipped, failed=failed, missing=missing, exit=result.returncode)


def merge_lines(lines, trace):
    current = None
    for record in trace.splitlines():
        if record.startswith("SF:"):
            source = Path(record[3:]).resolve()
            current = None
            if source.is_relative_to(ROOT) and source.relative_to(ROOT).parts[0] in AREAS:
                current = lines.setdefault(source.relative_to(ROOT).as_posix(), {})
        elif current is not None and record.startswith("DA:"):
            number, hits, *_ = record[3:].split(",")
            # LCOV line entries avoid counting overlapping lambda bodies twice.
            # Counts are booleans because several objects can describe the same hit.
            current[int(number)] = current.get(int(number), False) or int(hits) > 0


def measure(files):
    if not any(RAW.glob("*.profraw")):
        raise RuntimeError("No test profiles collected")
    profile = BUILD / "tests.profdata"
    empty = BUILD / "empty.profdata"
    merge = ["xcrun", "llvm-profdata", "merge", "--failure-mode=any", "--sparse", "--num-threads=1"]
    subprocess.run([*merge, RAW, "-o", profile], check=True)
    # An empty stream also works on Xcode versions without --empty-profile.
    subprocess.run([*merge, "-", "-o", empty], input=b"", check=True)
    cov = output("xcrun", "--find", "llvm-cov")
    lines = {}
    # LLVM can discard a mapping if another executable defines the same symbol
    # with a different hash (e.g. main), or pick one inline definition over
    # another. Export each object independently and retain its zero-hit map.
    with (REPORT / "llvm.log").open("w") as log:
        for obj in files:
            print(obj, file=log, flush=True)
            for counts in (empty, profile):
                trace = subprocess.check_output([
                    cov, "export", "--format=lcov", "--skip-branches", "--skip-functions",
                    "--num-threads=1", f"--instr-profile={counts}", obj,
                    "--sources", *(ROOT / a for a in AREAS),
                ], text=True, cwd=ROOT, stderr=log)
                merge_lines(lines, trace)
    return lines


def code_lines(lines):
    # LLVM may emit one coarse zero-hit region for an unused inline body in
    # a second object. Its span also marks blank lines and full-line comments
    # as missed. Keep the unmodified union for audits and the original gate.
    for path, hits in lines.items():
        source = (ROOT / path).read_text().splitlines()
        yield path, {n: hit for n, hit in hits.items()
                     if source[n - 1].strip() and not source[n - 1].lstrip().startswith("//")}


def write_details(lines):
    folder = REPORT / "html"
    folder.mkdir(exist_ok=True)
    stats = {}
    with (REPORT / "coverage.info").open("w") as lcov, (folder / "index.html").open("w", encoding="utf-8") as html:
        print('<!doctype html><meta charset="utf-8"><title>Choralim native coverage</title>',
              '<h1>Choralim native coverage</h1><p>+ covered, – missed, blank unmapped</p>', file=html)
        for path, hits in sorted(lines.items()):
            covered = sum(hits.values())
            stats[path] = dict(count=len(hits), covered=covered,
                               percent=100 * covered / len(hits) if hits else 0)
            print(f"SF:{path}", file=lcov)
            for number, hit in sorted(hits.items()):
                print(f"DA:{number},{int(hit)}", file=lcov)
            print(f"LF:{len(hits)}\nLH:{covered}\nend_of_record", file=lcov)
            print(f"<details><summary>{escape(path)} ({covered}/{len(hits)})</summary><pre>", file=html)
            for i, text in enumerate((ROOT / path).read_text().splitlines(), 1):
                prefix = "+" if hits.get(i) else "–" if i in hits else " "
                line = f"{i:5} {prefix} {escape(text)}"
                print(f"<mark>{line}</mark>" if hits.get(i) is False else line, file=html)
            print("</pre></details>", file=html)
    return stats


def total(rows):
    rows = list(rows)
    count = sum(row["count"] for row in rows)
    covered = sum(row["covered"] for row in rows)
    return dict(count=count, covered=covered, percent=100 * covered / count if count else 0)


def report(lines, units, tests, floor, code):
    sources = {p.relative_to(ROOT).as_posix() for area in AREAS for p in (ROOT / area).rglob("*")
               if p.suffix.lower() in NATIVE and p.is_file()}
    absent = sorted(p for p in sources if not lines.get(p, {}).get("count"))
    areas = {a: total([v for k, v in lines.items() if k.startswith(a + "/")]) for a in AREAS}
    overall = total(lines.values())
    errors = []
    for area, stats in areas.items():
        if not stats["count"]:
            errors.append(f"No mapped lines for {area}")
    for path in absent:
        if Path(path).suffix in UNITS and path not in WINDOWS:
            errors.append(f"Missing implementation coverage map for {path}")
    if tests["exit"] or tests["failed"] or tests["missing"]:
        errors.append("CTest failed or required suites are missing. See tests.xml.")
    if not overall["covered"]:
        errors.append("No mapped product lines executed.")
    if overall["percent"] < floor:
        errors.append(f"Line coverage below {floor}%")
    gap = max(0, overall["count"] * 95 // 100 + 1 - overall["covered"])
    result = dict(scope=SCOPE, revision=output("git", "rev-parse", "HEAD"),
                  changes=output("git", "status", "--short", "--", *AREAS, "tests", "CMakeLists.txt", "cmake"),
                  compiler=output("xcrun", "clang++", "--version").splitlines()[0],
                  tests=tests, total=overall, code_lines=code, areas=areas, files=lines, unmapped=absent,
                  uncompiled=sorted(p for p in sources - units if Path(p).suffix in UNITS),
                  fail_under=floor, needed_to_exceed_95=gap, errors=errors)
    (REPORT / "summary.json").write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    summary = ["# Choralim native line coverage", "", SCOPE, "",
               "The report keeps zero-hit mappings even when LLVM reports conflicting "
               "function hashes across objects. See llvm.log for diagnostics.", "",
               f"CTest had {tests['passed']} passes, {len(tests['failed'])} failures "
               f"and {len(tests['skipped'])} skips.", "",
               f"Mapped code lines excluding only blanks and full-line // comments: "
               f"{code['covered']:,}/{code['count']:,} ({code['percent']:.2f}%). "
               f"The original LLVM totals, --fail-under gate and LCOV retain all "
               f"{overall['count'] - code['count']:,} of those lines.", "",
               (f"Exceeding 95% on the raw mapping requires {gap:,} additional lines."
                if gap else "Raw mapped line coverage exceeds 95%."), "",
               *errors, "",
               "| Source | Covered | Mapped | Missed | Coverage |", "|---|---:|---:|---:|---:|"]
    ranked = sorted(lines.items(), key=lambda row: row[1]["covered"] - row[1]["count"])
    for name, row in [("Total", overall), *areas.items(), *ranked]:
        summary.append(f"| {name} | {row['covered']} | {row['count']} | "
                       f"{row['count'] - row['covered']} | {row['percent']:.2f}% |")
    print("\n".join(summary[:25]))
    for title, entries in (("Uncompiled source files", result["uncompiled"]),
                           ("No mapped lines", absent), ("Missing suites", tests["missing"]),
                           ("Skipped tests", tests["skipped"]),
                           ("Failed tests", tests["failed"])):
        if entries:
            summary.extend(["", f"## {title}", "", *(f"- {v}" for v in entries)])
    (REPORT / "summary.md").write_text("\n".join(summary) + "\n")
    print(REPORT / "summary.md")
    return int(bool(errors))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--deps", type=Path, default=ROOT / "build/_deps", help="Optional FetchContent cache")
    parser.add_argument("--fail-under", type=float, default=0, help="Minimum aggregate line percentage")
    args = parser.parse_args()
    if not 0 <= args.fail_under <= 100:
        parser.error("--fail-under must be between 0 and 100")
    for directory in (REPORT, RAW):
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
    try:
        if sys.platform != "darwin" or platform.machine() != "arm64":
            raise RuntimeError("The full native coverage configuration requires macOS arm64 with Xcode")
        for attempt in range(2):
            before = source_state()
            build(args.deps)
            if source_state() == before:
                break
            if attempt:
                raise RuntimeError("Sources kept changing during the build. Rerun on a stable tree.")
            print("Sources changed during the build. Refreshing affected targets before CTest.", flush=True)
        files, units = objects()
        tests = run_tests()
        lines = measure(files)
        if source_state() != before:
            raise RuntimeError("Native sources or tests changed during coverage. Rerun on a stable tree.")
        code = total(dict(count=len(hits), covered=sum(hits.values()))
                     for _, hits in code_lines(lines))
        return report(write_details(lines), units, tests, args.fail_under, code)
    except (OSError, subprocess.CalledProcessError, RuntimeError, ValueError, ET.ParseError) as exc:
        (REPORT / "error.txt").write_text(str(exc) + "\n")
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
