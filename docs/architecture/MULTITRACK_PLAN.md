# Multitrack recording plan

Multitrack work follows the single-take accuracy work. The first milestone is one overdub against an existing take. A player should be able to hear a backing part, record a second part, and open either tab independently.

## Recording and timing

- Use one device clock. Keep a project sample rate and store starts and lengths in integer frames. Schedule playback and capture from the same callback. Preserve each source recording with its profile, tuning and input channel.
- Start with one armed input and multiple playback tracks. Send the armed dry input to its own recorder and transcription job. Route playback, metronome and monitor effects to the output mix only. Let players mute or solo a part without changing its analysis.
- Compensate overdub alignment using tested device timing and measured loopback offsets. Track monitor insert delay separately. Keep the original timestamp so the player can adjust alignment without rewriting audio. Stop recording on an incompatible device change and preserve the partial take.

## Editing and recovery

- Extend each clip with a source ID and a timeline offset. Share immutable audio across clips and give each part a separate tab, revision and profile. Apply clip moves and note shifts as a single undo step. Offer a separate operation for edits across all tracks.
- Run offline analysis on each newly recorded source. A completed job may update only the track and revision that requested it. Preserve manual corrections on every other clip.
- Save a project manifest and source audio atomically before relying on long sessions. Reopen with a missing effect bypassed. Export individual stems and a combined score with separately labeled guitar parts.

## Acceptance tests

Null-test the backing track against the armed recording with silent input. Record an impulse overdub at 44.1, 48 and 96 kHz across buffer sizes and verify alignment after compensation. Exercise a worker exit during capture, two guitars with different tunings, overlapping identical pitches, moving one part without moving another, undo across tracks, and recovery after an interrupted save. The same dry take must produce the same tab with playback muted or enabled.
