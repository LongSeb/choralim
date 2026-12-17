# SPDX-License-Identifier: Apache-2.0
"""Fine-tune the preview networks on paired room views of training microphones.

Each simulated room example from rooms.py shares its frames and labels with the
original microphone take. The student learns the labels on both views and also
matches the frozen original network's outputs on the clean view. Batch
normalization statistics stay fixed so clean inputs keep their calibration.
Only training performances are read. With --local-only, train just the
detector whose string predictions are unused by export.py. Export local.pt
alongside the original wide and robust checkpoints to retain string logits.
"""
import argparse
import math
import sys
import time
from pathlib import Path

import torch
from torch import nn
from torch.nn import functional as F

from train import PITCHES, NoteNet, data

KINDS = {
    # kind: (wide, robust, window, batch, crop, string weight)
    'local': (False, False, 80, 24, 6, .65),
    'wide': (True, False, 120, 16, 12, .85),
    'robust': (True, True, 120, 16, 12, .85),
}


def reserved_pieces():
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tests/bench'))
    try:
        from import_guitarset import PIECES
    finally:
        sys.path.pop(0)
    return {piece for group in PIECES.values() for piece in group}


def training_paths(cache, rooms, expected=256):
    """Return training microphones, pickups and their room views in matching order."""
    paths = sorted(Path(cache).glob('train-*.npz'))
    reserved = reserved_pieces()
    takes = {path.stem[6:].rsplit('-', 1)[0] for path in paths}
    if any(t.startswith('05_') or t.rsplit('_', 1)[0] in reserved for t in takes):
        raise ValueError('A reserved performance was found in the training cache')
    names = {f'train-{t}-{kind}' for t in takes for kind in ('mic', 'pickup')}
    if len(takes) != expected or {p.stem for p in paths} != names:
        raise ValueError(f'Unexpected training split size {len(paths)}')
    mics = [p for p in paths if p.name.endswith('-mic.npz')]
    pickups = [p for p in paths if p.name.endswith('-pickup.npz')]
    # The room directory must contain exactly the training microphones.
    present = sorted(p.name for p in Path(rooms).glob('*.npz'))
    if present != [p.name for p in mics]:
        raise ValueError('Room cache must match the training microphones')
    return mics, pickups, [Path(rooms) / p.name for p in mics]


def freeze_norm(net):
    """Keep running statistics from the original training data."""
    for module in net.modules():
        if isinstance(module, nn.modules.batchnorm._BatchNorm):
            module.eval()
    return net


def label_loss(scores, strings, target, weight):
    pos = torch.tensor([12., 3.], device=scores.device)
    detection = F.binary_cross_entropy_with_logits(scores, target[..., :2].float(), pos_weight=pos,
                                                   reduction='sum')
    if weight == 0:
        return detection
    string = F.cross_entropy(strings.reshape(-1, 6), target[..., 2].long().reshape(-1) - 1,
                             ignore_index=-1, reduction='sum')
    return detection + weight * string


def distill_loss(scores, strings, teacher_scores, teacher_strings, target, weight):
    """Match the teacher's note probabilities everywhere and its strings on labelled notes."""
    detection = F.binary_cross_entropy_with_logits(scores, teacher_scores.sigmoid(), reduction='sum')
    if weight == 0:
        return detection
    active = target[..., 2] > 0
    soft = teacher_strings.softmax(-1)[active]
    string = -(soft * strings.log_softmax(-1)[active]).sum()
    return detection + weight * string


def finetune(kind, base, clean, room, args, seed):
    wide, robust, length, batch, crop, weight = KINDS[kind]
    if args.local_only:
        weight = 0.
    x, y, starts, mic_starts = clean
    torch.manual_seed(seed)
    student = NoteNet(wide, robust).cuda().to(memory_format=torch.channels_last)
    teacher = NoteNet(wide, robust).cuda().to(memory_format=torch.channels_last)
    state = torch.load(base, weights_only=True, map_location='cuda')
    student.load_state_dict(state)
    teacher.load_state_dict(state)
    teacher.eval().requires_grad_(False)
    freeze_norm(student.train())
    opt = torch.optim.AdamW(student.parameters(), fused=True)
    schedule = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=args.lr, total_steps=args.steps,
                                                   pct_start=.08, div_factor=10)
    offsets = torch.arange(length, device='cuda')
    paired = batch // 2
    start = time.monotonic()

    def windows(pool, count):
        origin = pool[torch.randint(len(pool), (count, 1), device='cuda')]
        if not robust:
            return origin + offsets
        speed = torch.rand(count, 1, device='cuda') * .36 + .82
        return origin + (offsets * speed).round().long()

    for step in range(1, args.steps + 1):
        ix = windows(starts, batch)
        jx = windows(mic_starts, paired)
        target = torch.cat((y[ix], y[jx]))[:, crop:-crop]
        opt.zero_grad(set_to_none=True)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            with torch.no_grad():
                t_scores, t_strings = teacher(torch.cat((x[ix], x[jx])))
            scores, strings = student(torch.cat((x[ix], room[jx])))
            scores, strings = scores[:, crop:-crop].float(), strings[:, crop:-crop].float()
            t_scores, t_strings = t_scores[:, crop:-crop].float(), t_strings[:, crop:-crop].float()
            loss = label_loss(scores, strings, target, weight)
            loss = loss + args.distill * distill_loss(scores, strings, t_scores, t_strings, target, weight)
            loss = loss / (len(target) * length * PITCHES)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(student.parameters(), 2.)
        opt.step()
        schedule.step()
        if step % 500 == 0 or step == 1 or step == args.steps:
            print(kind, step, round(loss.item(), 5), round(time.monotonic() - start, 2), flush=True)
    path = args.output / f'{kind}.pt'
    torch.save(student.state_dict(), path)
    return path


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cache', type=Path, help='original cache from prepare.py')
    parser.add_argument('rooms', type=Path, help='paired room cache from rooms.py')
    parser.add_argument('output', type=Path)
    parser.add_argument('--local', type=Path, required=True, help='original local checkpoint')
    parser.add_argument('--local-only', action='store_true', help='train local onset and sustain only')
    parser.add_argument('--wide', type=Path, help='original wide checkpoint')
    parser.add_argument('--robust', type=Path, help='original attack checkpoint')
    parser.add_argument('--steps', type=int, default=3000)
    parser.add_argument('--lr', type=float, default=1e-4)
    parser.add_argument('--distill', type=float, default=1.)
    parser.add_argument('--seed', type=int, default=20261213)
    args = parser.parse_args(argv)
    if not args.local_only and (not args.wide or not args.robust):
        parser.error('--wide and --robust are required unless using --local-only')
    if args.steps <= 0 or not math.isfinite(args.lr) or args.lr <= 0:
        parser.error('steps and learning rate must be positive and finite')
    if not math.isfinite(args.distill) or args.distill < 0:
        parser.error('distillation weight must be finite and nonnegative')
    kinds = ('local',) if args.local_only else tuple(KINDS)
    sources = {path.resolve() for path in (args.local, args.wide, args.robust) if path}
    if any((args.output / f'{kind}.pt').resolve() in sources for kind in kinds):
        parser.error('choose a separate output directory to preserve the original checkpoints')
    mics, pickups, rooms = training_paths(args.cache, args.rooms)
    torch.set_num_threads(3)
    torch.backends.cudnn.benchmark = False
    args.output.mkdir(parents=True, exist_ok=True)
    print(torch.cuda.get_device_name(), len(mics), 'paired microphones', len(pickups), 'pickups', flush=True)
    # The longest window covers the attack network's tempo variation.
    window = 144
    x_mic, y_mic, mic_starts = data(mics, window)
    x_room, y_room, room_starts = data(rooms, window)
    if x_room.shape != x_mic.shape or not torch.equal(y_room, y_mic) or not torch.equal(room_starts, mic_starts):
        raise ValueError('Room views must share frames and labels with the original microphones')
    del y_room, room_starts
    x_pick, y_pick, pick_starts = data(pickups, window)
    x = torch.cat((x_mic, x_pick))
    y = torch.cat((y_mic, y_pick))
    starts = torch.cat((mic_starts, pick_starts + len(x_mic)))
    del x_mic, y_mic, x_pick, y_pick
    clean = (x, y, starts, mic_starts)
    for index, kind in enumerate(kinds):
        finetune(kind, getattr(args, kind), clean, x_room, args, args.seed + index)


if __name__ == '__main__':
    main()
