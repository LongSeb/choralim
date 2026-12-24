# Choralim changelog

## [Unreleased]

## [0.3.0-alpha.2] · 2026-12-24

- Added Original, Synthesized and Both playback with separate levels, a built-in virtual guitar, an isolated VST3 instrument and effect, pitch-compensated speed and A/B looping.
- Adapted playback to the device sample rate while preserving the source clock, dry audio and note positions.
- Added audio and video import, camera takes, local hand tracking on Apple silicon, editable fret maps, bend traces and customizable workspaces.
- Improved absolute fret estimates and detection of bends masked by sustained notes. Fixed an overlay style that blocked editing on the virtual fretboard.
- Added stereo monitored take playback, optional DAW inserts and experimental per-track helpers for Live and FL Studio.
- Redesigned the product site around the real editor and added UI and native coverage reporting, compiler caching and shared release checks.

The first release candidate failed to build on the hosted Mac toolchain. Alpha 2 uses a compatible asynchronous VST3 worker and expands native device, import and calibration testing.

See the [release notes and platform limits](docs/releases/v0.3.0-alpha.2.md).

## [0.2.0-alpha.2] · 2026-12-16

The first downloadable studio preview includes a new Choralim app icon, matching studio and site branding, and portable desktop builds.

### Transcription

- The Windows x64 and Apple silicon standalone previews include [a local neural model](models/README.md) for six-string E standard at A4 = 440 Hz. Select **All strings** to use it. The Universal Mac preview, custom tunings, seven strings and single-string takes use the DSP path.
- Repeated strums can recover a quiet attack when its fundamental grows alongside other strings. The solver uses nearby repetitions of the same pitch to help choose a consistent fingering.
- Dynamic model inputs use the CPU on Mac to keep CoreML diagnostics out of CLI JSON.
- The detector checks for body resonances, ringing notes and repeated attacks. The fretboard solver keeps alternate fingerings and ends held notes when a new position needs the same string.
- On uncalibrated takes, the standard model now uses its string predictions and the fretting hand's movement to place notes. Default string stiffness and tone no longer override those predictions. Calibrated recordings still use measured string data.
- `choralim-cli` transcribes mono WAVs using a tuning preset or saved profile. Pass `--model models/standard.onnx` to use the included model with a compatible build and tuning.
- The [offline evaluator](tests/bench/README.md) compares labeled performances across microphone and pickup recordings. Exact tab F1 counts extra notes, missed attacks and incorrect string or fret assignments.

### Recording and editing

- Record shows the incoming dry waveform as you play. The ruler follows long takes in overlapping windows. Signal lists effects in processing order, with bypass and editor controls on each row.
- The standalone app checks isolated same-string phrases for slides, hammer-ons and pull-offs after recording. The resulting marks can be corrected in the tab.
- Printed TAB and staff support two rhythmic voices, dotted values, rests, dead notes, legato slurs, slides and palm-mute brackets. **Keep opening rests** aligns printed measures with the recording grid.
- Choose straight or dotted note lengths, or use **X** to mark a dead note. Lengths and technique marks survive project saves, clip edits and undo. Neither edit changes recorded audio.

- Record up to five minutes of dry mono input in the standalone app. Choose all strings or a single string before recording. Analysis starts when the take stops.
- Route monitoring through up to six ordered VST3 effects in one isolated process. Each has a bypass switch, editor and move controls. The dry input stays separate and remains available if the worker exits.
- Low Latency selects a smaller supported buffer. The Mac compensates for clock drift between input and output devices. Reset FX restarts processing without closing a take.
- The fretboard and note inspector now agree on sharp and flat spellings.
- Switch between open takes in Record and Tablature. Each retains its own edits, clipboard, tempo and playhead for the session.
- Save all open takes in one `.choralimset` file. Reopen the set with the same take selected and each playhead in place. Single-take `.choralim` files still work.
- Open another project directly after recording. Close the active project with a choice to save, discard or cancel.
- Navigate a full song by bar, page or named section. Zoomed views render nearby frets and ruler labels. Projects without sections keep the original file format.
- Zoom and pan the waveform and tab together. Split, trim, cut, paste or move a section with its notes. Audio edits and fingering corrections share an undo history. Press **Shift + Space** to play from a selected note or range and **Z** to zoom to a range.
- Review uncertain fingerings, move pitches between strings and edit individual frets. Save a PDF with optional standard notation, export per-string MIDI, copy ASCII tab or save the edited dry WAV.
- Drag a note on the fretboard or click a ring to change strings at the same pitch. Add missing notes by clicking the tab. Annotate slides, hammer-ons, pull-offs, bends, vibrato and palm muting.
- Tap a tempo or enter BPM, set 3/4 or 4/4, and use the metronome while recording or playing back. Use the overview to find a bar or drag the visible range.
- Save and reopen a single take as a `.choralim` project. Edited dry audio, tab, techniques, guitar profile, tempo and meter travel together. Reopening starts a fresh undo history.

### Tuning and calibration

- The free chromatic tuner follows the nearest note. Guided calibration checks room noise, open strings and an optional fretted pass at the 12th fret. It explains low levels, ringing and tuning errors.
- Audio controls select the device, channel, sample rate and buffer. The six- and seven-string profiles store individual tuning targets and measured string characteristics. The DAW insert can restore a profile from the host project.
- The calibration controls stay in place when a microphone gate opens and closes.

## [0.1.0-proposal] · 2026-12-12

The first public milestone introduced the [browser prototype](https://longseb.github.io/choralim/prototype/), [architecture](docs/architecture/DSP_AND_ML_ARCHITECTURE.md), [design system](docs/design/DESIGN_SYSTEM.md) and [QA plan](docs/qa/QA_AND_RELEASE_PLAN.md). It also established repository governance, issue templates and the first build workflows.

[Unreleased]: https://github.com/LongSeb/choralim/compare/v0.1.0-proposal...main
[0.1.0-proposal]: https://github.com/LongSeb/choralim/releases/tag/v0.1.0-proposal
