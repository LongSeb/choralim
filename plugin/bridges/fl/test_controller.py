# SPDX-License-Identifier: GPL-3.0-or-later
"""Run with python3 -B -m unittest discover -s plugin/bridges/fl."""

import runpy
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, call, patch

GATE = "Choralim track gate"
SCRIPT = Path(__file__).with_name("device_Choralim.py")


class ControllerTests(unittest.TestCase):
    def setUp(self):
        self.armed = {1}
        self.effects = {(1, 0): ("Choralim", ["Gain", GATE])}
        self.mixer = SimpleNamespace(
            getTrackCount=lambda: 2,
            getSlotCount=lambda track: 10,
            isTrackArmed=self.armed.__contains__,
        )
        self.transport = SimpleNamespace(isPlaying=lambda: 1, isRecording=lambda: 1)
        self.write = Mock()
        self.plugins = SimpleNamespace(
            isValid=lambda t, s: (t, s) in self.effects,
            getPluginName=lambda t, s, userName=0: "Choralim" if userName else self.effects[t, s][0],
            getParamCount=lambda t, s: len(self.effects[t, s][1]),
            getParamName=lambda i, t, s: self.effects[t, s][1][i],
            getParamValue=lambda i, t, s: 0.5,
            setParamValue=self.write,
        )
        with patch.dict(sys.modules, mixer=self.mixer, transport=self.transport, plugins=self.plugins):
            controller = runpy.run_path(str(SCRIPT))
        self.tick = controller["OnIdle"]
        self.stop = controller["OnDeInit"]
        self.write.assert_not_called()

    def test_multiple_instances_and_track_switch(self):
        self.effects[1, 9] = ("Choralim", [GATE])
        self.effects[2, 7] = ("Choralim", [GATE])
        self.tick()
        self.tick()
        self.armed.clear()
        self.armed.add(2)
        self.tick()
        self.stop()
        self.assertEqual(self.write.call_args_list, [
            call(0.5, 1, 1, 0), call(0.5, 0, 1, 9), call(0.0, 0, 2, 7),
            call(1.0, 1, 1, 0), call(1.0, 0, 1, 9), call(0.0, 0, 2, 7),
            call(0.0, 1, 1, 0), call(0.0, 0, 1, 9), call(0.5, 0, 2, 7),
            call(0.0, 0, 2, 7),
        ])

    def test_requires_three_affirmative_flags(self):
        for playing, recording, armed in [(0, 0, 1), (1, 0, 1), (0, 1, 1), (1, 1, 0),
                                           (-1, 1, 1), (1, None, 1), (1, 1, -1)]:
            with self.subTest(playing=playing, recording=recording, armed=armed):
                self.transport.isPlaying = lambda: playing
                self.transport.isRecording = lambda: recording
                self.mixer.isTrackArmed = lambda track: armed
                self.tick()
                self.write.assert_called_once_with(0.0, 1, 1, 0)
                self.write.reset_mock()

    def test_never_uses_alias_partial_name_duplicate_or_cached_parameter(self):
        self.effects.update({
            (0, 0): ("Choralim", [GATE]),  # Master
            (3, 0): ("Choralim", [GATE]),  # Current
            (1, 1): ("Another effect", [GATE]),
            (1, 2): ("Choralim FX", [GATE]),
            (1, 3): ("Choralim", [GATE + " trim"]),
            (1, 4): ("Choralim", [GATE, GATE]),
        })
        self.tick()
        self.effects[1, 0] = ("Choralim", [GATE, "Gain"])
        self.tick()
        self.effects[1, 0] = ("Another effect", [GATE])
        self.tick()
        self.stop()
        self.assertEqual(self.write.call_args_list, [call(0.5, 1, 1, 0), call(1.0, 0, 1, 0)])

    def test_large_mixer_last_slot_and_immediate_disarm(self):
        self.mixer.getTrackCount = lambda: 500
        self.mixer.getSlotCount = lambda track: 25
        self.effects = {(500, 24): ("Choralim", [GATE])}
        self.armed.add(500)
        self.tick()
        self.armed.clear()
        self.tick()
        self.assertEqual(self.write.call_args_list, [call(0.5, 0, 500, 24), call(0.0, 0, 500, 24)])

    def test_legacy_counts(self):
        del self.mixer.getTrackCount, self.mixer.getSlotCount
        self.mixer.trackCount = lambda: 4
        self.effects = {(t, 9): ("Choralim", [GATE]) for t in range(4)}
        self.tick()
        self.assertEqual(self.write.call_args_list, [call(0.5, 0, 1, 9), call(0.0, 0, 2, 9)])

    def test_already_denied_insert_is_left_alone(self):
        self.armed.clear()
        self.plugins.getParamValue = lambda i, t, s: 0.0
        self.tick()
        self.write.assert_not_called()

    def test_unreadable_value_still_denies_a_confirmed_gate(self):
        self.armed.clear()
        self.plugins.getParamValue = Mock(side_effect=RuntimeError())
        self.tick()
        self.write.assert_called_once_with(0.0, 1, 1, 0)

    def test_positive_ticks_repeat_and_stop_resets_sequence(self):
        for _ in range(3):
            self.tick()
        self.transport.isPlaying = lambda: 0
        self.tick()
        self.transport.isPlaying = lambda: 1
        self.tick()
        self.assertEqual(self.write.call_args_list, [
            call(value, 1, 1, 0) for value in (0.5, 1.0, 0.5, 0.0, 0.5)
        ])

    def test_stale_slot_is_rechecked_when_script_stops(self):
        self.tick()
        self.effects[1, 0] = ("Another effect", [GATE])
        self.stop()
        self.write.assert_called_once_with(0.5, 1, 1, 0)

    def test_slot_count_failure_denies_previously_live_gate(self):
        self.tick()
        self.mixer.getSlotCount = Mock(side_effect=RuntimeError())
        self.tick()
        self.assertEqual(self.write.call_args_list, [call(0.5, 1, 1, 0), call(0.0, 1, 1, 0)])

    def test_unreadable_transport_and_arm_revoke(self):
        self.tick()
        self.transport.isPlaying = Mock(side_effect=RuntimeError())
        self.tick()
        self.transport.isPlaying = lambda: True
        self.tick()
        self.mixer.isTrackArmed = Mock(side_effect=RuntimeError())
        self.tick()
        self.assertEqual(self.write.call_args_list, [
            call(0.5, 1, 1, 0), call(0.0, 1, 1, 0), call(0.5, 1, 1, 0), call(0.0, 1, 1, 0),
        ])

    def test_slot_failure_does_not_redirect_or_block_other_slots(self):
        self.effects[1, 1] = ("Choralim", [GATE])
        self.plugins.getParamName = Mock(side_effect=[RuntimeError(), GATE])
        self.tick()
        self.write.assert_called_once_with(0.5, 0, 1, 1)


if __name__ == "__main__":
    unittest.main()
