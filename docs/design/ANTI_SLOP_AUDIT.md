# Desktop UI review

Reviewed the in-progress WebView in Chrome at 1280 × 760 and read the HTML, both stylesheets and the bridge. The preview has no native audio host. The signal findings below describe what the code displays, without making any audio measurements. Line numbers refer to the working copy at each pass.

## Second pass · Addressed in the working copy

The [WebView tests](../../tests/ui/bridge.test.cjs) now cover denied browser storage, independent saves for different pickups and custom tunings, explicit replacement, and preview wording. Signal distinguishes a quiet input from an active signal and clears the channel label when disconnected. The standalone host also omits the impedance when the driver supplies no channel name.

The findings below describe the original behavior and the changes requested during review.

### P1 · 9. A failed save gets a success message

`ui/src/bridge.js:2488–2492,2564–2570` · `ui/index.html:581`

After twelve simulated plucks, I blocked writes to browser storage and saved “Tele”. The preview said “Example saved · Tele” even though there was no stored entry. The bridge also sends a second announcement claiming a guitar profile was saved.

Have `persistPreviewProfiles()` return `true` after the write and `false` in the catch block. Set the existing live region to “Example saved in this browser.” on success or “Storage unavailable. This example lasts until you reload.” on failure. Remove the duplicate `announce()` call.

### P1 · 10. Two pickup settings can overwrite one another

`ui/src/bridge.js:1820,1835–1840,2460–2486`

The browser preview keys an example by a simplified guitar name and preset. Saving “Tele” in Drop D on the neck pickup and again on the bridge replaces the first setup. The same collision applies to different manual tunings based on that preset. The picker omits the tuning.

Give each new example its own ID with `crypto.randomUUID()`. Reuse a loaded ID only for an explicit “Replace example” action. Include the tuning in the picker text and its render signature. Use “Tele · Bridge · Drop D” or “Tele · Bridge · D A D G A D” for a custom tuning, low to high.

### P1 · 11. A quiet input looks armed for recording

`ui/index.html:745–746,863` · `ui/src/bridge.js:1173–1189`

The “CAPTURE” field changes from “ARMED” to “STREAMING” when input RMS crosses −72 dB. A player can reasonably read “ARMED” as ready to record, even though Record says recording is unavailable. A signal level cannot tell us the transport state.

Remove the CAPTURE row and its `#tapAIntegrityVal` branch. The adjacent “No input”, “Listening” and “Dry DI active” states already describe the input. Use “Armed” only when the transport reports it.

### P2 · 12. The input strip assumes a high-impedance jack

`ui/index.html:617–618` · `ui/src/bridge.js:128,1033–1035`

With no device open, the strip reads “HI-Z INPUT” and hovering over “NO INPUT” shows “CH 1 · HI-Z”. In a DAW, a track might be playing back a file. Neither a channel number nor an impedance setting follows from that.

Use “Input” as the heading. Start with an empty channel label and clear the title when disconnected. Show the channel supplied by the device, or “Track input” in insert mode. Reserve “Hi-Z” for a hardware setting the host can verify.

### P2 · 13. The calibration tab still calls a completed example locked

`ui/src/bridge.js:892–895,1722–1725,2531–2533`

After completing a simulated six-string sequence the prompt reads “Example complete.” but the tab tooltip says “All 6 strings locked”. Reopening an example announces a loaded guitar profile.

When disconnected, set the title to “Calibration preview · 6 of 6 strings” and use “Example loaded · Tele” in the save feedback region. Keep the measured profile wording for the native bridge.

## First pass · Addressed in the working copy

The original findings below retain their original line numbers. On recheck, Signal showed “No input” and hid drop counts. Buffer duration has its own label (`ui/src/bridge.js:989–990,1175–1179,1278`). “Check input” opened Signal and the tab preview followed the selected tuning (`ui/index.html:863–864,881–904`). The empty staff no longer shows a confidence cutoff.

Ctrl+Enter started the example. Simulated pitches read “Example” and the sequence ended with “Example complete.” (`ui/src/bridge.js:1665–1667,1722–1725,3199–3206`). The nested ledger frame and outlined badges are gone (`ui/styles/studio.css:3192–3205,3243–3247`). “Overtones”, “Pitch analysis” and “12th-fret check” replace the old labels (`ui/index.html:495,720`, `ui/src/bridge.js:3462`).

### P1 · 1. Signal says the input is locked when no device is open

`ui/index.html:726–728,777,845` · `ui/src/bridge.js:959–960,1060–1068,1168–1186`

The preview shows a lit blue jewel, “PRE-FX LOCKED” and two green zero-drop counters alongside “NO AUDIO DEVICE”. A muted or disconnected musician gets conflicting guidance. The second counter also exposes “SPSC RING”, an implementation detail.

Start with an unlit `#tapAJewel` and “No input”. Use the same device-ready check as `#tapAIntegrityVal` for both the lamp and text. Show “Listening” for an open, quiet input and “Dry DI active” with signal. Hide the drop count until the host reports one. Keep it in one place as “Dropped samples · 0”. In preview, label the monitor switch “Preview only” or disable it until there is an output.

### P1 · 2. Buffer duration is presented as round-trip latency

`ui/src/bridge.js:962–990,1038–1055,3029–3037` · `ui/index.html:232,812,821`

When the bridge supplies no latency, the fallback divides one buffer by the sample rate. The I/O popover then calls that value “ms RTL”. The signal view also shows a fixed “0.0 MS ADDED LATENCY” when the output is idle.

Keep device round trip, one buffer and plug-in delay separate. For example, show “48 kHz · 128 samples” with “2.67 ms per buffer” in the popover. Reserve “Round trip” for a value with that provenance. Show “Plug-in delay · 0 samples” only when reported by the host. Drop the duplicate latency line from the monitor path.

### P1 · 3. Empty workspaces advertise unavailable actions

`ui/index.html:886–905,924–926,945–975` · `ui/src/bridge.js:3190–3217`

Record directs the player to arm or import a file. Tablature offers score opening, export formats and five editing shortcuts. The browser view exposes no such controls. Its shortcut handler switches workspaces. “8 BARS” and the transcription stages make the empty ruler look like a take.

Use “Recording is unavailable in this build.” with a working “Check input” button that calls `setWorkspace("signal")`. For Tablature use “Tab preview · Lines follow the tuning in Calibrate.” Keep the string labels. Hide the process strip, file extensions and shortcut rail until their actions are available in the current host.

### P1 · 4. Simulated plucks become “LIVE” readings

`ui/src/bridge.js:1653–1663,1723–1734,2714–2734` · `ui/index.html:418,484`

The initial preview prompt is clear. Once a sequence begins, it tells the player to pluck a physical string and displays calculated preview pitches as “LIVE”. Completion says “All strings measured.”

Keep the explicit preview button. When disconnected, use “Simulate pluck”, “Example · 82.41 Hz” and “Use Simulate pluck for string 6 (E2), 1 of 3.” Finish with “Example complete.” Reserve live and measured labels for native input. At rest, display the target frequency only.

### P1 · 5. The empty staff explains an internal cutoff

`ui/index.html:947–951` · `ui/styles/studio.css:3486–3504`

“Notes ≥ 85% remain silent” sounds like a playback rule. The underlined sample 9 has no musical context.

Remove `.confidence-policy-note` from the empty state. When an actual position needs review, draw just a 2px underline using `var(--telemetry-warn)`. On selection, offer “E4 · String 2, fret 5” and “Move to string 1, open” when that string is free. Keep the cutoff in code.

### P2 · 6. Check the advertised calibration shortcut

`ui/index.html:488` · `ui/src/bridge.js:3202–3216,3467–3472`

The start button exposes Ctrl/Cmd+Enter to assistive technology. The browser handler handles workspace numbers and Escape. Bind Ctrl/Cmd+Enter to `startCalibrationSession()` in Calibrate when the start button is enabled and visible. Ignore repeats, text editing and open popovers. If the native host owns the shortcut, scope the hint to that host.

### P2 · 7. Trim the remaining calibration chrome

`ui/styles/studio.css:3179–3201,3204–3212,3239–3247` · `ui/index.html:543,569–578`

The profile footer encloses a second bordered panel for two readings. Six or seven outlined “WAIT” badges repeat the unfilled indicators. This is the remaining instance of nested framing.

Use `.cal-env-ledger { background: transparent; border: 0; padding: 0; }` and keep its middle divider. Set `.cal-rail-badge` to plain text with no border or fill in all states. Keep “Ready”, “Pluck” and “Locked” alongside the shape cues.

### P2 · 8. Describe the trace in playing terms

`ui/index.html:498,514–520,721` · `ui/src/bridge.js:2121,3463`

“Harmonic & Inharmonicity Signature”, “Analysis Ring” and the spoken “12th-Fret Pro Pass” mix engineering terms with product tiers. The empty trace repeats a second pluck instruction.

Use “Overtones”, “Pitch analysis” and “12th-fret check enabled”. Keep the B and pickup readouts, with accessible labels “String stiffness coefficient” and “Pickup distance as a fraction of scale length”. Leave the empty trace quiet while the instruction above it guides the player.

## Earlier cleanup

The KPI grid, customer-facing milestone names and exclamation marks have stayed out. The second pass also found no nested profile panel. Milestone names remain in source comments only. Both themes use semantic tokens in `ui/styles/tokens.css`. No hardcoded component hex colors, icon fonts or decorative loading loops surfaced in this pass.
