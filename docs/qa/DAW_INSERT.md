# Choralim DAW insert

## Optional installation

Skip this folder if you only use the standalone app. Extract the entire ZIP,
then quit your DAW. On Mac, open **Install Choralim Plug-ins.command** in
`Optional Plug-ins` and choose AU, VST3 or both. The installer skips existing
copies and leaves the track companions for you to configure separately.

For manual installation copy the **whole bundle** from `Optional Plug-ins`
to one of these folders. Create the destination folder if needed.

- Logic Pro on Mac — copy `Choralim.component` to `~/Library/Audio/Plug-Ins/Components/`.
- Mac VST3 hosts — copy `Choralim.vst3` to `~/Library/Audio/Plug-Ins/VST3/`.
- Windows x64 — copy the `Choralim.vst3` folder to `%LOCALAPPDATA%\Programs\Common\VST3\`.
  Keep its Contents folder intact, including the model and DLLs.

Paste the folder path into Finder's Go to Folder or File Explorer's address bar.
If there's an earlier copy, move it outside the scan folders as a backup first.
Don't merge folders or install two builds of the same format. Restart the DAW,
enable the format and rescan. To roll back, quit the DAW, move out just the
bundle you added and restore your backup. Leave projects and profiles in place.

These paths follow [Apple's AU locations](https://support.apple.com/en-us/102239)
and [Steinberg's VST3 locations](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/Locations%2BFormat/Plugin%2BLocations.html).
Some hosts skip user folders. In [Live on Windows](https://help.ableton.com/hc/en-us/articles/209071729-Using-VST-plug-ins-on-Windows)
you can select a custom VST3 folder. [FL Studio on Windows](https://www.image-line.com/fl-studio-learning-content/fl-studio-online-manual/html/basics_externalplugins.htm)
lists system locations only. If necessary, an administrator can install the
bundle in `%CommonProgramFiles%\VST3\` instead. Avoid copying DLLs into the DAW
or Windows system directories.

The Apple silicon preview (macOS 14+) includes AUv2 and VST3 with the standard
model. The Universal preview (macOS 13+, Intel and Apple silicon) includes both
formats with DSP transcription. Windows x64 includes VST3 with the standard
model and requires [WebView2](https://developer.microsoft.com/microsoft-edge/webview2/)
and the [Visual C++ x64 runtime](https://aka.ms/vs/17/release/vc_redist.x64.exe).
Apple silicon hosts running under Rosetta need the Universal build. These ZIPs
use ad hoc Mac signatures and unsigned Windows binaries. OS or host policy may
prevent loading. No AAX, CLAP, VST2, AUv3 or Windows ARM64 build is included.

## Record a short take

**Track companion** is the default. Install the matching script from
`Track companions/live` (Max for Live) or `Track companions/fl` (FL Studio)
as described in its README. Both are prototypes tested with mock hosts.
The insert needs a one-take arm, real-time DAW playback and recording, and
two alternating values from the companion during that recording. Without
the companion it waits without buffering. Start with a short lead-in.
A zero signal closes capture. A stalled signal can take up to 200 ms of
processed audio to expire. Host scheduling can also delay detection.
Never automate the track gate or record its pulses as automation. Replaying
them could imitate an armed track. A script cannot prove that audio reached disk.

**Manual arm** is a separate choice for hosts without a companion, including
Logic. **Recording another track can capture this input in manual mode.**
This includes playback or a monitor feed. Use only with a known, isolated
input. For strict per-track privacy in an unverified host, leave the insert
disarmed and import the intended file in the standalone app.

1. Route a guitar to a dedicated audio track. Add Choralim as an audio effect
   before the amp simulator for clean DI. Placing it last feeds the processed
   sound to transcription, including any upstream effects. The insert passes
   mono or stereo through unchanged and reports zero samples of latency.
2. Select the guitar channel under **Input**, check the tuning and
   record-enable the intended track in the DAW. Click **Arm this insert**
   just before pressing Record in the DAW. Keep other instances disarmed.
3. Look for **DAW recording** and an advancing take clock. Stop after one
   phrase or click **Finish take** to stop capture while the DAW continues.
   The insert transcribes one continuous take of up to 60 seconds. Use
   **Copy tab** before **Clear** or closing the project. Arm again to repeat.
4. Click **Disarm** if you cancel recording, switch tracks or get no recording
   indication. Destroying the editor cancels a pending arm. Some hosts only hide it. If the host
   supplies no recording signal, playback alone cannot start a take. Use a
   dry audio export for standalone analysis in that case.

The insert processes a selected channel in memory. It releases the take audio
after analysis and excludes the take, tab and arm from plug-in project state.
Settings and a calibrated profile can be stored with the session. Calibration
can read the input independently when explicitly enabled. Clearing a take
doesn't erase the DAW's recordings, backups, clipboard or any copies you made.
The host controls routing, recording and plug-in execution. These safeguards
apply only to Choralim's own take buffer.

## Host checks and limits

These are setup and verification instructions. No DAW/version combination
is certified by this guide. [VST3 ProcessContext](https://steinbergmedia.github.io/vst3_doc/vstinterfaces/structSteinberg_1_1Vst_1_1ProcessContext.html)
exposes a transport recording flag. Standard [channel context](https://steinbergmedia.github.io/vst3_doc/vstinterfaces/ivstchannelcontextinfo_8h.html)
doesn't identify track arm. The AUv2 build reads the host's extended
[transport callback](https://developer.apple.com/documentation/audiotoolbox/hostcallback_gettransportstate2)
when available. The [older callback](https://developer.apple.com/documentation/audiotoolbox/hostcallback_gettransportstate)
only supplies playback and timeline data.
Neither route proves that the DAW is writing this track to disk.

- **Logic Pro for Mac** — insert the [Audio Unit](https://support.apple.com/guide/logicpro/lgcp22a0dab0/mac)
  under Audio FX. Set the audio input, turn on [Record Enable](https://support.apple.com/guide/logicpro/lgcp0c445ccf/mac)
  and test both ordinary recording and Auto Punch. Compare input monitoring
  alone with Record. Check for a recording indication during the actual punch.
- **Ableton Live** — try VST3 first, or AU on Mac. Select Ext. In, arm the
  audio track and test [Arrangement and Session recording](https://help.ableton.com/hc/en-us/articles/7938193554460-Recording-Audio)
  separately. Check an empty clip slot and an existing playing clip. Max for
  Live can read [track arm](https://docs.cycling74.com/apiref/lom/track/) and
  [clip slot recording](https://docs.cycling74.com/apiref/lom/clipslot/).
  Use the VST3 companion with Automation Arm off. Test one recording mode at a time.
- **FL Studio** — use VST3 on a dedicated Mixer insert. Select the input,
  choose EXT for dry [Playlist recording](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/recording_audio.htm),
  arm the disk icon and start recording audio. Test Edison separately. Its
  internal recorder may operate without the host transport. FL's
  [MIDI scripting API](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/midi_scripting.htm)
  has `mixer.isTrackArmed`. The optional controller polls that state on idle callbacks.
- **REAPER** — use VST3 in track FX, select the mono input, enable monitoring
  and record the input. Test record-disabled monitoring too. REAPER exposes
  `I_RECARM` via its [native scripting API](https://www.reaper.fm/sdk/reascript/reascripthelp.html#GetMediaTrackInfo_Value).
  This build doesn't query it.
- **Cubase** — use VST3 on the audio track. Check [selection-based record enable](https://www.steinberg.help/r/cubase-pro/15.0/en/cubase_nuendo/topics/recording/recording_record_enabling_tracks_on_selection_t.html)
  and test a track switch before pressing Record. Disarm the waiting instance
  before enabling another.
- **Pro Tools** — no native insert. Pro Tools uses [AAX](https://developer.avid.com/aax/).
  Record the dry guitar there, export the chosen take as WAV and use standalone
  analysis. Third-party wrappers have no verified transport or arm behavior.

## Verification checklist

Use a disposable session with two distinct, non-sensitive test signals on
tracks A and B. Log OS, host version, architecture, format, sample rate,
buffer size, routing and observed transport and take states for each trial.

1. Scan with the standalone app closed and the extracted ZIP folder moved
   away. On Mac, run `auval -v aufx Chrl Chrm` after AU installation. Check
   both formats with pluginval at strictness 10. Confirm the editor opens and
   the input nulls against a polarity-inverted direct copy at unity gain.
2. Leave both instances disarmed. Monitor, play, record and bounce. Expect
   no take. Arm just insert A. Play without recording and try offline export.
   Expect no captured samples. Disarm any waiting instance after each trial.
3. Record track A with both A arms set. Confirm only A gets a take. Stop,
   wait for the tab, then record again without rearming. Confirm no second
   take. Repeat with missing record information and expect no capture.
4. **Privacy boundary test** — leave DAW track A disarmed, play its test
   signal, arm insert A and record only DAW track B. Check whether A captures
   the signal. Companion mode should stay closed. Manual mode can capture it. Document the result
   even if A receives silence. Never infer track-arm support from silence.
5. Check count-in, punch-out, looping, stop without another callback, bypass,
   sample-rate changes and a take over 60 seconds. Compare the take duration
   with what the DAW actually wrote. Verify a new pass requires consent.
   Save and reload the project. Check that no arm, audio or tab returns in
   the insert, and that the DAW's own audio and calibration remain intact.
