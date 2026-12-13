# SPDX-License-Identifier: Apache-2.0
"""Extract native features for paired GuitarSet takes, splitting by performance."""
import io
import json
import subprocess
import sys
import tempfile
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tests/bench'))
from import_guitarset import PIECES, RECORDINGS, read_notes


def split(piece):
    for group, pieces in PIECES.items():
        if piece in pieces:
            return group
    if piece.startswith('05_'):
        return 'unseen'
    return 'train'


def extract(task):
    name, kind, source, output, exe = task
    archive, suffix, _ = RECORDINGS[kind]
    take = Path(name).stem
    part = split(take.rsplit('_', 1)[0])
    target = output / f'{part}-{take}-{kind}.npz'
    if target.is_file():
        return
    with zipfile.ZipFile(source / archive) as z:
        sr, audio = wavfile.read(io.BytesIO(z.read(take + suffix)))
    if sr != 44100 or audio.ndim != 1 or audio.dtype != np.int16:
        raise ValueError(take)
    with zipfile.ZipFile(source / 'annotation.zip') as z:
        jams = json.loads(z.read(name))
    notes = read_notes(jams, len(audio) / sr)
    with tempfile.TemporaryDirectory(dir=output) as work:
        raw = Path(work) / 'audio'
        vqt = Path(work) / 'features'
        resample_poly(audio.astype(np.float32) / 32768, 160, 147).tofile(raw)
        subprocess.run([exe, raw, vqt], check=True)
        x = np.fromfile(vqt, dtype=np.float32).reshape(-1, 288)
        y = np.array([[n['onsetSec'], n['offsetSec'], n['stringNumber'], n['fret']] for n in notes])
        np.savez(Path(work) / 'out.npz', x=x, y=y)
        (Path(work) / 'out.npz').replace(target)


if __name__ == '__main__':
    source, output, exe = map(Path, sys.argv[1:4])
    output.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(source / 'annotation.zip') as z:
        names = sorted(n for n in z.namelist() if n.endswith('.jams') and '/' not in n)
    if len(names) != 360:
        raise ValueError(len(names))
    names.sort(key=lambda n: split(Path(n).stem.rsplit('_', 1)[0]) not in ('train', 'development'))
    with ThreadPoolExecutor(10) as pool:
        for i, _ in enumerate(pool.map(extract, [(n,k,source,output,exe) for n in names for k in RECORDINGS])):
            if i % 40 == 0:
                print(i, flush=True)
