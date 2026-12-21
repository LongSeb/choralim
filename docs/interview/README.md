# Choralim interview guide

[Read the PDF](Choralim.pdf) · [Open the HTML source](index.html) · [Run the preview checks](TESTING.md)

Open `docs/interview/index.html` from a local checkout in a browser. GitHub's file viewer displays source code. For a single file that works offline, run the following from the repository root with Python 3.10 or newer.

```sh
python3 scripts/pack_interview.py
```

The result is `build/interview/Choralim.html`. The recording, studio clip, scripts, styles and screenshots are embedded. Source links require a connection. To refresh the PDF, load the guide in Chromium, select Print, choose Save as PDF, enable background graphics and disable browser headers and footers. Use the CSS page size and default scale.

## Shortcuts during a conversation

- Use **/** to search, **Enter** to open a result, the arrow keys to change chapters and **Escape** to leave search or close a screenshot.
- Start at [the question finder](index.html#stories). Select a prompt, then use the source links in the footer to verify details. The first-person passages are rehearsal suggestions. Use the examples that match your own contribution.
- In [Play the riff](index.html#demo), play the recording, then move F♯4 between two strings. **Watch in studio** plays the excerpt twice, once in Record and once in Tablature.
- The [latency calculator](index.html#realtime) calculates the deadline for one buffer. Measure actual latency with the [loopback procedure](../../tests/bench/monitor_latency.md).
- Open [the CI/CD map](index.html#ci) for this feature branch. The [earlier pipeline diagram](../qa/pipeline.html) distinguishes the published baseline from local changes.
- The [test pages](index.html#check) store only check marks in browser storage where available. **Save test notes** exports a Markdown checklist. Keep notes outside the repository if they contain private recordings or hardware identifiers.

## Evidence and credits

The technical links in the guide point to [preview source 1ef9f15](https://github.com/LongSeb/choralim/commit/1ef9f151a4cad8e971c5d1fc0a8ac7597c353655). [Model results](../../models/README.md) describe several experiments with different splits and decoder revisions. The results are historical. The two video placement counts are exploratory local observations, without reference labels. The preview's app and [DAW insert](../qa/DAW_INSERT.md) still require live verification.

The [screenshots](screens/) use the project’s WebView interface with simulated host messages, audio states and example plug-in names. The camera frames are an original fretboard illustration. The [studio clip](riff.mp4) shows the same interface driven by the example note events. It uses two passes of the [credited excerpt](../assets/guitarset-phrase.wav) with audio converted to AAC. No social-media footage is included.

Audio and reference fingering from [GuitarSet 1.1.0](https://zenodo.org/records/3371780) by Qingyang Xi, Rachel M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Excerpt from `05_Jazz1-130-D_solo_mic`, 0.44–4.21 s, with gain adjustment and fades. Choralim generated the starting tab.
