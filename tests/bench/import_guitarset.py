# SPDX-License-Identifier: Apache-2.0
"""Prepare matched, uncalibrated GuitarSet pickup or microphone suites."""

import argparse
import json
from pathlib import Path
import tempfile
import zipfile

from eval_golden_wav import (SUITE_FORMAT, VERSION, inspect_wav, load_suite,
                             midi_to_hz, sha256_file)

# Choose performances by ID, before scoring. Each piece contributes both parts.
# The fresh split was used to check the first body-resonance filter.
# Verification uses six further pieces, one from each player.
PIECES = {
    "development": ("00_BN1-129-Eb", "01_Funk1-114-Ab", "02_Jazz1-130-D",
                    "03_Rock1-130-A", "04_SS1-100-C#", "05_BN1-147-Gb"),
    "holdout": ("00_Jazz3-137-Eb", "01_Rock3-117-Bb", "02_SS3-84-Bb",
                "03_BN3-119-G", "04_Funk3-112-C#", "05_Jazz3-150-C"),
    "fresh": ("04_Funk3-98-A", "05_SS1-68-E", "04_Jazz1-200-B", "05_BN3-154-E"),
    "verification": ("00_SS2-107-Ab", "01_BN2-131-B", "02_Funk2-108-Eb",
                     "03_Jazz2-187-F#", "04_Rock2-85-F", "05_SS3-98-C"),
    # Drawn once from the remaining sorted IDs, one per player (seed 20261212).
    "resonance": ("00_Funk2-119-G", "01_Funk3-98-A", "02_Funk3-112-C#",
                  "03_BN2-166-Ab", "04_BN3-154-E", "05_SS2-107-Ab"),
    # Remaining performances from the player excluded from weight training.
    "unseen": (
        "05_BN1-129-Eb", "05_BN2-131-B", "05_BN2-166-Ab", "05_BN3-119-G",
        "05_Funk1-114-Ab", "05_Funk1-97-C", "05_Funk2-108-Eb", "05_Funk2-119-G",
        "05_Funk3-112-C#", "05_Funk3-98-A", "05_Jazz1-130-D", "05_Jazz1-200-B",
        "05_Jazz2-110-Bb", "05_Jazz2-187-F#", "05_Jazz3-137-Eb", "05_Rock1-130-A",
        "05_Rock1-90-C#", "05_Rock2-142-D", "05_Rock2-85-F", "05_Rock3-117-Bb",
        "05_Rock3-148-C", "05_SS1-100-C#", "05_SS2-88-F", "05_SS3-84-Bb",
    ),
}
OPEN_MIDI = (40, 45, 50, 55, 59, 64)
RECORDINGS = {
    "pickup": ("audio_mono-pickup_mix.zip", "_mix.wav", "pickup mix"),
    "mic": ("audio_mono-mic.zip", "_mic.wav", "microphone"),
}


def read_notes(jams, duration):
    """Keep measured fractional pitch and map pickup channels from low to high."""
    seen = set()
    notes = []
    for ann in jams["annotations"]:
        if ann["namespace"] != "note_midi":
            continue
        channel = int(ann["annotation_metadata"]["data_source"])
        if channel in seen or channel not in range(6):
            raise ValueError("duplicate or invalid pickup channel")
        seen.add(channel)
        for row in ann["data"]:
            pitch = row["value"]
            end = row["time"] + row["duration"]
            # JAMS rounds the file duration. Only correct sub-sample end error.
            if end > duration + 1 / 44100:
                raise ValueError("annotation extends beyond the recording")
            notes.append({"onsetSec": row["time"], "offsetSec": min(end, duration),
                          "pitchHz": midi_to_hz(pitch), "stringNumber": 6 - channel,
                          "fret": round(pitch) - OPEN_MIDI[channel]})
    if len(seen) != 6:
        raise ValueError("expected six note_midi channels")
    return sorted(notes, key=lambda n: (n["onsetSec"], n["stringNumber"]))


def prepare(source, output, split, recording="pickup"):
    archive, suffix, label = RECORDINGS[recording]
    if output.exists():
        raise ValueError(f"choose a new output directory: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    suite = {"format": SUITE_FORMAT, "version": VERSION, "kind": "regression",
             "name": f"GuitarSet 1.1.0 {label} ({split})", "cases": []}
    with (zipfile.ZipFile(source / "annotation.zip") as annotations,
          zipfile.ZipFile(source / archive) as mixes,
          tempfile.TemporaryDirectory(dir=output.parent) as temp):
        folder = Path(temp) / "suite"
        folder.mkdir()
        for piece in PIECES[split]:
            for part in ("comp", "solo"):
                take = f"{piece}_{part}"
                jams = json.loads(annotations.read(take + ".jams"))
                wav = folder / (take + suffix)
                wav.write_bytes(mixes.read(wav.name))
                duration = inspect_wav(wav, allow_silence=False)
                if abs(duration - jams["file_metadata"]["duration"]) > 1 / 44100:
                    raise ValueError(f"{take}: audio and JAMS durations disagree")
                suite["cases"].append({"id": take, "preset": "e-standard",
                                       "audio": wav.name, "audioSha256": sha256_file(wav),
                                       "partition": part, "notes": read_notes(jams, duration)})
        (folder / "suite.json").write_text(json.dumps(suite, indent=2) + "\n", encoding="utf-8")
        load_suite(folder)
        folder.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="folder with both GuitarSet archives")
    parser.add_argument("--out", type=Path, required=True, help="new directory for WAVs and manifest")
    parser.add_argument("--split", choices=PIECES, default="development")
    parser.add_argument("--recording", choices=RECORDINGS, default="pickup")
    args = parser.parse_args()
    try:
        prepare(args.source, args.out, args.split, args.recording)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        parser.exit(2, f"{error}\n")
    print(f"Prepared GuitarSet {args.recording} {args.split} at {args.out}")
