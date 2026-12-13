# SPDX-License-Identifier: Apache-2.0
"""Render a deterministic second microphone view of training performances only."""
import argparse
import io
import subprocess
import tempfile
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from pathlib import Path

import numpy as np
from scipy.io import wavfile
from scipy.signal import butter, fftconvolve, resample_poly, sosfilt

from prepare import split


def room(audio, sr, rng):
    # Direct sound remains at sample zero. Early reflections and the diffuse
    # tail vary independently, with random microphone bass roll-off.
    rt = rng.uniform(.12, .62)
    t = np.arange(int(rt * sr)) / sr
    ir = rng.standard_normal(len(t)) * np.exp(-6.91 * t / rt)
    ir[t < .012] = 0
    ir *= rng.uniform(.04, .35) / np.linalg.norm(ir)
    for delay in rng.integers(int(.003 * sr), int(.049 * sr), size=6):
        ir[delay] += rng.uniform(-.28, .28)
    ir[0] = 1
    signal = fftconvolve(audio, ir)[:len(audio)]
    signal = sosfilt(butter(2, rng.uniform(38, 143), fs=sr, btype='highpass', output='sos'), signal)

    freq = np.fft.rfftfreq(len(audio), 1 / sr)
    tilt = rng.uniform(.32, .8)
    spectrum = np.fft.rfft(rng.standard_normal(len(audio))) / np.maximum(freq, 38)**tilt
    noise = np.fft.irfft(spectrum, n=len(audio))
    noise /= noise.std()
    phase = np.arange(len(audio)) * 2 * np.pi / sr * rng.choice([50., 60.])
    for k in range(1, 4):
        noise += rng.uniform(0, .45) * np.sin(k * phase + rng.uniform(0, 2 * np.pi))
    noise *= signal.std() / noise.std() * 10**(-rng.uniform(15, 35) / 20)
    return (signal + noise).astype(np.float32)


def extract(path, *, archive, output, exe):
    take = path.stem.removeprefix('train-').removesuffix('-mic')
    if split(take.rsplit('_', 1)[0]) != 'train':
        raise ValueError(take)
    dst = output / path.name
    if dst.is_file():
        return
    with zipfile.ZipFile(archive) as z:
        sr, audio = wavfile.read(io.BytesIO(z.read(take + '_mic.wav')))
    if sr != 44100 or audio.ndim != 1 or audio.dtype != np.int16:
        raise ValueError(f'Unexpected microphone format for {take}')
    rng = np.random.default_rng(zlib.crc32(take.encode()))
    y = room(audio.astype(np.float32) / 32768, sr, rng)
    with tempfile.TemporaryDirectory(dir=output) as temp:
        wav, features = Path(temp) / 'wav', Path(temp) / 'vqt'
        resample_poly(y, 48000, sr).tofile(wav)
        subprocess.run([exe, wav, features], check=True)
        x = np.fromfile(features, np.float32).reshape(-1, 288)
        with np.load(path) as original:
            if x.shape != original['x'].shape or not np.isfinite(x).all():
                raise ValueError(take)
            np.savez(Path(temp) / 'room.npz', x=x, y=original['y'])
        (Path(temp) / 'room.npz').replace(dst)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path, help='GuitarSet audio_mono-mic.zip')
    parser.add_argument('cache', type=Path, help='original cache from prepare.py')
    parser.add_argument('exe', type=Path, help='native VQT feature extractor')
    parser.add_argument('output', type=Path, help='separate directory for augmented examples')
    args = parser.parse_args()
    if args.output.resolve() == args.cache.resolve():
        parser.error('Use a separate directory for augmented examples')
    paths = sorted(args.cache.glob('train-*-mic.npz'))
    if len(paths) != 256:
        parser.error('Expected 256 microphone training examples')
    args.output.mkdir(parents=True, exist_ok=True)
    render = partial(extract, archive=args.archive, output=args.output, exe=args.exe.resolve())
    with ThreadPoolExecutor(8) as pool:
        for i, _ in enumerate(pool.map(render, paths), 1):
            if i % 32 == 0:
                print(i, flush=True)
