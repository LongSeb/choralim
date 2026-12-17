# SPDX-License-Identifier: Apache-2.0
"""Checks for paired room fine-tuning. Run with: python -m unittest discover tools/ml"""
import io
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path

import numpy as np
import torch

from distill_rooms import distill_loss, freeze_norm, label_loss, main, reserved_pieces, training_paths
from train import NoteNet, PITCHES

TAKES = ['00_BN9-100-C_comp', '01_Funk9-90-D_solo']


def write(directory, names):
    directory.mkdir(parents=True, exist_ok=True)
    for name in names:
        np.savez(directory / name, x=np.zeros((4, 288), np.float32), y=np.zeros((0, 4)))


class TrainingPaths(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        root = Path(self.temp.name)
        self.cache, self.rooms = root / 'cache', root / 'rooms'
        write(self.cache, [f'train-{t}-{k}.npz' for t in TAKES for k in ('mic', 'pickup')])
        write(self.rooms, [f'train-{t}-mic.npz' for t in TAKES])

    def tearDown(self):
        self.temp.cleanup()

    def test_bad_training_options_fail_before_loading_data_or_touching_checkpoints(self):
        original = self.cache / 'local.pt'
        original.write_bytes(b'original')
        common = [str(self.cache), str(self.rooms), str(self.cache), '--local', str(original)]
        for args, message in [
            ([], '--wide and --robust'),
            (['--local-only'], 'separate output directory'),
            (['--local-only', '--lr', 'nan'], 'learning rate'),
            (['--local-only', '--steps', '0'], 'steps'),
            (['--local-only', '--distill', '-1'], 'distillation weight'),
        ]:
            with self.subTest(args=args), redirect_stderr(io.StringIO()) as err:
                with self.assertRaises(SystemExit) as stop:
                    main(common + args)
                self.assertEqual(stop.exception.code, 2)
                self.assertIn(message, err.getvalue())
                self.assertEqual(original.read_bytes(), b'original')

    def test_pairs_each_room_with_its_microphone(self):
        mics, pickups, rooms = training_paths(self.cache, self.rooms, expected=2)
        self.assertEqual([p.name for p in mics], [p.name for p in rooms])
        self.assertTrue(all(p.parent == self.rooms for p in rooms))
        self.assertEqual(len(pickups), 2)

    def test_ignores_other_splits_in_the_cache(self):
        write(self.cache, ['development-00_BN1-129-Eb_comp-mic.npz', 'holdout-x-mic.npz'])
        mics, _, _ = training_paths(self.cache, self.rooms, expected=2)
        self.assertTrue(all(p.name.startswith('train-') for p in mics))

    def test_rejects_reserved_or_held_out_player(self):
        piece = sorted(reserved_pieces())[0]
        for take in (piece + '_comp', '05_BN1-147-Gb_comp'):
            write(self.cache, [f'train-{take}-mic.npz', f'train-{take}-pickup.npz'])
            with self.assertRaisesRegex(ValueError, 'reserved'):
                training_paths(self.cache, self.rooms, expected=3)
            for kind in ('mic', 'pickup'):
                (self.cache / f'train-{take}-{kind}.npz').unlink()

    def test_rejects_missing_source(self):
        (self.cache / f'train-{TAKES[0]}-pickup.npz').unlink()
        with self.assertRaisesRegex(ValueError, 'split size'):
            training_paths(self.cache, self.rooms, expected=2)

    def test_rejects_mismatched_room_cache(self):
        (self.rooms / f'train-{TAKES[0]}-mic.npz').unlink()
        with self.assertRaisesRegex(ValueError, 'Room cache'):
            training_paths(self.cache, self.rooms, expected=2)
        write(self.rooms, [f'train-{TAKES[0]}-mic.npz', 'development-00_BN1-129-Eb_comp-mic.npz'])
        with self.assertRaisesRegex(ValueError, 'Room cache'):
            training_paths(self.cache, self.rooms, expected=2)


class Losses(unittest.TestCase):
    def test_local_only_ignores_both_string_targets(self):
        scores = torch.zeros(1, 3, PITCHES, 2, requires_grad=True)
        strings = torch.zeros(1, 3, PITCHES, 6, requires_grad=True)
        target = torch.zeros(1, 3, PITCHES, 3, dtype=torch.uint8)
        target[0, 1, 7] = torch.tensor([1, 1, 3])
        labels = label_loss(scores, strings, target, 0.)
        teacher = distill_loss(scores, strings, torch.ones_like(scores),
                               torch.randn_like(strings), target, 0.)
        (labels + teacher).backward()
        self.assertIsNone(strings.grad)
        self.assertTrue((scores.grad[0, 1, 7] < 0).all())
        self.assertTrue((scores.grad[0, 0, 7] > 0).all())

    def test_frozen_normalization_keeps_statistics(self):
        torch.manual_seed(0)
        net = freeze_norm(NoteNet(False).train())
        before = {k: v.clone() for k, v in net.state_dict().items() if 'running' in k}
        net(torch.rand(2, 20, 288))
        after = net.state_dict()
        self.assertTrue(all(torch.equal(v, after[k]) for k, v in before.items()))

    def test_distillation_is_stationary_at_the_teacher(self):
        torch.manual_seed(0)
        scores = torch.randn(2, 5, PITCHES, 2)
        strings = torch.randn(2, 5, PITCHES, 6)
        target = torch.zeros(2, 5, PITCHES, 3, dtype=torch.uint8)
        target[:, 1:3, 4, 2] = 2
        student = (scores.clone().requires_grad_(), strings.clone().requires_grad_())
        distill_loss(*student, scores, strings, target, .85).backward()
        self.assertLess(student[0].grad.abs().max().item(), 1e-6)
        self.assertLess(student[1].grad.abs().max().item(), 1e-6)

    def test_string_distillation_ignores_unlabelled_frames(self):
        scores = torch.zeros(1, 3, PITCHES, 2)
        strings = torch.zeros(1, 3, PITCHES, 6, requires_grad=True)
        teacher = torch.randn(1, 3, PITCHES, 6)
        target = torch.zeros(1, 3, PITCHES, 3, dtype=torch.uint8)
        target[0, 1, 7, 2] = 3
        distill_loss(scores, strings, scores, teacher, target, 1.).backward()
        grad = strings.grad.abs().sum(-1)
        self.assertGreater(grad[0, 1, 7].item(), 0)
        grad[0, 1, 7] = 0
        self.assertEqual(grad.sum().item(), 0)


if __name__ == '__main__':
    unittest.main()
