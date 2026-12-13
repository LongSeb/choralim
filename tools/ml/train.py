# SPDX-License-Identifier: Apache-2.0
"""Train the six-string E-standard onset, sustain and string estimator."""
import argparse
from pathlib import Path
import time

import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

OPEN = [64, 59, 55, 50, 45, 40]
HOP = 0.016
PITCHES = 49
WIDTH = 64


class Block(nn.Module):
    def __init__(self, dilation, span=1):
        super().__init__()
        self.body = nn.Sequential(
            nn.Conv2d(WIDTH, WIDTH, 3, padding=(dilation, span), dilation=(dilation, span), bias=False),
            nn.BatchNorm2d(WIDTH), nn.SiLU(),
            nn.Conv2d(WIDTH, WIDTH, 3, padding=1, bias=False),
            nn.BatchNorm2d(WIDTH))

    def forward(self, x):
        return F.silu(x + self.body(x))


class NoteNet(nn.Module):
    def __init__(self, wide=True, robust=False):
        self.robust = robust
        super().__init__()
        # Each semitone sees its suboctave, fundamental and six higher partials.
        centers = 36 + torch.arange(PITCHES)[:, None] * 3
        harmonics = (36 * torch.tensor([0.5, 1, 2, 3, 4, 5, 6, 7]).log2()).round().long()
        bins = (centers + harmonics).unsqueeze(-1) + torch.arange(-2, 4)
        self.register_buffer('bins', bins.flatten().clamp(0, 287))
        frets = 40 + torch.arange(PITCHES)[:, None] - torch.tensor(OPEN)
        self.register_buffer('bias', torch.where((frets >= 0) & (frets <= 24), -frets * 0.28, -20.))
        self.position = nn.Parameter(torch.randn(1, 1, PITCHES, 16) * .25) if wide else None
        kernel = [(1, 1), (2, 2), (4, 4), (6, 6), (3, 3), (1, 1)] if wide else [(1, 1), (2, 1), (3, 1), (1, 1)]
        if robust:
            # Retain pitch-local detail before looking across whole chords.
            kernel = [(1, 1), (2, 1), (3, 2), (1, 4), (4, 6), (2, 2), (1, 1)]
        self.body = nn.Sequential(
            nn.Conv2d(112 if robust else (64 if wide else 48), WIDTH, 3, padding=1, bias=False),
            nn.BatchNorm2d(WIDTH), nn.SiLU(),
            *(Block(*dilation) for dilation in kernel),
            nn.Conv2d(WIDTH, 8, 1))

    def forward(self, x):
        if self.training and self.robust:
            # Share tuning drift and the mic noise floor across each excerpt.
            delta = torch.rand(len(x), 1, 1, device=x.device) * .8 - .4
            x = x.lerp(torch.where(delta < 0, x.roll(1, 2), x.roll(-1, 2)), delta.abs())
            noise = torch.rand(len(x), 1, 1, device=x.device).pow(4) * .002
            x = x + noise * x.amax((1, 2), keepdim=True) * torch.rand_like(x)
        x = (x + 1e-7).log()
        if self.training:
            # Smooth broad-band EQ augmentation.
            bands, scale = (16, .38) if self.position is not None else (12, .48)
            eq = torch.randn(len(x), 1, bands, device=x.device) * scale
            x = x + F.interpolate(eq, size=288, mode='linear', align_corners=False)
        x = (x - x.amax(dim=(1, 2), keepdim=True)).clamp(-9., 0.) * 0.5 + 2.5
        x = x.index_select(2, self.bins).reshape(x.shape[0], x.shape[1], PITCHES, 48)
        if self.robust:
            # Changes across 48 ms distinguish a new attack from a ringing partial.
            delta = x - torch.cat((x[:, :3], x[:, :-3]), dim=1)
            x = torch.cat((x, delta), dim=-1)
        if self.position is not None:
            x = torch.cat((x, self.position.expand(x.shape[0], x.shape[1], -1, -1)), dim=-1)
        out = self.body(x.permute(0, 3, 1, 2)).permute(0, 2, 3, 1).float()
        return out[..., :2], out[..., 2:] + self.bias


def data(paths, length):
    features, labels, starts = [], [], []
    total = 0
    for path in paths:
        with np.load(path) as z:
            x, notes = z['x'], z['y']
        y = np.zeros((len(x), PITCHES, 3), np.uint8)
        for start, end, string, fret in notes:
            p = OPEN[int(string) - 1] + int(fret) - 40
            if not 0 <= p < PITCHES:
                continue
            a = int(round(start / HOP))
            b = max(a + 2, int(round(end / HOP)))
            y[max(0, a - 1):a + 2, p, 0] = 1
            y[a:b, p, 1] = 1
            y[max(0, a - 1):b, p, 2] = int(string)
        starts.append(np.arange(total, total + len(x) - length + 1))
        total += len(x)
        features.append(x)
        labels.append(y)
    return [torch.from_numpy(np.concatenate(v)).cuda() for v in (features, labels, starts)]


def train(args):
    torch.manual_seed(1127 if args.robust else 2412)
    torch.set_num_threads(3)
    paths = sorted(args.cache.glob('train-*.npz'))
    # Reject missing sources, stale split labels and the held-out player.
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tests/bench'))
    from import_guitarset import PIECES
    reserved = {piece for group in PIECES.values() for piece in group}
    takes = {path.stem[6:].rsplit('-', 1)[0] for path in paths}
    if any(t.startswith('05_') or t.rsplit('_', 1)[0] in reserved for t in takes):
        raise ValueError('A reserved performance was found in the training cache')
    expected = {f'train-{t}-{kind}' for t in takes for kind in ('mic', 'pickup')}
    if len(takes) != 256 or {p.stem for p in paths} != expected:
        raise ValueError(f'Unexpected training split size {len(paths)}')
    if args.rooms:
        # Reuse exactly the same training split. A stale augmented cache must
        # never admit an evaluation performance.
        rooms = sorted(args.rooms.glob('train-*-mic.npz'))
        if [p.name for p in rooms] != [p.name for p in paths if p.name.endswith('-mic.npz')]:
            raise ValueError('Room cache must match the training microphones')
        paths.extend(rooms)
    print(torch.cuda.get_device_name(), len(paths), 'training files')
    length, batch, crop, weight = (120, 16, 12, .85) if args.wide else (80, 24, 6, .65)
    args.output.mkdir(parents=True, exist_ok=True)
    x, y, starts = data(paths, length + (24 if args.robust else 0))
    net = NoteNet(args.wide, args.robust).cuda().to(memory_format=torch.channels_last)
    if args.resume:
        net.load_state_dict(torch.load(args.resume, weights_only=True, map_location='cuda'))
    opt = torch.optim.AdamW(net.parameters(), fused=True)
    schedule = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=.00035 if args.resume else .003, total_steps=args.steps,
                                                   pct_start=.08, div_factor=10)
    pos = torch.tensor([12., 3.], device='cuda')
    offsets = torch.arange(length, device='cuda')
    start = time.monotonic()
    for step in range(1, args.steps + 1):
        origin = starts[torch.randint(len(starts), (batch, 1), device='cuda')]
        if args.robust:
            # Change tempo without changing pitch, applying the same warp to labels.
            speed = torch.rand(batch, 1, device='cuda') * .36 + .82
            ix = origin + (offsets * speed).round().long()
        else:
            ix = origin + offsets
        target = y[ix][:, crop:-crop]
        opt.zero_grad(set_to_none=True)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            scores, strings = net(x[ix])
            scores = scores[:, crop:-crop]
            detection = F.binary_cross_entropy_with_logits(scores, target[..., :2].float(),
                                                            pos_weight=pos, reduction='none')
            string_loss = F.cross_entropy(strings[:, crop:-crop].reshape(-1, 6),
                                          target[..., 2].long().reshape(-1) - 1,
                                          ignore_index=-1, reduction='sum')
            loss = detection.sum() + weight * string_loss
            loss = loss / (batch * length * PITCHES)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(net.parameters(), 2.)
        opt.step()
        schedule.step()
        if step % 500 == 0 or step == 1 or step == args.steps:
            print(step, round(loss.item(), 5), round(time.monotonic() - start, 2), flush=True)
            torch.save(net.state_dict(), args.output / f'notes-{step}.pt')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('cache', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--wide', action='store_true')
    parser.add_argument('--robust', action='store_true')
    parser.add_argument('--resume', type=Path, help='fine-tune a matching network checkpoint')
    parser.add_argument('--rooms', type=Path, help='cache of augmented microphone recordings from rooms.py')
    args = parser.parse_args()
    args.wide |= args.robust
    args.steps = 14000 if args.robust else (10500 if args.wide else 6500)
    if args.resume:
        args.steps = 4000
    train(args)
