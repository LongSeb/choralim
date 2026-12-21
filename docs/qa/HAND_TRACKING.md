# Video transcription in the studio preview

## Work offline

Use **Import**, check the detected neck and select **Transcribe**. The Apple silicon preview runs the separator, 21-point hand tracker and pitch analysis on the Mac. No account or API key is needed. If detection fails, map the neck manually for finger tracking. Without a map the audio still transcribes.

To build the Mac app without the online reviewer, add `-DCHORALIM_ENABLE_OPENAI_REVIEW=OFF` when configuring the ONNX build with CMake. This excludes the network client and key prompt and leaves local JSON import available. The standard build includes the optional reviewer and defaults to on-device analysis for each movie.

## Playing over a backing track

In the standalone ONNX builds, choose a tuning, leave **All strings** selected and import a movie. The **Part** menu controls what the worker hears. Playback always uses the original take.

| Part | Best use | Analysis |
| --- | --- | --- |
| Auto | A performance video or a direct recording | Lead + backing for imported movies. Original for audio files and new recordings. |
| Lead + backing | A solo over a mix | Isolate guitar locally, then follow one pitch across strings. Simultaneous notes are excluded. |
| Guitar + backing | Chords or double stops over a mix | Isolate guitar, then run the existing polyphonic detector. |
| Original | Dry guitar or an already isolated part | Bypass separation. This is also how a single-string lock works. |

The [local separator](../../models/README.md#backing-track-separation) uses stereo when available. The first pass may take several seconds and needs about 3 GB of free memory on the tested Apple silicon machine. The temporary guitar stem is discarded after analysis. A second guitar, bends, a masked attack or a quiet melody can still confuse it. With a neck map, visible hand position helps disambiguate octave errors and choose frets. A wrong tuning can produce correct pitches on the wrong strings. OpenAI review is optional.

## Read the finger and bend display

Use a fresh movie import with **All strings** and **Auto**, or choose **Lead + backing** explicitly. During playback, turn on **Hand** in Split or Overlay. The ring and the highlighted row identify the likely playing finger. The other fingertips show tracked locations. An open note, a missing hand, a manually changed position or competing fingertips can leave the finger blank. The same evidence appears in the magnifier. Hover a note on the tab staff to read its inferred finger and bend amount when available.

A mark such as **15b** means the string started at fret 15. For a two-semitone bend on the high E string, the fret stays at 15 while **Bend pitch** can rise from G5 to A5 and fall back to G5. The trace samples the audio roughly every 21 ms. Gaps indicate an unclear period. The bend amount describes the detected rise over the note. A fresh pick can start a new note on the same fret. Use **B** on the selected note to correct the technique marker.

In lead mode, Choralim checks for short bends, quarter-tone pushes, releases and repeated rises on one fret. When a string is bent before the pick, sideways motion of the same fingertip can help identify the release. A resting finger alone cannot confirm a bend. Check fast rises into a unison, vibrato, obscured fingers and slides by ear. A second rise in the trace may belong to the same pick. Saved projects keep the **b** technique. The measured curve, interval, finger identity and video belong to the current analysis session. MIDI export retains the base note without pitch-wheel automation.

## Find and adjust the fretboard

On Apple silicon with tracking enabled, opening a camera preview or a movie automatically looks for the fretboard locally. Choralim checks several frames for the neck edges, fret wires and inlays. On movie imports, matching wire positions across frames get priority. If the opening is unclear, Choralim checks up to two later frames within the same five-second search limit. The grid appears over the selected frame. **Estimated frets** gives the range it inferred. Frame analysis stays on this computer and requires no API key. If the neck is unclear, scrub to a clearer frame and choose **Find neck**, or use **Map neck**. You can still transcribe from audio alone.

Use **Edit neck** to adjust an automatic or saved four-corner map. Drag a wire along the neck to resize the two neighboring frets. Drag an end wire or corner to resize the entire grid. Choose **Zoom** or press **Z** over the grid to fit the neck. Select a wire in the menu to focus on that fret and its neighbors. The arrow keys move in five times smaller steps while zoomed. Hold Shift for larger steps. Press **Z** again to check the whole frame. **Undo** reverses the last edit. **Reset spacing** restores equal-tempered spacing between the anchors. Choose **Apply** to use the edited geometry for transcription.

When the wires line up but the labels are wrong, change the first fret number to shift the range. Changing the last number changes the count and restores standard spacing. The nut is fret zero. Count from an identifiable inlay when the headstock is cropped. Fret numbers are estimates, especially on instruments with unusual inlays, a capo or strong perspective. Check the outer string order on steeply angled guitars. **Forget map** clears an unwanted estimate.

## Retake without mapping again

Check the initial alignment in the camera preview. After recording, use **New camera take** to keep the previous take and reopen preview. Check the grid and press **Record** when ready. Drag the grid or adjust individual corners if the guitar moved. **Forget map** clears the remembered mapping. Camera maps live in memory for this session. A different preview aspect ratio invalidates the map. A camera change with the same aspect ratio needs a visual check. An imported movie has its own mapping.

## Compare two takes

1. In **Record**, start a new take, choose **Import** and select a local H.264 MP4 with sound. Choose **All strings** and check the tuning. After detection finishes, choose **Forget map** if a grid appeared. Choose **Transcribe** for the audio baseline.
2. In another new take, import the same movie. Use the automatic grid or adjust it with **Edit neck**. For a manual map, clear the existing grid, scrub to an unobstructed frame and choose **Map neck**. Pick two widely separated visible fret wires, starting with the lower number. The nut is zero. On each wire, mark the high string first and the low string second. Check the grid against the inlays, then choose **Apply**. A cropped headstock is fine. The optional two-centre shortcut estimates frets only.
3. For extra review, open **Review…** before choosing **Transcribe**. Leave **Analyze on this device** selected for normal use. When a JSON file includes a neck map it replaces your manual map for that import.
4. Play the result in the split or overlay performance panel. **Hand** shows or hides the joint traces. The lens button toggles a magnified crop when the panel has room. A dash indicates missing evidence. Compare placements by pitch and attack time. Check a pause, seek, loop, take switch and a trimmed passage.
5. Save the movie separately. Projects preserve the recording and edited tab. The video, analysis frames and review settings stay outside the project.

## Optional video review on Mac

- **Use local annotations** reads a JSON file of timed contacts up to 2 MiB. Nothing is sent. Pair a file with the exact movie used to produce it, including the same start time, rotation and crop.
- **Send frames for this movie only** appears only in builds with online review and requires a separate API key. Use **Add API key…** in the native Mac prompt for the current session or supply `OPENAI_API_KEY` at launch. Adding a key does not authorize a review. Choose the send option, apply it and then select **Transcribe**. The [Responses client](../../app/src/OpenAIHandReview.mm) defaults to [GPT-6.3 Astra](https://developers.openai.com/api/docs/models/gpt-6.3-astra). Set `CHORALIM_OPENAI_MODEL` before launch to change the model. It must support image input and strict structured output.

The second option can incur API charges. Up to 32 sampled JPEG images, a string count and any neck geometry go directly to OpenAI in batches of eight. Frames can include faces and background details. Choralim selects likely attacks locally and sends no audio, filenames, camera previews or recording timestamps. Requests set `store` to false. Review [OpenAI data controls](https://developers.openai.com/api/docs/guides/your-data) before sharing sensitive footage. A network or validation failure discards the remote results and leaves local analysis available. Camera takes always stay local.

## What the estimates mean

The Apple silicon ONNX build uses [two local models](../../models/hands/README.md) to find a palm and 21 landmarks. For a mapped movie it samples up to 15 frames per second on a worker. If no usable hand is found on a registered neck, two overlapping crops get a second pass. A recovered hand needs at least two projected tips and an unambiguous pose with confidence of at least 0.8. The four corners define a perspective grid. Small patches along the neck estimate camera and instrument movement. The player uses the presented video clock for the overlay and interpolates only short gaps. Without a neck map, OpenAI review can supply sparse placements but there is no continuous skeleton. Windows supports video with audio-based transcription.

The [solver](../../core/libchoralim-core/src/fretboard_solver.cpp) considers only positions compatible with a detected pitch. It normally weighs contacts within 120 ms of the attack and assigns each fingertip to at most one note per chord.

A visible contact cannot start a note on its own. The solver considers the audio pitch first. Clear evidence of a higher fret on the same string reduces the influence of fingers behind it. For a finger highlight, the best match must stand out both among the fingers for this note and among the simultaneous notes for this finger.

In **Lead + backing**, several checks help with string choice.

- On a note lasting at least 300 ms, the hand may still be moving at the attack. When two or more later frames agree on a new position 100–250 ms into the note, the solver can use that position. A confident reviewed string at the attack takes priority.
- For sustained notes, matching projections in separate frames during the sound favor a held stop over a finger passing through a fret. During a bend, fingers may move across string lanes while staying at the same fret.
- If the hand disappears briefly, detections on both sides of a gap up to 450 ms can suggest a broad fret range when their centers agree within two frets. No individual finger or string is carried across the gap.

These adjustments affect string and fret selection only. Reviewed contacts take precedence over projected ones near the same time. A visible hand cannot establish string pressure, muting, or whether an audible note came from a backing track. Uncertain estimates, obscured thumbs, bends, motion blur and camera cuts need manual review. Single-string mode keeps the selected string.

The [lead detector](../../core/libchoralim-core/src/lead_line.cpp) follows a single pitch. It [checks pitch continuity](../../core/libchoralim-core/src/lead_bends.hpp) before merging a rise or release and [compares harmonics](../../core/libchoralim-core/src/lead_cleanup.hpp) to suppress false attacks. This can miss a soft repeated pick. Use **Guitar + backing** for material with simultaneous notes.

## Local file format

A four-corner neck map may include `wires`. Supply one number per fret wire from `firstFret` through `lastFret`, including both endpoints. Values increase strictly from 0 to 1 in physical neck coordinates before perspective projection. Omitting the array uses equal-tempered spacing.

Use movie seconds, normalized coordinates from the upper left and numbered strings from high to low. Points run high then low on the first wire and high then low on the last wire. Finger numbers 1 through 4 mean index through little finger. Use string 0 for unknown. This example illustrates the format only.

```json
{
  "neck": {
    "firstFret": 5, "lastFret": 17, "timeSec": 0.1,
    "points": [
      {"x": 0.10, "y": 0.78}, {"x": 0.11, "y": 0.71},
      {"x": 0.62, "y": 0.83}, {"x": 0.61, "y": 0.76}
    ]
  },
  "observations": [
    {"timeSec": 0.5, "contacts": [
      {"finger": 1, "fret": 8, "confidence": 0.88, "stringNumber": 3, "stringConfidence": 0.8},
      {"finger": 3, "fret": 10, "confidence": 0.64, "stringNumber": 0}
    ]}
  ]
}
```

The desktop also accepts a bare observations array. For a repeatable offline check, build the [Mac probe](../../tools/video/build.sh) with JUCE and ONNX Runtime, then run `build/video-proof/probe movie.mp4 review.json hints.json frames.json`. The probe never calls the API. Use `choralim-cli transcribe --input mono.wav --model models/standard.onnx --fret-hints hints.json` to score matching audio. Compare against a second run without the hints. Agreement with the same annotations used for inference measures whether the solver follows them. Independent accuracy needs held-out fingerings.
