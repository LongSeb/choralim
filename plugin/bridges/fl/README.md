# FL Studio track companion

Optional controller for the Choralim VST3 effect. **Tested with Python mocks only.**
Use a disposable project with non-sensitive audio before relying on it.

## Set up

1. Quit FL Studio. In its user data folder, create `Settings/Hardware/Choralim/`
   and copy only [device_Choralim.py](device_Choralim.py) into it.
2. Reopen FL Studio. Under **Options → MIDI settings**, enable one unused MIDI
   input and choose **Choralim Track Gate (user)** as its controller type.
   Leave existing controllers alone. Check **View → Script output** for
   `init ok`. No MIDI messages or output connection are needed.
3. Route your guitar to a numbered Mixer insert. Add Choralim directly before
   the amp simulator. Select **Track companion** in Choralim and click
   **Arm this insert**. Arm the Mixer track's disk icon, then start audio
   recording in FL Studio. Allow a short lead-in before playing.
4. Stop recording. Disarm any waiting instances. To remove the companion,
   restore the input's previous settings, quit FL Studio and remove the script.

## Check the routing

With the Choralim insert on A armed in **Track companion** mode, record only
Mixer track B. A should stay waiting even if its input is audible. Stop, disarm
B, arm A and record again. Check that A's take clock advances. Disarm A in the
Mixer mid-take and confirm capture stops. Playback alone should never start it.

## Limits

- On each idle callback the script requires playback, recording and that
  insert's Mixer arm. It alternates `0.5` and `1.0` on `Choralim track gate`
  while eligible and sends `0` on loss of eligibility. Leave this parameter
  unlinked and unautomated. Recorded automation could replay the heartbeat.
- The script matches the original effect name `Choralim` and one exact gate
  parameter. Wrappers reporting different names, effects inside Patcher,
  Master and Current are unsupported. Without `mixer.getSlotCount` it checks
  only the first ten slots.
- Idle timing varies. Delayed updates can miss the beginning, end a take
  early or briefly lag disarm. Mixer arm cannot prove which audio FL Studio
  writes to disk. The script never arms tracks, reads audio, opens files or
  uses the network.

See Image-Line's [MIDI scripting API](https://www.image-line.com/fl-studio-learning-content/fl-studio-online-manual/html/midi_scripting.htm)
and [MIDI settings](https://www.image-line.com/fl-studio-learning-content/fl-studio-online-manual/html/envsettings_midi.htm).

Run the mocks from the repository root with
`python3 -B -m unittest discover -s plugin/bridges/fl`.
