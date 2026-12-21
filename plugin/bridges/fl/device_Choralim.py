# name=Choralim Track Gate
# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional FL Studio controller. Only the dedicated effect parameter is writable."""

import mixer
import plugins
import transport

_GATE = "Choralim track gate"
_SCAN_TRACKS = 16
_cursor = 1
_live = {}  # (Mixer insert, effect slot) -> previous positive pulse


def _gate_index(track, slot):
    # Resolve the original name and unique parameter anew. Users can rename,
    # reorder and replace effects between idle callbacks.
    if plugins.isValid(track, slot) != 1 or plugins.getPluginName(track, slot) != "Choralim":
        return None
    gate = None
    for index in range(plugins.getParamCount(track, slot)):
        if plugins.getParamName(index, track, slot) == _GATE:
            if gate is not None:
                return None
            gate = index
    return gate


def _send(track, slot, eligible):
    key = (track, slot)
    try:
        index = _gate_index(track, slot)
        if index is None:
            _live.pop(key, None)
            return
        value = 0.0
        if eligible:
            value = 1.0 if _live.get(key) == 0.5 else 0.5
        elif key not in _live:
            try:
                if plugins.getParamValue(index, track, slot) == 0.0:
                    return  # Avoid writing an unchanged denial throughout playback.
            except Exception:
                pass  # Identity was verified. Deny even if the value is unreadable.
        plugins.setParamValue(value, index, track, slot)
        if eligible:
            _live[key] = value
        else:
            _live.pop(key, None)
    except Exception:
        # A slot can disappear during a project change. Never guess its
        # parameter number. The insert must expire a missing heartbeat.
        return


def _deny_live():
    for track, slot in list(_live):
        _send(track, slot, False)


def OnIdle():
    global _cursor
    try:
        active = transport.isRecording() == 1 and transport.isPlaying() == 1
        # Only numbered inserts. Legacy trackCount also counts Master and Current.
        count = mixer.getTrackCount() if hasattr(mixer, "getTrackCount") else mixer.trackCount() - 2
        tracks = range(1, count + 1)
    except Exception:
        _deny_live()
        return

    # Inspect every armed insert during recording and revoke old pulses on
    # this tick. Spread unrelated slot discovery across ticks in large projects.
    live_slots = {}
    for track, slot in _live:
        live_slots.setdefault(track, []).append(slot)
    scan = range(_cursor, _cursor + _SCAN_TRACKS)
    for track in tracks:
        try:
            eligible = active and mixer.isTrackArmed(track) == 1
        except Exception:
            eligible = False
        if not eligible and track not in live_slots and track not in scan:
            continue
        try:
            slots = range(mixer.getSlotCount(track) if hasattr(mixer, "getSlotCount") else 10)
        except Exception:
            for slot in live_slots.get(track, ()):
                _send(track, slot, False)
            continue
        for slot in live_slots.get(track, ()):
            if slot not in slots:
                del _live[track, slot]
        for slot in slots:
            _send(track, slot, eligible)
    _cursor = scan.stop if scan.stop <= count else 1
    for track, slot in list(_live):
        if track not in tracks:
            del _live[track, slot]


def OnDeInit():
    _deny_live()
    _live.clear()
