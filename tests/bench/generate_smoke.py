#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate an isolated, synthetic smoke suite for choralim-cli."""

import argparse
from array import array
import json
import math
from pathlib import Path
import sys
import wave

from eval_golden_wav import REFERENCE_FORMAT, SUITE_FORMAT, VERSION, midi_to_hz, sha256_file

RATE = 48000
LEAD = RATE // 5
SUSTAIN = 3 * RATE // 5
TAIL = RATE // 5
PLUCKS = (
    ("open-e2", "e-standard", 40, 0),
    ("fretted-f-sharp2", "e-standard", 42, 2),
    ("fretted-g-sharp2", "e-standard", 44, 4),
    ("drop-d-open-d2", "drop-d", 38, 0),
)


def write_pluck(path, pitch):
    """Synthesize a picked string with stretched partials and frequency-dependent decay."""
    pcm = array("h", [0]) * LEAD
    stiffness = 1.2e-4
    partials = []
    for harmonic in range(1, 8):
        hz = pitch * harmonic * math.sqrt((1 + stiffness * harmonic**2) / (1 + stiffness))
        pickup = 0.85 + 0.15 * math.cos(0.52 * harmonic)
        partials.append((math.tau * hz, pickup / harmonic, 2.1 + 0.6 * (harmonic - 1)))
    for sample in range(SUSTAIN):
        t = sample / RATE
        attack = min(1, t / 0.002)
        release = min(1, (SUSTAIN - sample) / (0.02 * RATE))
        signal = sum(amplitude * math.sin(phase * t) * math.exp(-decay * t)
                     for phase, amplitude, decay in partials)
        pcm.append(round(12000 * attack * release * signal))
    pcm.extend(array("h", [0]) * TAIL)
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(path), "wb") as wav:
        wav.setparams((1, 2, RATE, 0, "NONE", ""))
        wav.writeframes(pcm.tobytes())


def write_json(path, doc):
    path.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8", newline="\n")


def generate(output):
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise ValueError(f"choose an empty output directory: {output}")
    cases = []
    for name, preset, midi, fret in PLUCKS:
        audio = output / f"{name}.wav"
        pitch = midi_to_hz(midi)
        write_pluck(audio, pitch)
        reference = output / f"{name}.json"
        write_json(reference, {
            "format": REFERENCE_FORMAT, "version": VERSION,
            "notes": [{"onsetSec": LEAD / RATE, "offsetSec": (LEAD + SUSTAIN) / RATE,
                       "pitchHz": pitch, "stringNumber": 6, "fret": fret}],
        })
        cases.append({"id": name, "audio": audio.name, "reference": reference.name,
                      "preset": preset, "audioSha256": sha256_file(audio)})
    write_json(output / "suite.json", {
        "format": SUITE_FORMAT, "version": VERSION, "kind": "smoke",
        "name": "Synthetic guitar smoke suite", "cases": cases,
    })


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="new or empty output directory")
    args = parser.parse_args()
    try:
        generate(args.out)
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    print(f"Generated synthetic smoke suite in {args.out}. Use it for workflow checks only.")


if __name__ == "__main__":
    main()
