// SPDX-License-Identifier: Apache-2.0
// Installed only when the Windows host advertises WebView camera capture.
// Native takes own the transport and all audio, including microphone access.
(() => {
  "use strict";

  const maxBytes = 256 * 1024 * 1024; // Shared by all open camera takes.
  const reserve = 2 * 1024 * 1024; // Leave room for the final recorder event.
  const chunkBytes = 768 * 1024;
  const full = "Camera storage is full (256 MiB limit). Save and close a video take to free space.";
  const unavailable = "Camera recording is unavailable in this WebView.";
  const interrupted = "Camera disconnected. Check the connection and camera permissions.";
  const failure = error => ({ ok: false, error });
  const cancelled = () => ({ ok: false, cancelled: true });
  const stopTracks = stream => stream?.getTracks().forEach(track => track.stop());

  function readChunk(blob, offset) {
    if (!Number.isSafeInteger(offset) || offset < 0 || offset >= blob.size)
      return failure("Invalid video range.");
    return new Promise(resolve => {
      const reader = new FileReader();
      reader.onload = () => resolve({ ok: true, data: reader.result.split(",")[1] });
      reader.onerror = () => resolve(failure("Couldn’t read the camera video."));
      reader.readAsDataURL(blob.slice(offset, offset + chunkBytes));
    });
  }

  window.ChoralimWebCamera = function (invoke) {
    const clips = new Map();
    let source = null, currentId = 0, phase = "empty", disposed = false;
    let cameraError = "";
    let download = null;

    function remaining() {
      let bytes = maxBytes;
      for (const clip of clips.values()) bytes -= clip.bytes;
      return bytes;
    }

    function finalize(clip, error = "") {
      if (!clip.parts) return;
      clearTimeout(clip.timer);
      const recorder = clip.recorder;
      if (recorder) recorder.ondataavailable = recorder.onstop = recorder.onerror = null;
      if (!error && clip.bytes) {
        clip.blob = new Blob(clip.parts, { type: recorder.mimeType || "video/webm" });
      } else {
        clip.error = error || "The camera recorded no video.";
        clip.bytes = 0;
      }
      clip.parts = clip.recorder = null;
      clip.resolve();
    }

    function shutdown(warning = "") {
      const old = source;
      source = null;
      cameraError = warning;
      if (!old) return;
      const clip = old.clip;
      if (clip?.parts) {
        clip.warning = warning;
        clearTimeout(clip.timer);
        // stop() queues one last dataavailable before stop. A ready take
        // can reach media.js before either event has been dispatched.
        clip.timer = setTimeout(() => finalize(clip, "Camera video didn’t finish saving."), 5000);
        try {
          if (clip.recorder?.state !== "inactive") clip.recorder?.stop();
        } catch {
          finalize(clip, "Couldn’t finish the camera recording.");
        }
      }
      clearTimeout(old.startup);
      stopTracks(old.stream);
      if (old.video) old.video.srcObject = null;
    }

    async function enable() {
      if (disposed || phase !== "empty" || source) return failure("Choose a new take first.");
      if (!navigator.mediaDevices?.getUserMedia || !window.MediaRecorder ||
          MediaRecorder.isTypeSupported?.("video/webm") === false) return failure(unavailable);
      if (remaining() <= reserve) return failure(full);
      const owner = source = {};
      cameraError = "";
      try {
        const stream = await navigator.mediaDevices.getUserMedia({
          audio: false,
          video: { width: { ideal: 1280 }, height: { ideal: 720 }, frameRate: { ideal: 30, max: 30 } }
        });
        if (owner !== source) {
          stopTracks(stream);
          return cancelled();
        }
        owner.stream = stream;
        const [track] = stream.getVideoTracks();
        if (!track || track.readyState === "ended" || stream.getAudioTracks().length) {
          shutdown();
          return failure("A video-only camera stream is required.");
        }
        track.onended = () => { if (owner === source) shutdown(interrupted); };
        const video = owner.video = document.createElement("video");
        video.muted = video.playsInline = true;
        video.srcObject = stream;
        owner.canvas = document.createElement("canvas");
        owner.context = owner.canvas.getContext("2d");
        if (!owner.context) {
          shutdown();
          return failure("Camera preview is unavailable.");
        }
        // A camera can open successfully but never supply a frame. Let the
        // regular preview poll surface the error even if play() stays pending.
        const failed = () => { if (owner === source) shutdown("Camera preview couldn’t start."); };
        owner.startup = setTimeout(failed, 10000);
        video.play()?.catch(failed);
        return { ok: true };
      } catch (error) {
        if (owner !== source) return failure(cameraError || interrupted);
        shutdown();
        return failure(error.name === "NotAllowedError" ?
          "Allow camera access in Windows Settings and the studio." :
          "Couldn’t start the camera. Check the connection and close other camera apps.");
      }
    }

    function preview() {
      if (!source) return failure(cameraError || "Camera is off.");
      const { video, canvas, context } = source;
      if (!video || video.readyState < 2 || !video.videoWidth || !video.videoHeight)
        return { ok: true, ready: false };
      try {
        const scale = Math.min(1, 480 / Math.max(video.videoWidth, video.videoHeight));
        const width = Math.round(video.videoWidth * scale), height = Math.round(video.videoHeight * scale);
        if (canvas.width !== width || canvas.height !== height) {
          canvas.width = width;
          canvas.height = height;
        }
        context.drawImage(video, 0, 0, width, height);
        const jpeg = canvas.toDataURL("image/jpeg", 0.7).split(",")[1];
        source.ready = !!jpeg;
        if (source.ready) clearTimeout(source.startup);
        return { ok: true, ready: source.ready, jpeg };
      } catch {
        shutdown("Camera preview stopped.");
        return failure(cameraError);
      }
    }

    function recordFields(fields = {}) {
      if (source) source.armed = source.ready && fields.camera === true;
      if (fields.camera !== true) return fields;
      const { camera, ...native } = fields;
      if (source?.armed) source.neck = fields.neck;
      return native;
    }

    function start(take) {
      const owner = source;
      const clip = owner.clip = {
        id: take.takeId, parts: [], bytes: 0, neck: owner.neck, warning: "",
        offsetSeconds: Number.isFinite(take.durationSec) ? Math.max(0, take.durationSec) : 0
      };
      clip.done = new Promise(resolve => { clip.resolve = resolve; });
      clips.set(clip.id, clip);
      try {
        const recorder = clip.recorder = new MediaRecorder(owner.stream, {
          mimeType: "video/webm", videoBitsPerSecond: 2000000
        });
        recorder.ondataavailable = ({ data }) => {
          if (!clip.parts || !data.size) return;
          if (data.size > remaining()) {
            if (owner === source) shutdown(full);
            finalize(clip, full);
            return;
          }
          clip.parts.push(data);
          clip.bytes += data.size;
          if (remaining() <= reserve && owner === source) shutdown(full);
        };
        recorder.onerror = () => {
          if (owner === source) shutdown("Camera recording failed.");
          finalize(clip, "Camera recording failed.");
        };
        recorder.onstop = () => {
          if (owner === source) shutdown("Camera recording ended early.");
          finalize(clip);
        };
        recorder.start(1000);
        clip.timer = setTimeout(() => shutdown("Camera reached the five-minute limit."), 300000);
      } catch {
        shutdown(unavailable);
        finalize(clip, unavailable);
      }
    }

    function forget(clip) {
      finalize(clip, "Camera take closed.");
      if (download?.id === clip.id) revokeDownload();
      clips.delete(clip.id);
      clip.blob = null;
    }

    function update(take) {
      if (disposed) return take;
      phase = take.phase;
      currentId = take.takeId;
      if (source?.clip && (phase !== "recording" || currentId !== source.clip.id)) shutdown();
      if (source && !source.clip && phase !== "empty") {
        if (phase === "recording" && source.armed) start(take);
        else shutdown();
      }
      // An empty transport can still have open alternates. Only full
      // native snapshots carry the roster, and their rows use "id".
      for (const clip of clips.values()) {
        if (clip.id === currentId) continue;
        if (Array.isArray(take.takes) ? !take.takes.some(row => row.id === clip.id) : phase === "empty")
          forget(clip);
      }
      const clip = clips.get(currentId);
      if (!clip) return take;
      if (clip.error) return { ...take, hasVideo: false, error: take.error || clip.error };
      return { ...take, hasVideo: true };
    }

    function revokeDownload() {
      if (!download) return;
      clearTimeout(download.timer);
      URL.revokeObjectURL(download.url);
      download = null;
    }

    async function save(clip) {
      const name = "Choralim Camera " + clip.id + ".webm";
      let writer;
      try {
        if (window.showSaveFilePicker) {
          const file = await window.showSaveFilePicker({
            suggestedName: name, types: [{ description: "Silent video", accept: { "video/webm": [".webm"] } }]
          });
          if (!clip.blob) return cancelled();
          writer = await file.createWritable();
          if (!clip.blob) {
            await writer.abort();
            return cancelled();
          }
          await writer.write(clip.blob);
          await writer.close();
          return { ok: true };
        }
        const link = document.createElement("a");
        if (!("download" in link) || !URL.createObjectURL || navigator.userActivation?.isActive === false)
          return failure("Video downloads are unavailable here. The video stays in this session.");
        revokeDownload();
        link.download = name;
        link.href = URL.createObjectURL(clip.blob);
        download = { id: clip.id, url: link.href, timer: setTimeout(revokeDownload, 30000) };
        link.click();
        return { ok: true, downloadRequested: true };
      } catch (error) {
        if (writer) {
          try { await writer.abort(); } catch { /* The failed write may already have closed the file. */ }
        }
        if (download?.id === clip.id) revokeDownload();
        return error.name === "AbortError" ? cancelled() : failure("Couldn’t save the camera video.");
      }
    }

    async function command(request) {
      const { action, takeId } = request;
      if (action === "enable") return enable();
      if (action === "disable") {
        shutdown();
        return { ok: true };
      }
      if (action === "preview") return preview();
      const clip = clips.get(takeId);
      if (!clip || !["info", "chunk", "saveVideo"].includes(action)) return invoke(request);
      if (phase !== "ready" || currentId !== takeId) return failure("Select a finished video take.");
      if (clip.parts) await clip.done;
      if (clips.get(takeId) !== clip || currentId !== takeId) return failure("Camera take closed.");
      if (clip.error) return failure(clip.error);
      if (action === "saveVideo") return save(clip);
      if (action === "chunk") return readChunk(clip.blob, request.offset);
      return {
        ok: true, video: true, camera: true, bytes: clip.bytes, mime: clip.blob.type,
        offsetSeconds: clip.offsetSeconds, hints: [], neck: clip.neck, warning: clip.warning
      };
    }

    function dispose() {
      window.removeEventListener("pagehide", dispose);
      disposed = true;
      shutdown();
      for (const clip of clips.values()) forget(clip);
      revokeDownload();
    }

    window.addEventListener("pagehide", dispose);
    return { invoke: command, update, recordFields, dispose };
  };
})();
