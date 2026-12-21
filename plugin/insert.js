// SPDX-License-Identifier: GPL-3.0-or-later
"use strict";
const backend = window.__JUCE__?.backend;
const byId = id => document.getElementById(id);
const send = command => backend?.emitEvent("insertCommand", command);
const show = (id, value) => {
  if (byId(id).textContent !== value) byId(id).textContent = value;
};
let action = "arm";
let copyTimeout;
byId("arm").onclick = () => send(action === "arm" ? byId("consent").value : action);
byId("clear").onclick = () => send("clear");
byId("copy").onclick = () => send("copy");
byId("input").onchange = event => send(event.target.value === "1" ? "right" : "left");

backend?.addEventListener("insertState", state => {
  const { phase, samples, rate, tab, notes, limit } = state;
  const active = phase === "armed" || phase === "recording";
  const idle = phase === "idle";
  const done = phase === "ready" || phase === "error";
  document.documentElement.dataset.theme = state.theme;
  const consent = byId("consent");
  consent.disabled = !idle;
  if (!idle) consent.value = state.requireTrack ? "arm" : "armManual";
  else if (document.body.dataset.phase && document.body.dataset.phase !== "idle") consent.value = "arm";
  const manual = consent.value === "armManual";
  document.body.dataset.phase = phase;
  show("host", state.transport);
  const tuning = state.tuning.replace(/-/g, " ").replace(/\b\w/g, letter => letter.toUpperCase());
  show("profile", tuning + (state.calibrated ? " · Calibrated" : ""));
  show("rate", rate ? (rate / 1000).toFixed(1) + " kHz · 0 samples" : "Audio unavailable");
  show("clock", (rate ? samples / rate : 0).toFixed(1) + " / " + state.maxSeconds + " s");
  show("status", {idle: "Ready", armed: "Armed", recording: "Recording",
    transcribing: "Transcribing", ready: limit ? "Take limit reached" : "Take complete",
    error: "Take interrupted"}[phase]);
  action = active ? "finish" : "arm";
  show("arm", phase === "armed" ? "Disarm" : phase === "recording" ? "Finish take" : "Arm this insert");
  byId("arm").disabled = !active && (!idle || !state.available);
  byId("input").disabled = !idle || state.inputs < 2;
  byId("input").value = String(state.channel);
  if (active) byId("setup").removeAttribute("href");
  else if (!byId("setup").hasAttribute("href")) byId("setup").href = "../ui/index.html";
  const guide = {
    idle: manual ? "Manual arm can capture this input when another track records. Check routing before arming."
      : "Requires the Live or FL Studio companion on this track. Arm this insert, then record in the DAW.",
    armed: manual ? "Any DAW recording can start capture on this input. Disarm if you switch tracks."
      : "Waiting for track confirmation and DAW recording. Allow a short lead-in before playing.",
    recording: "Capturing this input while the DAW reports Record. Stop in the DAW or finish this take.",
    transcribing: "Analyzing the take locally. The track continues to pass through."
  };
  show("guide", guide[phase] || "Each column is a note or chord. String 1 is the highest string. Clear this take to arm again.");
  show("error", state.error);
  byId("clear").disabled = !done;
  byId("copy").disabled = !notes;
  if (state.copied) {
    show("copy", "Copied");
    clearTimeout(copyTimeout);
    copyTimeout = setTimeout(() => show("copy", "Copy tab"), 1600);
  }
  show("count", phase === "ready" ? notes + (notes === 1 ? " note" : " notes") : "");
  if (tab !== undefined) show("tab", tab);
  if (!notes) show("tab", "");
  show("empty", notes ? "" : phase === "ready" ? "No notes detected. Check the input and tuning."
    : phase === "transcribing" ? "Analyzing the take…" : "Stop recording in the DAW to see your tab here.");
});
if (backend) send("refresh");
else show("status", "Open Choralim in a DAW");
