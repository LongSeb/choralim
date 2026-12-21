# Ableton Live track companion

Optional Max for Live audio effect for Choralim VST3. **Verified with mocks only.**
Use a disposable Live Set with non-sensitive audio for the first test.

## Make the device

1. Keep [ChoralimTrackGate.maxpat](ChoralimTrackGate.maxpat) and
   [choralim-track-gate.js](choralim-track-gate.js) together. In Live, add a
   fresh **Max Audio Effect**, click **Edit** and save a new copy as
   `ChoralimTrackGate.amxd` in that folder.
2. Open the patch in Max. In unlocked **Patching Mode**, copy **all** objects
   and cords into the unlocked device editor, replacing the template contents.
   Keep only one pair of `plugin~` and `plugout~` objects. Enable **Open in
   Presentation** in the device's Patcher Inspector. Check the Max Console
   for script errors.
3. Click **Freeze Device** in Max and save the device to include its JavaScript.
   Close the editor and reload the saved effect in Live. See Cycling '74's
   [device templates](https://docs.cycling74.com/userguide/m4l/live_creatingdevices/)
   and [freezing instructions](https://docs.cycling74.com/userguide/m4l/live_freezing/).

## Record and verify

1. Put Choralim VST3 first on audio track A, then one companion and your amp.
   Keep both devices outside racks. Leave **Automation Arm** off. Choose
   **Track companion** in Choralim and click **Arm this insert**.
2. Leave track A disarmed and record track B. Expect **Gate closed** on A and
   no take, even with audible input. Repeat with A armed during playback only.
3. Record A in Arrangement, then try a new Session clip on A in a separate
   pass. Rearm the insert for each take. Allow a short lead-in. Check for
   **Sending pulses** and an advancing take clock. Disarm A mid-take and check
   that capture ends. Repeat with count-in, punch points and companion bypass.
   Check both audio channels against a polarity-inverted direct copy.
4. Disarm any waiting insert after testing. Remove the companion to opt out.

## Limits

- The script polls its [parent track](https://docs.cycling74.com/apiref/lom/track/)
  about every 50 ms. It requires explicit arm and a running
  [transport](https://docs.cycling74.com/apiref/lom/song/) after count-in.
  It checks Arrangement Record within any punch bounds or the playing Session
  [clip's recording state](https://docs.cycling74.com/apiref/lom/clip/).
  Simultaneous Session-to-Arrangement recording is unsupported.
- **No writable gate** means to check the [device](https://docs.cycling74.com/apiref/lom/device/)
  name `Choralim` and exposed [parameter](https://docs.cycling74.com/apiref/lom/deviceparameter/)
  `Choralim track gate`. Live can report a generic plug-in class, so name and
  parameter matching cannot independently prove the binary format. Use VST3.
- Each matching insert gets alternating `0.5` and `1` while eligible and
  `0` on denial. With Automation Arm on, an automated or unavailable gate,
  or lost access, updates stop and the insert relies on pulse expiry.
  Never map or [automate](https://www.ableton.com/en/live-manual/12/automation-and-editing-envelopes/)
  this parameter. Replayed pulses could mimic an active companion.
- Live can delay polls, miss the start or briefly lag a disarm. The insert
  still needs host recording flags, which may vary by recording mode. The
  companion cannot verify disk writes. It never arms a track, changes routing,
  reads samples in JavaScript, opens data files or uses the network.

Run the mocks from the repository root with
`node --test plugin/bridges/live/choralim-track-gate.test.cjs`.
