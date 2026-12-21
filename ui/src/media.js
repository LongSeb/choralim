// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";

  window.ChoralimMedia = function ({ invoke, update, announce, layouts, view, capabilities, refresh }) {
    const controls = document.querySelector("#takeTransport .take-controls");
    const sources = document.createElement("div");
    sources.className = "take-media";
    sources.setAttribute("role", "group");
    sources.setAttribute("aria-label", "Take source");
    controls.insertBefore(sources, controls.querySelector(".take-clock"));

    function button(parent, id, text, handler) {
      const element = document.createElement("button");
      element.type = "button";
      element.className = "btn-hairline";
      element.id = id;
      element.textContent = text;
      element.addEventListener("click", handler);
      parent.append(element);
      return element;
    }

    const choose = button(sources, "takeImport", "Import…", chooseFile);
    choose.title = capabilities.video ? "Import audio or video" : "Import audio";
    const toggle = button(sources, "takeCamera", "Camera", toggleCamera);
    const transcribe = button(sources, "takeTranscribe", "Transcribe", () => importFile(pending));
    const cancel = button(sources, "takeCancelImport", "Cancel", () => discard(pending));
    const save = button(controls, "takeSaveVideo", "Save video…", saveVideo);
    save.title = "Save the silent camera recording separately from the WAV";
    const retry = button(controls, "takeRetryVideo", "Retry video", () => loadVideo(movie.takeId));
    const note = document.createElement("span");
    note.id = "takeMediaNote";
    controls.append(note);
    transcribe.setAttribute("aria-describedby", note.id);
    toggle.setAttribute("aria-describedby", note.id);

    let phase, singleString, busy;
    let pending = null, camera = null, movie = null;
    let previousLayout = null;
    let error = "";
    const marking = capabilities.tracking ? " Map two frets to guide fingering (optional)." : "";
    const blocked = () => !!pending || (!!camera && !camera.ready);
    const workspace = () => controls.closest(".workspace-view");
    const previewActive = source => source === camera && !source.stopping && !source.failed;

    function paint() {
      const empty = phase === "empty";
      sources.hidden = !empty && !camera?.failed;
      choose.hidden = !empty || !!pending;
      choose.disabled = busy || !!camera;
      toggle.hidden = !!pending || !capabilities.camera;
      toggle.disabled = camera ? camera.stopping : busy;
      toggle.setAttribute("aria-pressed", String(!!camera));
      toggle.title = camera ? "Turn off camera" : "Preview and record video with the next take";
      transcribe.hidden = pending?.stage !== "review";
      transcribe.disabled = busy;
      cancel.hidden = !["review", "reading"].includes(pending?.stage);
      save.hidden = !movie?.info?.camera;
      save.disabled = (!movie?.loaded && !movie?.failed) || !!movie?.saving || busy;
      retry.hidden = !movie?.failed;
      retry.disabled = !!movie?.saving;
      let message = "";
      if (pending?.stage === "reading") message = "Loading video…";
      if (pending?.stage === "review") message = pending.name + " · Video stays in this session." + marking;
      if (pending?.stage === "importing") message = "Importing…";
      if (camera && !camera.failed) message = camera.stopping ? "Turning camera off…" :
        !camera.ready ? "Starting camera…" : phase === "recording" ? "Recording video" :
          "Camera ready. Video stays in this session." + marking;
      if (movie) message = !movie.loaded && !movie.failed ? "Loading video…" :
        movie.info?.camera ? "Session only · Save video separately without sound." :
        "Video stays in this session.";
      const warning = movie?.info?.warning;
      const text = [message, warning, error].filter(Boolean).join(" ");
      if (note.textContent !== text) note.textContent = text;
      note.hidden = !text;
      note.classList.toggle("has-warning", !!(warning || error));
    }

    function changed(message = "") {
      error = message;
      paint();
      refresh();
      if (note.textContent) announce(note.textContent);
    }

    async function request(action, fields) {
      const result = await invoke({ action, ...fields });
      if (!result?.ok && !result?.cancelled) throw new Error(result?.error || "No media response. Try again.");
      return result;
    }

    function reveal() {
      const mode = layouts.mode();
      if (mode === "pitch" || mode === "hidden") {
        previousLayout = { mode, workspace: workspace() };
        layouts.show("split");
      }
    }

    function clearView() {
      view.video(null, 0, []);
      if (previousLayout && previousLayout.workspace === workspace() && layouts.mode() === "split") {
        layouts.show(previousLayout.mode);
      }
      previousLayout = null;
    }

    // Only one native read at a time. A cancelled import or switched take
    // invalidates its owner even when the same take is selected again.
    async function readVideo(owner, { bytes, mime }) {
      if (!Number.isSafeInteger(bytes) || bytes <= 0) throw new Error("No video data available.");
      const parts = [];
      for (let offset = 0; offset < bytes;) {
        const { data } = await request("chunk", { takeId: owner.takeId, offset });
        if (owner !== movie && (owner !== pending || owner.stage !== "reading")) return null;
        const decoded = atob(data || "");
        if (!decoded.length || decoded.length > bytes - offset) throw new Error("Incomplete video data.");
        const chunk = new Uint8Array(decoded.length);
        for (let i = 0; i < decoded.length; i++) chunk[i] = decoded.charCodeAt(i);
        parts.push(chunk);
        offset += chunk.length;
      }
      return new Blob(parts, { type: mime });
    }

    async function discard(file, message = "") {
      if (file !== pending || file.stage === "discarding") return;
      file.stage = "discarding";
      if (file.preview) clearView();
      paint();
      try {
        await request("discard");
      } catch (failure) {
        message = failure.message;
      }
      pending = null;
      changed(message);
      if (phase === "empty") choose.focus();
    }

    async function chooseFile() {
      const file = pending = { stage: "choosing", takeId: 0 };
      changed();
      try {
        const result = await request("choose");
        if (result.cancelled) {
          pending = null;
          changed();
          choose.focus();
          return;
        }
        if (phase !== "empty" || file.stale) return discard(file);
        if (!result.video) return importFile(file);
        file.name = result.name;
        file.stage = "reading";
        changed();
        const blob = await readVideo(file, result);
        if (file !== pending || file.stage !== "reading") return;
        file.preview = true;
        file.stage = "review";
        reveal();
        view.video(blob, 0, []);
        changed();
        transcribe.focus();
      } catch (failure) {
        if (pending !== file) return;
        if (file.stage !== "choosing") return discard(file, failure.message);
        pending = null;
        changed(failure.message);
        choose.focus();
      }
    }

    async function importFile(file) {
      file.stage = "importing";
      changed();
      try {
        const result = await request("import", { singleString, neck: file.preview ? view.neck() : null });
        if (!result.take) throw new Error("No take received. Try importing again.");
        pending = null;
        if (file.preview) clearView();
        update(result.take);
        changed();
      } catch (failure) {
        if (file.preview && phase === "empty") {
          file.stage = "review";
          changed(failure.message);
          transcribe.focus();
        } else await discard(file, failure.message);
      }
    }

    function stopPreview() {
      clearTimeout(camera.timer);
      camera = null;
      if (!movie) clearView();
    }

    async function disableCamera(message = "") {
      const source = camera;
      clearTimeout(source.timer);
      source.ready = false;
      source.failed = false;
      source.stopping = true;
      changed();
      try {
        await request("disable");
        if (camera !== source) return;
        stopPreview();
        changed(message);
      } catch (failure) {
        if (camera !== source) return;
        source.stopping = false;
        source.failed = true;
        changed(failure.message + " Press Camera to retry turning it off.");
      }
    }

    async function poll(source) {
      try {
        const frame = await request("preview");
        if (!previewActive(source)) return;
        if (frame.jpeg) view.preview(frame.jpeg);
        if (source.ready !== frame.ready) {
          source.ready = frame.ready;
          changed();
        }
        source.timer = setTimeout(() => poll(source), 100);
      } catch (failure) {
        if (!previewActive(source)) return;
        if (phase === "recording") {
          stopPreview();
          changed(failure.message);
        } else await disableCamera(failure.message);
      }
    }

    async function toggleCamera() {
      if (camera) return disableCamera();
      const source = camera = { ready: false, stopping: false };
      changed();
      try {
        await request("enable");
        if (!previewActive(source)) return;
        reveal();
        poll(source);
      } catch (failure) {
        if (!previewActive(source)) return;
        camera = null;
        changed(failure.message);
      }
    }

    async function loadVideo(takeId) {
      const target = movie = { takeId };
      error = "";
      paint();
      try {
        const info = await request("info", { takeId });
        if (target !== movie) return;
        target.info = info;
        paint();
        const blob = await readVideo(target, info);
        if (target !== movie) return;
        reveal();
        view.video(blob, info.offsetSeconds, info.hints, info.neck);
        target.loaded = true;
        paint();
        announce(note.textContent);
      } catch (failure) {
        if (target !== movie) return;
        target.failed = true;
        changed(failure.message);
      }
    }

    async function saveVideo() {
      const target = movie;
      target.saving = true;
      error = "";
      paint();
      try {
        const result = await request("saveVideo", { takeId: target.takeId });
        if (target === movie && !result.cancelled) announce(result.downloadRequested ? "Silent video download requested." : "Silent video saved.");
      } catch (failure) {
        if (target === movie) changed(failure.message);
      } finally {
        target.saving = false;
        paint();
      }
    }

    function render(take, isBusy, nextString) {
      singleString = nextString;
      const id = take.phase === "ready" && take.hasVideo ? take.takeId : null;
      if (phase === take.phase && busy === isBusy && (movie?.takeId ?? null) === id) return;
      const wasRecording = phase === "recording";
      if (phase !== take.phase) error = "";
      phase = take.phase;
      busy = isBusy;
      if (phase !== "empty" && pending) {
        if (pending.stage === "choosing") pending.stale = true;
        if (["reading", "review"].includes(pending.stage)) discard(pending);
      }
      if (camera && phase !== "recording" && (phase !== "empty" || wasRecording)) {
        // Native owns shutdown after recording. A project switch during
        // preview, on the other hand, still needs an explicit release.
        if (wasRecording || phase === "transcribing") stopPreview();
        else if (!camera.stopping && !camera.failed) disableCamera();
      }
      if (movie && movie.takeId !== id) {
        movie = null;
        error = "";
        clearView();
      }
      if (id != null && !movie) loadVideo(id);
      paint();
    }

    window.addEventListener("pagehide", () => {
      if (camera) {
        stopPreview();
        if (phase === "empty") invoke({ action: "disable" }).catch(() => {});
      }
      if (pending?.stage === "choosing") pending.stale = true;
      if (["reading", "review"].includes(pending?.stage)) discard(pending);
      if (movie) {
        movie = null;
        clearView();
      }
    });

    return {
      render, blocked,
      recordFields: () => camera?.ready ? { camera: true, neck: view.neck() } : {}
    };
  };
})();
