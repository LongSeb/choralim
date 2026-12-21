# SPDX-License-Identifier: Apache-2.0
"""Run the same desktop checks before pushing, in CI and before packaging."""
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET

# CMake can omit these suites when Python, host helpers or plugin targets are
# absent. An unrelated passing core test must not make that build releasable.
REQUIRED = {
    "package.preview",
    "companion.fl",
    "plugin.Companion mode requires fresh per-track pulses during the same DAW punch",
    "plugin.Only real worker returns are eligible for recording, including plugin latency",
    "plugin.Imported performances retain their video clock through trims, undo and take changes",
    "plugin.Audio import preserves mono samples and averages stereo through the final block",
    "bench.cli",
    "bench.metrics",
    "bench.mic-stress",
    "plugin.An invalid effect does not terminate the monitor worker",
    "plugin.TakeTransport metronome is independent of monitor mute and never enters dry capture or Tap A",
    "plugin.Blank takes accept new guitar notes, recompute voicings and export the edited score",
    "plugin.Night Ferry is playable after project restore and printable in both layouts",
    "plugin.Live recording shows completed dry peak bins without reading a partial block",
}


def check(build):
    report = build.resolve() / "Testing" / "desktop.xml"
    report.parent.mkdir(parents=True, exist_ok=True)
    report.unlink(missing_ok=True)
    result = subprocess.run([
        "ctest", "--test-dir", str(build), "--output-on-failure",
        "--no-tests=error", "--output-junit", str(report),
    ])
    if result.returncode:
        return result.returncode
    passed = {case.attrib["name"] for case in ET.parse(report).iter("testcase")
              if case.get("status") == "run" and case.find("skipped") is None
              and case.find("failure") is None and case.find("error") is None}
    missing = REQUIRED - passed
    if missing:
        for name in sorted(missing):
            print(f"Required desktop test missing or skipped: {name}", file=sys.stderr)
        return 1
    print(f"{len(passed)} tests passed, including all required desktop checks.")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: python scripts/check_desktop.py BUILD_DIRECTORY")
    sys.exit(check(Path(sys.argv[1])))
