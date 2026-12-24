# <img src="docs/assets/mark.svg" width="32" height="32" alt=""> Choralim

**Turn a guitar take into editable tab.** Choralim is an open-source desktop app for Windows and macOS. Record through a microphone or audio interface, listen back and change the fingering before printing a part with or without standard notation.

[**Download v0.3.0-alpha.1**](https://github.com/LongSeb/choralim/releases/tag/v0.3.0-alpha.1) · [Play the guitar demo](https://longseb.github.io/choralim/#interactive-demo) · [Build from source](#build-from-source) · [What changed](CHANGELOG.md) · [Roadmap](ROADMAP.md)

**Desktop alpha for Windows x64 and Mac with Apple silicon.** Start with a short take and check the tab by ear. Choralim can miss notes, add extra attacks or suggest the wrong string, especially in dense chords.

[![Nine-note guitar tab with the eighth note highlighted at fret 7 on the B string. Play the recording and edit this note.](docs/assets/guitarset-phrase.svg)](https://longseb.github.io/choralim/#interactive-demo)

Listen for the highlighted F♯ in the [interactive example](https://longseb.github.io/choralim/#interactive-demo). Choralim placed it at fret 7 on B, where the guitarist played it. Try fret 11 on G for the same pitch, then save your version.

## Interview guide

[Download the PDF](docs/interview/Choralim.pdf) · [Interactive guide and offline instructions](docs/interview/README.md) · [Pre-release checklist](docs/interview/TESTING.md)

## Studio features

- In **Record**, choose **Import** to transcribe local audio or a movie. On Apple silicon, Choralim automatically looks for the fretboard to guide 21-point hand tracking. Use **Edit neck** to resize individual frets or correct the estimated numbers. Press **Z** over the grid to zoom in for fine adjustments. Hand tracking and transcription run locally without a key. On Mac, **Review…** accepts local annotations. Builds with online review enabled also offer an optional per-movie API call that can incur charges. See the [video guide and privacy details](docs/qa/HAND_TRACKING.md).
- In builds with guitar separation, **Part → Auto** isolates a single lead for imported videos. Select **Guitar + backing** to keep chords or **Original** for an isolated instrument. Recordings and audio-only files default to the original signal. [Compare modes and retake a video](docs/qa/HAND_TRACKING.md).
- In **Lead + backing**, continuous bends can stay on one fret with a **b** marker. **Bend pitch** follows the measured pitch while the tab keeps the starting note. On mapped video, the **Hand** overlay highlights a fingertip only when it can be associated with a sounding note.
- Enable **Camera** before recording to capture silent video alongside guitar audio. Save the movie separately before closing. Project files keep audio and tab. Windows camera recording needs WebView2 camera support and uses audio-only transcription.
- Switch on monitoring with VST3 effects before recording to keep stereo playback with your tone. Transcription and WAV export use dry DI. Missing effect returns and oversized takes fall back to DI.
- Open **Layout** in Record or Tablature to choose visible panels, dock position and size. Use the performance panel for live pitch, synchronized video and the overlay.
- The optional [AU and VST3 insert guide](docs/qa/DAW_INSERT.md) explains one-take consent and the experimental [Live](plugin/bridges/live/README.md) and [FL Studio](plugin/bridges/fl/README.md) companions. **Manual arm can capture this input while another track records.**
- Open the [CI/CD interview guide](docs/qa/pipeline.html) locally for a diagram of the checks, release jobs and Pages deployment.

## Get the desktop alpha

Open [the GitHub release](https://github.com/LongSeb/choralim/releases/tag/v0.3.0-alpha.1) and expand **Assets**. Choose the Choralim ZIP for your computer. GitHub’s **Source code** archives are for building the app yourself.

- **Windows x64** — Extract the entire ZIP, then open `Choralim.exe`. Keep the model, libraries and helper programs beside it.
- **Apple silicon** — Choose the arm64 ZIP for the local model on macOS 14 or later. Unzip it and open `Choralim.app`.
- **Intel Mac or macOS 13** — Choose the Universal ZIP for DSP transcription and the VST3 and Audio Unit inserts.

These are prerelease builds. Check the release notes for signing status and any first-launch warnings. Use the standalone app for recording and tab editing. For an existing mono file, you can also [transcribe a WAV](#transcribe-a-wav) with the command-line tool built from source.

## Your first take in the public alpha

See [studio features](#studio-features) for recorded effects, video import and one-take DAW capture.

1. **Choose an input.** For direct electric guitar, select the interface channel with the guitar connected and check its instrument setting. For acoustic guitar, use a microphone and headphones. Play a few notes and check the meter. Keep the microphone in the same place through calibration and recording.
2. **Tune and calibrate.** In **Tuner & Calibrate**, the chromatic tuner follows any note. Set the string targets to match your guitar. Start calibration, mute the strings for the noise check, then pluck each string as prompted. If you choose the 12th-fret pass, press down at fret 12. Save the profile for this guitar and tuning.
3. **Record a part.** In **Record**, choose **All strings** or restrict a line to one string. Press **Record**, play up to five minutes, then choose **Stop & transcribe**. The app analyzes the take locally.
4. **Check the fingering.** In **Tablature**, select an underlined note to review the suggested positions. Pick the position you played. Changing a fret leaves the recorded sound alone.
5. **Keep your work.** Choose **Save project** or press **Ctrl+S** (**Cmd+S** on Mac). Open the resulting `.choralim` file on a computer with Choralim to resume editing. You can also export a PDF, MIDI file, ASCII tab or dry WAV.

### Hear a fret edit

**Original** plays the recording, including any captured stereo tone. **Synthesized** plays the current notes through the built-in guitar. **Both** layers them. Change a fret, then press Play again to audition the change. The first play after a change can take longer while the background renderer prepares the take.

- Open **Mix & VST3** to adjust the two levels. Choose a VST3 instrument to replace the built-in guitar, or an effect to process it. **Use monitor** opens the first active monitor effect with default settings. Save your own monitor preset separately.
- Set the speed between 0.5× and 1.5×. Choralim compensates for pitch changes. Changing speed can pause playback. Press Play to resume.
- Set A and B at the playhead with **Shift+A** and **Shift+B**. Press **L** to toggle looping.
- The rendered layer, loop and plug-in choices stay out of saved projects. WAV export remains the dry recording. An unpitched dead note is silent during synthesized playback. A bend marker without a measured curve uses a whole step.

### What travels with a project

The file contains the edited dry recording, any captured stereo tone, the tab with your corrections and techniques, the guitar profile used for the take, tempo, meter and named song sections. Your recording stays on your computer. If you share the file, the recipient also gets that audio and profile.

A saved project opens paused with the click off and the edited audio as one new clip. The undo history, clipboard, removed audio and monitor effects stay out of the file. Save a separate original before making cuts if you might need the whole recording later.

In **Record** or **Tablature**, choose **Open project** or press **Ctrl+O** (**Cmd+O** on Mac) to open a file alongside the current take. **Close project** closes only the active take and offers to save unsaved changes first. To record another performance, choose **+ New take** from the take menu.

Switch between up to six takes in memory. Each keeps its own tuning, edits, undo history and playhead. Switching pauses playback. The monitor rack is shared across the session.

**Save all takes** (**Ctrl+Shift+S**, **Cmd+Shift+S** on Mac) bundles two or more open takes in one `.choralimset` file. **Open project** restores them in order, including the active take and each playhead. Existing takes stay open. The six-take limit and a 512 MiB audio budget apply when opening a set. For large high-rate recordings, save individual projects instead.

An asterisk marks unsaved changes. **Save project** saves just the active take. You can edit without an audio device. Playback automatically adapts the take to the output device. Opening a 44.1 kHz take on a 48 kHz device preserves the stored audio and note times.

### Navigating a song

Set the tempo and meter to match your playing. Choose **Fit song** to see the full shape, then choose one, two, four, eight or sixteen bars to work on a passage. **Page Up** and **Page Down** move a screen at a time. Press **G** and enter a bar number to move the playhead.

At the start of a verse or chorus, choose **+ Section** and name it. The section menu jumps between these landmarks. Choose **Edit** on the marked bar to rename or remove it. Labels stay at their bar numbers when you change the tempo or rearrange audio. Shortening a take hides markers past the end until those bars return. Projects with sections need a build that supports them.

### Editing and playback

| To do this | In the standalone app |
| --- | --- |
| Hear an amp while recording | In **Signal**, use **Add VST3** to chain up to six effects and enable monitoring. Playback includes the monitored tone. Transcription and WAV export use dry DI. |
| Compare tones | Use the arrows to reorder effects. Toggle each effect, or choose **Bypass all** to hear the dry input. The round-trip estimate includes the FX delay shown alongside it. |
| Recover from crackling | If bypass sounds clean, use **Signal → Reset FX** between phrases. This briefly stops processing and clears effect tails while keeping the chain and take open. After three separate missed deadlines in one second, Choralim adds one buffer to the effects path. Reset FX retries the original latency. If the late FX count keeps rising, raise the buffer one step in **Audio I/O**. |
| Inspect a fast run | Roll the wheel over the waveform or tab to zoom. Shift + wheel pans. Press **F** to fit the take. |
| Hear a correction | Select a note or range and press **Shift + Space** to play from it. Press **Z** to zoom to a selected range. |
| Set the beat | Type a BPM or tap **Tap** in time. Choose 3/4 or 4/4. Press **M** for a metronome during recording and playback. Use headphones with a mic. |
| Find a passage | Click the overview to seek. When zoomed in, drag the highlighted window to pan through the take. |
| Add a missing note | Click a blank spot on a string, then type the fret. **Grid** snaps new notes only. Choose **Free** to place them by ear. |
| Change the fingering | Drag the solid dot anywhere on the fretboard. Rings and **Move to** update as you drag. Click a ring or press **Alt + ↑** or **Alt + ↓** to keep the pitch. |
| Change a note’s length | Select a fret and choose a note value at the current tempo. A note can ring under another string, up to the next attack on its own string or the end of the take. This leaves the recording untouched. |
| Mark a technique | Select the starting note for a hammer-on, pull-off or slide. You can also mark a bend, vibrato or palm mute. Select the same marking again to clear it. |
| Write a dead note | Select the note and press **X**. Tab and ASCII show an **x**. MIDI omits the muted hit. Press **X** again to recover the fret. |
| Rearrange a phrase | Pause and drag over the waveform to select a range. Cut, move or paste it with its notes. Press **S** to split at the playhead. |
| Print a part | In **Save PDF**, enter the tempo and meter. Choose tab alone or add a staff. PDF rhythm rounds to sixteenths in 3/4 or 4/4. MIDI preserves the take's timing. |

The optional **DAW insert** passes audio through and supports one-take transcription. Review the [host setup and track-arm requirements](docs/qa/DAW_INSERT.md) before enabling capture.

## How transcription works

The [included neural model](models/README.md) estimates note attacks, sustain and string choice. A fretboard solver checks possible fingerings against the tuning and hand movement. An underline flags an uncertain position. A missed note or an extra attack can still slip through, especially in dense chords.

For the neural preview, use **six strings, E standard, A4 = 440 Hz and All strings** in an ONNX-enabled build. Other tunings, seven strings and single-string exercises use the signal-processing engine. See [recorded guitar results](models/README.md#evaluation) for separate pitch and exact-tab scores, including extra and missed notes.

After recording, Choralim checks isolated same-string transitions for hammer-ons, pull-offs and slides. If the pitch movement or attack is unclear, it leaves the notes unmarked. Select the starting fret to correct a mark. Palm mutes, dead notes, bends and vibrato are manual.

## Build from source

Install Git, CMake 3.22 or newer, Ninja and a C++20 compiler. Run these commands from the repository root. The first configure downloads dependencies.

**Windows x64** · Open a Visual Studio 2022 x64 developer prompt. The release preset includes the neural model by default.

```powershell
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release
```

**macOS Universal** · Use the Xcode toolchain. This build uses the signal-processing engine. For neural inference, supply a matching Universal ONNX Runtime SDK via `CHORALIM_ONNXRUNTIME_ROOT` and enable `CHORALIM_ENABLE_ONNX`.

```sh
cmake --preset macos-universal-release
cmake --build --preset macos-universal-release
ctest --preset macos-universal-release
```

Find the app in `build/<preset>/app/Choralim_artefacts/Release/`. Keep its helper programs, runtime libraries and model together. The DAW insert builds in `build/<preset>/plugin/ChoralimPlugin_artefacts/Release/`.

### Try the score editor

After configuring a desktop preset, run `cmake --build build/<preset> --target choralim-score-example`. Open **Night Ferry.choralim** from the build's `score-samples` folder. This original 12-bar study includes synthesized guide audio, a ringing bass line, muted attacks, slides and legato phrases. Compare the two PDFs in that folder, then try shortening the bass note in bar one and printing again.

For a take recorded to the click, choose **Keep opening rests from the recording** in **Save PDF** to keep the bar numbers aligned with the editor. Leave it off to put the first attack on beat one.

## Transcribe a WAV

The CLI accepts a mono WAV at 44.1–192 kHz, up to ten minutes long. The first command reproduces the demo's nine notes using the included model. The others use your WAV with a saved guitar profile or a seven-string preset.

```powershell
build/windows-x64-release/choralim-cli.exe transcribe --input docs/assets/guitarset-phrase.wav --model models/standard.onnx
build/windows-x64-release/choralim-cli.exe transcribe --input take.wav --profile guitar.choralim-profile.json
build/windows-x64-release/choralim-cli.exe transcribe --input low-a.wav --preset drop-a-7
```

On macOS use `build/macos-universal-release/choralim-cli`. The CLI uses the signal-processing engine unless you pass `--model`. It prints JSON with note times, pitches, strings, frets and alternate fingerings. String 1 is the highest string.

## Contribute

[Report a transcription error](CONTRIBUTING.md#report-a-transcription-error) · [Development and tests](CONTRIBUTING.md) · [Benchmark guide](tests/bench/README.md) · [Security](SECURITY.md)

The core and WebView UI use [Apache-2.0](LICENSE). The native app, DAW insert and plug-in host sources use [GPL-3.0-or-later](LICENSE-GPL-3.0). The distributed desktop builds also include [JUCE](https://github.com/juce-framework/JUCE/blob/8.0.18-security/LICENSE.md) under [AGPL-3.0](LICENSE-AGPL-3.0). Choralim generated the illustrated tab from [a GuitarSet recording](https://longseb.github.io/choralim/#credits) by Qingyang Xi, Rachel M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). See [model notes](models/README.md) for training data credits.

Copyright © 2026 Sebi Torres and the Choralim contributors.
