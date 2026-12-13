# From a first riff to a finished part

A guitarist should be able to play an idea once, find it months later by humming or playing a few notes, change the chorus, and give another guitarist a playable part. These are product targets. The [changelog](CHANGELOG.md) records what works today.

## 1. Keep the idea

A saved project already keeps the dry recording, tuning and edited tab together. Next, add an opt-in rolling buffer, automatic local recovery and named versions. A player who invents a riff while warming up should be able to keep the last 30 seconds without having pressed Record. Show when the buffer is active. Keep it in memory until the player asks to keep it.

**Acceptance test.** Recover the last completed save after each of 100 interrupted writes. Restore the exact dry samples, notes and positions. A failed save must leave the previous version playable. Exercise unplugging the interface and crashing a hosted effect during recording.

## 2. Measure the work left for the player

**Target.** At least 99% exact tab F1 and a median of at most one manual note correction per 100 played notes. Report both numbers. A missing note, an extra attack and a correct pitch on the wrong string all cost the player time. Also time how long it takes a guitarist to approve a minute of music.

- Score against independently checked performances using [one-to-one matching](tests/bench/README.md). Keep the 50 ms onset tolerance and report the stricter 25 ms result alongside it.
- Report DI and mic results separately for single lines, repeated notes, ringing arpeggios and chord changes. Include uncalibrated instruments and players outside the development set. Publish counts and the weakest group alongside the average.
- Challenge the engine with the same pitch on different strings, a genuine octave, and a second attack over a ringing tail. Check both six- and seven-string guitars.
- Offer a local comparison of the original and corrected tab. Separate changing a player's preferred fingering from correcting a wrong pitch. Use shared examples only with the player's permission. Keep fresh evaluation performances out of training.

## 3. Let the guitarist play through a mistake

Loop a range, count in and record replacements. Keep every pass. Audition two versions at the same bar, choose one, and update only that section of the tab. Keep the surrounding timing, annotations and fingering edits intact.

**Acceptance test.** Replace two bars in an eight-bar take, undo, redo, save and reopen. Every sample outside the declared edit and fade region must match. Unchanged notes keep their edits. Measure live monitoring latency on physical interfaces with loopback, including plug-in latency and any missed blocks.

## 4. Write the arrangement

Build verse, chorus and bridge sections that link related riffs. Let a player correct a repeated figure once, preview all affected bars and exempt intentional variations. Add a second guitar as a separate recorded source with its own tuning and solver. Follow the player's tempo changes without moving the audio.

**Acceptance test.** Give a second guitarist the project and an exported part. They should be able to rehearse the song without the original machine, amp plug-in or calibration files. Verify section repeats, tempo changes, techniques and rests through a MusicXML round trip.

## 5. Find music by playing it

Index saved riffs locally by rhythm and pitch intervals. Play four or more notes to find matching ideas across keys and tunings. Audition the match and bring a phrase into the current song with its source intact.

**Acceptance test.** In a library of 1,000 riffs, find the intended take among the first five results for at least 90 of 100 independently replayed queries. Include changes of key, speed and instrument. Measure search time and false matches on unrelated queries.
