# Studio preview acceptance checks

Record OS, hardware, sample rate, buffer, DAW and plug-in versions. Use a disposable project. For every failure, keep steps to reproduce, expected and observed results and whether the original take survived. Keep sensitive media private.

## Before merging · play a real take

Start with a disposable session, headphones and low volume. Mark a check only after the expected behavior is observed.

- [ ] **Launch and choose audio.** Open the installed app. Check the icon, both themes and input/output selection. Try 48 kHz at 64 and 128 frames. Report the interface and any clicks.
- [ ] **Calibrate and recall.** Tune six strings, measure open strings and fret 12, save a profile and reopen it. Try Drop D or a seventh string to exercise DSP.
- [ ] **Record a known phrase.** Play E4 open and at B fret 5, then add a chord, repeated notes and a rest. Compare pitches, fingerings, extra notes and misses with what you played.
- [ ] **Print the effects.** Enable monitoring with a clear effect and the metronome. Stop, bypass the rack and play back. Expect the recorded tone, no click and a clean dry WAV.
- [ ] **Stress the rack.** Move and bypass effects. Try Reset FX. Test Petrucci X and John Mayer X separately if available. A rejected plug-in must leave dry recording usable.
- [ ] **Edit and reopen.** Move one note, split a phrase, undo and redo. Switch takes, save a set and reopen it. Check the selected take, playheads, sound, notes and sections.
- [ ] **Check deliverables.** Open the MIDI, ASCII tab, dry WAV and both PDF layouts in other applications. Verify timing, page breaks, tuning and a corrected fingering.

## Before release · test the boundaries

Stop testing with sensitive material if the wrong input is captured. Save the steps, expected result and observed result for each failure.

- [ ] **Import local files.** Try WAV, MP3 and an H.264 movie. Cancel once, then try a damaged file. Expect a clear error and intact prior takes.
- [ ] **Test camera consent.** Deny access first. Audio should still work. Allow it, preview, record and stop. Verify the camera indicator turns off and save the silent clip before closing.
- [ ] **Challenge hand placement.** On Mac, compare the same take with and without a neck map. Repeat with the nut cropped and the hand obscured. Log fixes and new errors separately. [Check the four corners, hand overlay, seek behavior and per-movie consent](../qa/HAND_TRACKING.md).
- [ ] **Check synchronization.** Scrub early and late in a clip, edit a phrase and try split and overlay layouts. Watch for drift or doubled audio. Resize, hide, relaunch and reset panels.
- [ ] **Protect the other track.** Use disposable signals A and B. In companion mode arm insert A only. Record DAW track B alone. A must stay empty. Retry during playback, bounce and with the companion absent.
- [ ] **Check a valid punch.** Disable automation recording. With a working companion, arm track A and its insert. Record A. Check disarm, a second pass without rearming, a 60-second limit and no take after project reload.
- [ ] **Repeat per host and OS.** Test Live and FL Studio companion behavior separately. Logic manual capture is session-wide and cannot prove track arm. Check Windows decoding and camera separately. Record DAW, OS and version.

## Approval before release

- [ ] Investigate any unexpected capture, data loss, process crash, missing sound or repeatable synchronization error. Flag unresolved platform gaps in release notes.
- [ ] Run the [two-track host checks](../qa/DAW_INSERT.md) with non-sensitive audio and the [hardware loopback procedure](../../tests/bench/monitor_latency.md). Save the raw observations.
- [ ] Check the [CI workflow](../../.github/workflows/ci.yml) on the proposed revision, including Mac and Windows. Verify whether the optional accuracy corpus ran. Test an extracted preview away from the build directory.
- [ ] Review the [release dry run](../../.github/workflows/release.yml) before deciding whether to tag. Keep publication separate from test approval.
