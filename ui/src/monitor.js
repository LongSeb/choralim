// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";

  // Both traces use the same dB scale as the live meter. They show the recent
  // peak and RMS envelope of the dry input, never simulated audio samples.
  function makeTrace(workspace) {
    const readings = workspace.querySelector(".tap-readout-pair");
    const trace = document.createElement("div");
    trace.className = "input-history";
    trace.title = "Recent dry input levels · peak and RMS";
    trace.setAttribute("aria-hidden", "true");
    trace.innerHTML = '<svg viewBox="0 0 120 100" preserveAspectRatio="none"><path/><path/></svg>';
    readings.append(trace);
    const paths = trace.querySelectorAll("path");
    const peaks = new Float32Array(120);
    const rms = new Float32Array(120);
    let last = 0;
    let maximum = 0;
    function draw(path, values, sample) {
      values.copyWithin(0, 1);
      values[values.length - 1] = sample;
      let d = "M0 100";
      for (let i = 0; i < values.length; i++) d += "L" + (i + 1) + " " + Math.round(100 - values[i]);
      path.setAttribute("d", d + "V100Z");
    }
    return (peak, level) => {
      const now = performance.now();
      if (now - last > 250) {
        peaks.fill(0);
        rms.fill(0);
        maximum = 0;
      }
      maximum = Math.max(maximum, peak);
      if (now - last < 50) return;
      draw(paths[0], peaks, maximum);
      draw(paths[1], rms, level);
      maximum = 0;
      last = now;
    };
  }

  function init() {
    const workspace = document.getElementById("workspace-signal");
    const diagram = workspace?.querySelector("#tapBLane .monitor-bus-diagram");
    if (!diagram || typeof window.choralimMonitorCommand !== "function") return;

    // The DAW owns its own insert chain. Standalone owns this rack, and
    // bridge.js owns monitor mute and the tap split in either environment.
    const summary = document.createElement("div");
    summary.className = "monitor-summary";
    summary.innerHTML = `
      <div class="monitor-summary-head mono">
        <span id="monitorInsertState" role="status"></span>
        <span id="monitorInsertLatency"></span>
      </div>
      <div id="monitorInsertName" dir="auto"></div>`;

    const rack = document.createElement("section");
    rack.className = "monitor-insert";
    rack.id = "monitorInsert";
    rack.setAttribute("aria-labelledby", "monitorRackTitle");
    rack.innerHTML = `
      <div class="rack-header">
        <h2 id="monitorRackTitle">Monitor effects</h2>
        <span class="rack-count mono"></span>
        <span class="rack-timing mono"></span>
        <button type="button" class="btn-hairline" data-action="resetEffects" hidden
                title="Restart audio processing in the current chain. Effect tails will stop.">Reset FX</button>
        <button type="button" class="btn-hairline" data-action="bypass" aria-pressed="false"
                aria-keyshortcuts="Control+Shift+B Meta+Shift+B" hidden>Bypass all</button>
        <button type="button" class="btn-hairline" data-action="choose" aria-disabled="true">Add VST3…</button>
      </div>
      <div class="rack-notice" hidden>
        <div class="insert-error" role="alert" hidden></div>
        <button type="button" class="btn-hairline" data-action="unload" hidden>Cancel</button>
      </div>
      <ol class="rack-chain" aria-label="Effects in signal order"></ol>
      <div class="rack-empty" hidden>
        <svg viewBox="0 0 88 36" width="88" height="36" aria-hidden="true">
          <path d="M4 18h10m14 0h9m14 0h9m14 0h10M14 6h14v24H14zM37 6h14v24H37zM60 6h14v24H60z"/>
          <path d="M18 12h6m17 0h6m17 0h6"/>
          <circle cx="21" cy="23" r="2"/><circle cx="44" cy="23" r="2"/><circle cx="67" cy="23" r="2"/>
        </svg>
        <div><strong>Add an amp or effect</strong>
          <p>Use an installed VST3 to shape your headphone mix.</p></div>
      </div>`;

    const label = summary.querySelector("#monitorInsertState");
    const name = summary.querySelector("#monitorInsertName");
    const latency = summary.querySelector("#monitorInsertLatency");
    const notice = rack.querySelector(".rack-notice");
    const error = rack.querySelector(".insert-error");
    const counter = rack.querySelector(".rack-count");
    const timing = rack.querySelector(".rack-timing");
    const chain = rack.querySelector(".rack-chain");
    const choose = rack.querySelector('[data-action="choose"]');
    const reset = rack.querySelector('[data-action="resetEffects"]');
    const bypass = rack.querySelector('[data-action="bypass"]');
    const cancel = rack.querySelector('[data-action="unload"]');
    const statuses = {
      empty: "Direct", scanning: "Scanning…", loading: "Loading…",
      active: "Loaded", error: "Insert error", unavailable: "Host unavailable"
    };
    let state;
    let slots = [];
    let pending = false;
    let reading = false;
    let revision = 0;
    let interval;
    let trace;
    let focusNext;
    let sampleRate = 0;
    let roundTripMs = null;

    function setText(element, value) {
      if (element.textContent !== value) element.textContent = value;
    }

    function effectName(slot) {
      return slot.name || slot.path?.split(/[\\/]/).pop()?.replace(/\.vst3$/i, "") || "VST3";
    }

    function newSlot(index) {
      const item = document.createElement("li");
      item.dataset.index = index;
      item.innerHTML = `
        <div class="slot-switch">
          <span class="slot-number mono">${String(index + 1).padStart(2, "0")}</span>
          <button type="button" class="slot-power mono" data-action="bypass" role="switch">
            <span class="slot-lamp" aria-hidden="true"></span><span></span>
          </button>
        </div>
        <button type="button" class="slot-open" data-action="editor">
          <bdi></bdi><span>Open editor</span>
        </button>
        <span class="slot-delay mono"></span>
        <div class="slot-body">
          <button type="button" data-action="earlier">
            <svg aria-hidden="true" viewBox="0 0 16 16"><path d="M8 13V3m-5 5 5-5 5 5"/></svg>
          </button>
          <button type="button" data-action="later">
            <svg aria-hidden="true" viewBox="0 0 16 16"><path d="M8 3v10m-5-5 5 5 5-5"/></svg>
          </button>
          <button type="button" data-action="unload">
            <svg aria-hidden="true" viewBox="0 0 16 16"><path d="M4 4l8 8m0-8-8 8"/></svg>
          </button>
        </div>`;
      chain.append(item);
      return item;
    }

    const samples = value => value + (value === 1 ? " sample" : " samples");
    const validDelay = value => Number.isSafeInteger(value) && value >= 0;

    function updateSlot(slot, index, locked) {
      // Keep stable nodes across telemetry refreshes for keyboard and pointer use.
      const item = chain.children[index] || newSlot(index);
      const title = effectName(slot);
      const id = (index + 1) + " · " + title;
      const byAction = key => item.querySelector('[data-action="' + key + '"]');
      const power = byAction("bypass");
      const editor = byAction("editor");
      const on = !slot.bypassed;
      power.setAttribute("aria-checked", String(on));
      setText(power.lastElementChild, on ? "On" : "Off");
      item.classList.toggle("is-off", !on);
      setText(item.querySelector(".slot-delay"), validDelay(slot.latencySamples) ? samples(slot.latencySamples) : "");
      setText(editor.querySelector("bdi"), title);
      const verb = slot.editorVisible ? "Show editor" : "Open editor";
      setText(editor.querySelector("span"), verb);
      const labels = {
        bypass: "Enable " + id, editor: title + " " + verb + " · slot " + (index + 1), unload: "Remove " + id,
        earlier: "Move " + id + " earlier", later: "Move " + id + " later"
      };
      for (const [action, text] of Object.entries(labels)) {
        const button = byAction(action);
        button.setAttribute("aria-label", text);
        button.title = text;
        const end = (action === "earlier" && !index) || (action === "later" && index === slots.length - 1);
        button.disabled = end;
        button.setAttribute("aria-disabled", String(locked || end));
      }
      power.title = (on ? "Bypass " : "Enable ") + id;
      editor.title = [title, slot.path].filter(Boolean).join("\n");
    }

    function renderLatency() {
      const { pipelineSamples, latencySamples } = state;
      const buffer = validDelay(pipelineSamples) ? pipelineSamples : 0;
      const delay = buffer + latencySamples;
      const ms = sampleRate > 0 ? (delay * 1000 / sampleRate).toFixed(2) + " ms · " : "";
      const audible = state.status === "active" && !state.bypassed && slots.some(slot => !slot.bypassed);
      if (roundTripMs > 0 && sampleRate > 0) {
        // The host already included the effects in its estimate. The FX figure is a breakdown.
        const fx = audible && validDelay(latencySamples);
        setText(latency, "Est. round trip " + roundTripMs.toFixed(1) + " ms" +
          (fx ? " · FX " + (delay * 1000 / sampleRate).toFixed(2) + " ms" : ""));
        latency.title = fx
          ? "Includes " + samples(buffer) + " for the monitor buffer and " + samples(latencySamples) + " for effects."
          : "Estimated input and output device delay.";
        return;
      }
      setText(latency, audible && validDelay(latencySamples)
        ? (buffer ? "Insert delay" : "Plug-in latency") + " · " + ms + samples(delay) : "");
      latency.title = latency.textContent
        ? samples(buffer) + " for the monitor buffer + " + samples(latencySamples) + " for effects. Device latency is separate." : "";
    }

    function render() {
      const { status, bypassed } = state;
      const busy = status === "scanning" || status === "loading";
      const unavailable = status === "unavailable";
      const focused = document.activeElement;
      const hadFocus = rack.contains(focused);
      const multi = Array.isArray(state.slots);
      slots = multi ? state.slots : status === "active" ? [{ ...state, bypassed: false }] : [];
      const max = multi ? state.maxSlots || 6 : 1;
      const enabled = slots.filter(slot => !slot.bypassed);
      const direct = bypassed || !enabled.length;
      const running = slots.length && status === "active";
      const total = enabled.length === 1 ? "1 effect" : enabled.length + " effects";
      const current = running ? (direct ? "Bypassed" : total) : statuses[status];
      setText(label, current);
      setText(name, busy ? effectName(state) : enabled.length && !bypassed
        ? enabled.map(effectName).join("  →  ") : "Dry input");
      name.title = name.textContent;
      rack.classList.toggle("is-bypassed", !!bypassed);

      renderLatency();
      setText(error, state.error || "");
      error.hidden = !state.error;
      setText(counter, slots.length + " / " + max);
      const trouble = [];
      if (Number.isSafeInteger(state.deviceXRuns) && state.deviceXRuns > 0)
        trouble.push(state.deviceXRuns + (state.deviceXRuns === 1 ? " I/O overrun" : " I/O overruns"));
      if (Number.isSafeInteger(state.lateBlocks) && state.lateBlocks > 0)
        trouble.push(state.lateBlocks + (state.lateBlocks === 1 ? " late FX block" : " late FX blocks"));
      if (state.guardSamples > 0 && !direct)
        trouble.push("+" + state.guardSamples + " samples");
      reset.hidden = !slots.length;
      reset.setAttribute("aria-disabled", String(busy || unavailable || !!state.resetting));
      setText(reset, state.resetting ? "Resetting\u2026" : "Reset FX");
      setText(timing, trouble.join(" · "));
      timing.title = trouble.length ? timing.textContent +
        (state.guardSamples > 0 ? ". An extra FX buffer is absorbing late blocks. Reset FX retries normal latency." :
            ". If these counts keep rising, increase the buffer one step in Audio I/O or bypass effects.") : "";
      setText(choose, unavailable ? "Retry" : "Add VST3…");
      choose.setAttribute("aria-disabled", String(busy || slots.length >= max && !unavailable));
      choose.title = unavailable ? "Check the plug-in host" : slots.length >= max
        ? "All effect slots are in use" : "Add a VST3 to the end of the chain";
      bypass.hidden = !slots.length;
      bypass.setAttribute("aria-disabled", String(busy || unavailable));
      bypass.setAttribute("aria-pressed", String(!!bypassed));
      bypass.title = (bypassed ? "Restore effects" : "Bypass all effects") + " (Ctrl / Cmd + Shift + B)";
      setText(bypass, bypassed ? "Restore chain" : "Bypass all");
      cancel.hidden = !!slots.length || (!busy && status !== "error");
      setText(cancel, busy ? "Cancel" : "Clear");
      notice.hidden = error.hidden && cancel.hidden;
      rack.querySelector(".rack-empty").hidden = !!slots.length || busy || unavailable;
      while (chain.children.length > slots.length) chain.lastElementChild.remove();
      slots.forEach((slot, index) => updateSlot(slot, index, busy || unavailable));
      if (hadFocus && visible()) {
        if (focusNext && !busy && focusNext.button === focused) {
          const index = focusNext.append ? focusNext.index : Math.min(focusNext.index, slots.length - 1);
          const item = chain.children[index];
          const target = item?.querySelector('[data-action="' + focusNext.action + '"]:enabled');
          (target || item?.querySelector('[data-action="editor"]') || choose).focus();
        } else if (!focused.isConnected || focused.hidden || focused.disabled) choose.focus();
      }
      if (!busy) focusNext = null;
    }

    async function run(request) {
      const poll = request.action === "state";
      if (pending || (poll && reading)) return;
      if (poll) reading = true;
      else {
        // A pending read may finish after a command, including a modal picker.
        revision++;
        pending = true;
        rack.setAttribute("aria-busy", "true");
      }
      const version = revision;
      try {
        const result = await window.choralimMonitorCommand(request);
        if (!Object.hasOwn(statuses, result?.status)) throw new Error("No response from the plug-in host.");
        if (version === revision) state = result;
      } catch (reason) {
        if (version === revision) state = { ...state, status: "unavailable", error: reason?.message || "Check the plug-in host." };
      } finally {
        if (poll) reading = false;
        else {
          pending = false;
          rack.removeAttribute("aria-busy");
        }
      }
      if (version === revision) render();
    }

    rack.addEventListener("click", event => {
      const button = event.target.closest("button");
      if (!button || button.hidden || button.disabled || button.getAttribute("aria-disabled") === "true" || pending) return;
      const item = button.closest("[data-index]");
      const index = item ? Number(item.dataset.index) : null;
      const action = button.dataset.action;
      const request = { action };
      if (item && Array.isArray(state.slots)) request.index = index;
      if (action === "choose") {
        if (state.status === "unavailable") request.action = "state";
        else focusNext = { append: true, index: slots.length, button, action: "editor" };
      } else if (action === "bypass") {
        request.bypassed = item && Array.isArray(state.slots) ? !slots[index].bypassed : !state.bypassed;
      } else if (action === "earlier" || action === "later") {
        request.action = "move";
        request.toIndex = index + (action === "earlier" ? -1 : 1);
        focusNext = { index: request.toIndex, button, action };
      } else if (action === "unload") {
        focusNext = { index: index ?? -1, button, action: "editor" };
      }
      run(request);
    });

    function visible() {
      return !workspace.hidden && !document.hidden;
    }

    window.addEventListener("keydown", event => {
      if (!visible() || bypass.hidden || bypass.getAttribute("aria-disabled") === "true" || event.defaultPrevented ||
          event.repeat || event.isComposing || document.querySelector("dialog[open]") ||
          !(event.ctrlKey || event.metaKey) || !event.shiftKey || event.altKey || event.key.toLowerCase() !== "b") return;
      event.preventDefault();
      bypass.click();
    });

    function syncVisibility() {
      clearInterval(interval);
      window.choralimMonitorLevels = undefined;
      if (!visible()) return;
      if (!rack.isConnected) {
        workspace.classList.add("has-monitor-rack");
        diagram.hidden = true;
        diagram.after(summary);
        const isolation = document.getElementById("tapBIsolationNote");
        isolation.hidden = true;
        const dryNote = document.createElement("span");
        dryNote.textContent = "Transcription uses dry DI";
        isolation.after(dryNote);
        const dry = workspace.querySelector(".lane-di");
        dry.querySelector(".pilot-jewel-indicator").before(dry.querySelector(".tap-ledger"));
        workspace.querySelector(".signal-schematic-band").after(rack);
        trace = makeTrace(workspace);
        setText(label, "Checking plug-in host…");
      }
      window.choralimMonitorLevels = (peak, rms, rate = 0, estimate = null) => {
        if (sampleRate !== rate || roundTripMs !== estimate) {
          sampleRate = rate;
          roundTripMs = estimate;
          if (state) renderLatency();
        }
        trace(peak, rms);
      };
      run({ action: "state" });
      interval = setInterval(() => run({ action: "state" }), 750);
    }

    new MutationObserver(syncVisibility).observe(workspace, { attributes: true, attributeFilter: ["hidden"] });
    document.addEventListener("visibilitychange", syncVisibility);
    syncVisibility();
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init);
  else init();
})();
