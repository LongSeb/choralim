// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";

  async function readAnnotations(file) {
    if (!Number.isSafeInteger(file.size) || file.size <= 0 || file.size > 2 * 1024 * 1024) {
      throw new Error("Choose a nonempty JSON file up to 2 MiB.");
    }
    let data;
    try {
      data = JSON.parse(await file.text());
    } catch {
      throw new Error("Couldn’t read this file as JSON. Choose another file.");
    }
    const annotations = Array.isArray(data) ? data : data?.observations;
    const neck = data?.neck;
    if (!Array.isArray(annotations) || (neck != null && (typeof neck !== "object" || Array.isArray(neck)))) {
      throw new Error("Expected an array of observations or an object with observations and an optional neck map.");
    }
    // Native validates the individual observations and fretboard coordinates.
    return { annotations, neck, name: file.name };
  }

  window.ChoralimMedia = function ({ invoke, update, announce, layouts, view, capabilities, refresh, newCameraTake }) {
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
    const model = typeof capabilities.openAIModel === "string" ? capabilities.openAIModel.trim() : "";
    const review = model || capabilities.localAnnotations
      ? button(sources, "takeOpenAI", "Review…", openReview) : null;
    if (review) review.setAttribute("aria-haspopup", "dialog");
    const transcribe = button(sources, "takeTranscribe", "Transcribe", () => importFile(pending));
    const cancel = button(sources, "takeCancelImport", "Cancel", () => discard(pending));
    let part;
    if (capabilities.guitarIsolation === true) {
      const label = document.createElement("label");
      label.className = "take-part";
      label.htmlFor = "takePart";
      label.textContent = "Part";
      part = document.createElement("select");
      part.id = label.htmlFor;
      part.className = "studio-select compact";
      part.setAttribute("aria-describedby", "takeStringHint");
      part.add(new Option("Auto", "auto"));
      part.add(new Option("Lead + backing", "lead"));
      part.add(new Option("Guitar + backing", "guitar"));
      part.add(new Option("Original", "original"));
      part.addEventListener("change", () => { paint(); refresh(); });
      label.append(part);
      controls.insertBefore(label, controls.querySelector(".take-clock"));
    }
    const retake = button(controls, "takeCameraAgain", "New camera take", previewNextTake);
    const save = button(controls, "takeSaveVideo", "Save video…", saveVideo);
    save.title = "Save the silent camera recording separately from the WAV";
    const retry = button(controls, "takeRetryVideo", "Retry video", () => loadVideo(movie.takeId));
    const note = document.createElement("span");
    note.id = "takeMediaNote";
    controls.append(note);
    review?.setAttribute("aria-describedby", note.id);
    transcribe.setAttribute("aria-describedby", note.id);
    toggle.setAttribute("aria-describedby", note.id);

    let phase, singleString, busy;
    let canAddTake, switchingCameraTake = false;
    let pending = null, camera = null, movie = null;
    let previousLayout = null;
    let error = "";
    const marking = capabilities.tracking ? " Check the detected frets or map the neck manually." : "";
    const blocked = () => switchingCameraTake || !!pending || (!!camera && !camera.ready);
    const workspace = () => controls.closest(".workspace-view");
    const previewActive = source => source === camera && !source.stopping && !source.failed;

    function partFields(video = false) {
      if (!part || singleString) return {};
      const value = part.value === "auto" && video ? "lead" : part.value;
      return value === "lead" || value === "guitar" ? { part: value } : {};
    }

    function partHint() {
      if (!part) return "";
      if (part.value === "lead") return "Isolate lead guitar, one note at a time.";
      if (part.value === "guitar") return "Isolate guitar, including chords.";
      if (part.value === "original") return "Transcribe without separating the backing track.";
      return capabilities.video ? "Lead for video imports. Original for audio and recording." : "Original audio.";
    }

    function paint() {
      const empty = phase === "empty";
      if (part) {
        part.parentElement.hidden = !empty;
        part.disabled = busy || !!singleString || (!!pending && pending.stage !== "review");
        part.title = singleString ? "Select All strings to isolate a guitar part." : partHint();
      }
      sources.hidden = !empty && !camera?.failed;
      choose.hidden = !empty || !!pending;
      choose.disabled = busy || !!camera || switchingCameraTake;
      toggle.hidden = !!pending || !capabilities.camera;
      toggle.disabled = camera ? camera.stopping : busy || switchingCameraTake;
      toggle.setAttribute("aria-pressed", String(!!camera));
      toggle.title = camera ? "Turn off camera" : "Preview and record video with the next take";
      transcribe.hidden = pending?.stage !== "review";
      transcribe.disabled = busy;
      if (review) {
        review.hidden = transcribe.hidden;
        review.disabled = busy;
        review.classList.toggle("is-active", !!pending?.review);
      }
      cancel.hidden = !["review", "reading"].includes(pending?.stage);
      save.hidden = !movie?.info?.camera;
      save.disabled = (!movie?.loaded && !movie?.failed) || !!movie?.saving || busy;
      retake.hidden = save.hidden || !capabilities.camera || !newCameraTake;
      retake.disabled = switchingCameraTake || !canAddTake || busy || !!movie?.saving;
      retake.title = !canAddTake ? "Close a take to add another" :
        "Keep this take and open a fresh camera preview. Press Record when ready.";
      retry.hidden = !movie?.failed;
      retry.disabled = !!movie?.saving;
      let message = "";
      if (pending?.stage === "reading") message = "Loading video…";
      if (pending?.stage === "review") {
        const choice = pending.review;
        message = pending.name + " · " + (choice?.openAI ? "Transcribe will send frames to OpenAI." :
          choice ? "Local annotations · " + choice.name :
            capabilities.tracking ? "On-device analysis · No API key needed." : "Video stays in this session.");
        message += choice?.neck ? " Using the file’s neck map." : marking;
        if (part && !singleString) {
          if (part.value === "auto") message += " Auto isolates the lead, one note at a time. For chords, choose Guitar + backing.";
          else message += " " + partHint();
        }
      }
      if (pending?.stage === "importing") message = "Importing…";
      if (camera && !camera.failed) message = camera.stopping ? "Turning camera off…" :
        !camera.ready ? "Starting camera…" : phase === "recording" ? "Recording video" :
          "Camera ready. Video stays in this session." +
            (camera.mapped ? " Neck map active. Check alignment." : marking);
      if (movie) message = !movie.loaded && !movie.failed ? "Loading video…" :
        movie.info?.camera ? "Session only · Save video separately without sound." :
        "Video stays in this session.";
      const warning = movie?.info?.warning;
      const summary = movie?.info?.review;
      const text = [message, typeof summary === "string" && summary, warning, error].filter(Boolean).join(" ");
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
      file.dialog?.close();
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
        view.video(blob, 0, [], null, true);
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

    function openReview() {
      const file = pending;
      if (file?.stage !== "review" || file.dialog?.open) return;
      const dialog = file.dialog = document.createElement("dialog");
      dialog.className = "take-dialog movie-review";
      dialog.setAttribute("aria-labelledby", "takeReviewTitle");
      dialog.setAttribute("aria-describedby", "takeReviewMovie");
      dialog.innerHTML = `
        <h2 class="empty-stage-title" id="takeReviewTitle">Video review</h2>
        <p id="takeReviewMovie"><span></span>
          <span class="tracking">Check the detected fretboard before transcription to guide hand tracking.</span>
        </p>
        <label><input type="radio" name="review" id="takeReviewOff">
          <span><strong>Analyze on this device</strong></span>
        </label>
        <label><input type="radio" name="review" id="takeReviewAPI">
          <span><strong>Send frames for this movie only</strong>
            When you select Transcribe, Choralim sends up to 32 JPEG frames and fretboard coordinates
            directly to the OpenAI API (<span class="mono"></span>). Frames may include faces.
            No audio is sent. API charges may apply.
            <span class="key-hint">Set <code>OPENAI_API_KEY</code> before launching Choralim to enable this option.</span>
          </span>
        </label>
        <label><input type="radio" name="review" id="takeReviewLocal">
          <span><strong>Use local annotations</strong>Choose a hand annotation JSON file up to 2 MiB. Nothing is uploaded.</span>
        </label>
        <section>
          <input type="file" id="takeAnnotations" accept=".json,application/json" hidden>
          <button type="button" class="btn-hairline">Choose JSON…</button>
          <span role="status"></span>
        </section>
        <div></div>`;
      const [off, api, local, input] = dialog.querySelectorAll("input");
      const status = dialog.querySelector('[role="status"]');
      const actions = dialog.querySelector("div");
      dialog.querySelector("#takeReviewMovie span").textContent = file.name;
      dialog.querySelector(".mono").textContent = model;
      dialog.querySelector(".tracking").hidden = !capabilities.tracking;
      api.disabled = !model || capabilities.openAIAvailable !== true;
      const keyHint = dialog.querySelector(".key-hint");
      keyHint.hidden = !api.disabled;
      if (!model) api.closest("label").remove();
      if (model && api.disabled && capabilities.openAIKeyPrompt) {
        keyHint.textContent = "A session key enables this option until you quit.";
        const add = button(dialog, "takeReviewKey", "Add API key…", async () => {
          add.disabled = true;
          try {
            const reply = await request("reviewKey");
            if (!reply.available) return;
            capabilities.openAIAvailable = true;
            api.disabled = false;
            add.hidden = keyHint.hidden = true;
            api.focus();
          } catch (failure) {
            status.textContent = failure.message;
          } finally { add.disabled = false; }
        });
        dialog.insertBefore(add, local.closest("label"));
      }
      let attachment = file.review?.annotations ? file.review : null;
      (attachment ? local : file.review?.openAI ? api : off).checked = true;
      button(actions, "takeReviewCancel", "Cancel", () => dialog.close());
      const apply = button(actions, "takeReviewApply", "Apply", () => {
        if (file !== pending || file.stage !== "review" || !dialog.open) return;
        file.review = local.checked ? attachment : api.checked && !api.disabled ? { openAI: true } : null;
        dialog.close();
        changed();
      });
      apply.className = "btn-primary-accent";
      function sync() {
        apply.disabled = local.checked && !attachment;
        if (attachment) status.textContent = attachment.name + (attachment.neck ? " · Includes neck map" : "");
      }
      dialog.addEventListener("change", sync);
      dialog.querySelector("section button").onclick = () => input.click();
      input.onchange = async () => {
        const selected = input.files[0];
        if (!selected) return;
        local.checked = true;
        attachment = null;
        status.classList.remove("has-warning");
        status.textContent = "Reading annotations…";
        sync();
        try {
          const result = await readAnnotations(selected);
          if (!dialog.open || input.files[0] !== selected) return;
          attachment = result;
          sync();
        } catch (failure) {
          if (!dialog.open || input.files[0] !== selected) return;
          status.classList.add("has-warning");
          status.textContent = failure.message;
          input.value = "";
        }
      };
      dialog.onclose = () => {
        dialog.remove();
        if (file.dialog === dialog) file.dialog = null;
      };
      sync();
      document.body.append(dialog);
      dialog.showModal();
    }

    async function importFile(file) {
      const choice = file.review;
      file.stage = "importing";
      changed();
      try {
        if (file.preview && !choice?.neck) {
          const detection = view.detecting?.();
          if (detection) await detection;
          if (file !== pending || file.stage !== "importing") return;
        }
        const fields = { singleString, neck: file.preview ? choice?.neck ?? view.neck() : null,
          ...partFields(file.preview) };
        if (choice?.openAI) fields.openAI = true;
        else if (choice?.annotations) fields.annotations = choice.annotations;
        const result = await request("import", fields);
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
        const decoded = !frame.jpeg || view.preview(frame.jpeg) !== false;
        const ready = frame.ready && decoded;
        const mapped = !!(capabilities.tracking && view.neck());
        if (source.ready !== ready || source.mapped !== mapped) {
          source.ready = ready;
          source.mapped = mapped;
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

    async function previewNextTake() {
      if (retake.hidden || retake.disabled) return;
      switchingCameraTake = true;
      paint();
      try {
        const selected = await newCameraTake();
        // A picker switch, failure, or page close must never enable a camera.
        if (switchingCameraTake && selected && phase === "empty" && !busy && !pending && !camera)
          await toggleCamera();
      } catch (failure) {
        changed(failure.message);
      } finally {
        switchingCameraTake = false;
        paint();
        refresh();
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
      const id = take.phase === "ready" && take.hasVideo ? take.takeId : null;
      if (phase === take.phase && busy === isBusy && singleString === nextString &&
          canAddTake === take.canAddTake && (movie?.takeId ?? null) === id) return;
      singleString = nextString;
      canAddTake = take.canAddTake;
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
      switchingCameraTake = false;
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
      render, blocked, partHint,
      recordFields: () => ({ ...partFields(), ...(camera?.ready ? { camera: true, neck: view.neck() } : {}) })
    };
  };
})();
