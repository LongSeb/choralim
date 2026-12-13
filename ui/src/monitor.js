// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";

  function init() {
    const workspace = document.getElementById("workspace-signal");
    const diagram = workspace?.querySelector("#tapBLane .monitor-bus-diagram");
    if (!diagram || typeof window.choralimMonitorCommand !== "function") return;

    // Only the standalone host provides this command. Leave the DAW's routing
    // and delay display intact, and never take ownership of the output switch.
    const rack = document.createElement("div");
    rack.className = "monitor-insert";
    rack.id = "monitorInsert";
    rack.setAttribute("role", "group");
    rack.setAttribute("aria-label", "Monitor insert");
    rack.innerHTML = `
      <div class="insert-face">
        <svg class="insert-path" viewBox="0 0 52 32" aria-hidden="true">
          <path class="insert-through" d="M5 16h5v9h32v-9h5"/>
          <path class="insert-fx" d="M5 16h5V8h9m14 0h9v8h5M19 3h14v10H19z"/>
          <circle cx="3" cy="16" r="2.5"/><circle cx="49" cy="16" r="2.5"/>
        </svg>
        <div class="insert-display" role="status" aria-atomic="true">
          <span class="insert-state mono" id="monitorInsertState"></span>
          <bdi class="insert-name" id="monitorInsertName"></bdi>
        </div>
        <div class="insert-controls">
          <button type="button" class="btn-hairline" data-action="choose">Load VST3…</button>
          <button type="button" class="btn-hairline" data-action="bypass" aria-pressed="false"
            aria-keyshortcuts="Control+Shift+B Meta+Shift+B" hidden>Bypass</button>
          <button type="button" class="btn-hairline" data-action="editor" hidden>Open editor
            <svg viewBox="0 0 12 12" width="12" height="12" aria-hidden="true">
              <path d="M2 10 10 2M3 2h7v7" fill="none" stroke="currentColor" stroke-width="1.4"/>
            </svg>
          </button>
          <button type="button" class="btn-hairline is-muted" data-action="unload" hidden>Remove</button>
        </div>
      </div>
      <div class="insert-note mono">
        <span>Recording stays dry</span>
        <span id="monitorInsertLatency"></span>
      </div>
      <div class="insert-error" role="alert" hidden></div>`;

    const label = rack.querySelector(".insert-state");
    const name = rack.querySelector(".insert-name");
    const latency = rack.querySelector("#monitorInsertLatency");
    const error = rack.querySelector(".insert-error");
    const buttons = rack.querySelectorAll("button");
    const [choose, bypass, editor, unload] = buttons;
    const statuses = {
      empty: "No effect loaded", scanning: "Scanning…", loading: "Loading…",
      active: "Loaded", error: "Insert error", unavailable: "Host unavailable"
    };
    let state;
    let pending = false;
    let reading = false;
    let revision = 0;
    let interval;

    function setText(element, value) {
      if (element.textContent !== value) element.textContent = value;
    }

    function render() {
      const { status, bypassed, latencySamples, path } = state;
      const active = status === "active";
      const busy = status === "scanning" || status === "loading";
      const focused = document.activeElement;
      const title = state.name || path?.split(/[\\/]/).pop()?.replace(/\.vst3$/i, "");
      rack.dataset.route = active && !bypassed ? "fx" : "direct";
      setText(label, "VST3 · " + (active && bypassed ? "Bypassed" : statuses[status]));
      setText(name, title || (status === "empty" ? "Add an amp or effect" : "Monitor insert"));
      name.title = [title, path].filter(Boolean).join("\n");
      const buffer = Number.isSafeInteger(state.pipelineSamples) && state.pipelineSamples > 0
        ? state.pipelineSamples : 0;
      const delay = buffer + latencySamples;
      setText(latency, active && !bypassed && Number.isSafeInteger(latencySamples) && latencySamples >= 0
        ? `${buffer ? "Insert delay" : "Plug-in latency"} · ${delay} ${delay === 1 ? "sample" : "samples"}` : "");
      latency.title = buffer && !bypassed
        ? `${buffer} samples for the monitor buffer + ${latencySamples} for the effect. Device latency is separate.` : "";
      setText(error, state.error || "");
      error.hidden = !state.error;
      choose.hidden = active;
      choose.setAttribute("aria-disabled", String(busy));
      setText(choose, status === "unavailable" ? "Retry" : status === "error" ? "Retry VST3…" : "Load VST3…");
      bypass.hidden = editor.hidden = !active;
      unload.hidden = !active && !busy && status !== "error";
      setText(unload, active ? "Remove" : busy ? "Cancel" : "Clear");
      bypass.setAttribute("aria-pressed", String(active && !!bypassed));
      bypass.title = (bypassed ? "Restore effect" : "Bypass effect") + " (Ctrl / Cmd + Shift + B)";
      if (visible() && rack.contains(focused) && focused.hidden) (active ? editor : choose).focus();
    }

    async function run(action) {
      const poll = action === "state";
      if (pending || (poll && reading)) return;
      if (poll) {
        reading = true;
      } else {
        // A pending read may finish after a button command. Never let its
        // stale snapshot undo the user's choice, even during a file dialog.
        revision++;
        pending = true;
        rack.setAttribute("aria-busy", "true");
        for (const button of buttons) button.setAttribute("aria-disabled", "true");
      }
      const version = revision;
      const request = { action };
      if (action === "bypass") request.bypassed = !state.bypassed;
      try {
        const result = await window.choralimMonitorCommand(request);
        if (!Object.hasOwn(statuses, result?.status)) throw new Error("No response from the plug-in host.");
        if (version === revision) state = result;
      } catch (reason) {
        if (version === revision) state = { status: "unavailable", error: reason?.message || "Check the plug-in host." };
      } finally {
        if (poll) {
          reading = false;
        } else {
          pending = false;
          rack.removeAttribute("aria-busy");
          for (const button of buttons) button.removeAttribute("aria-disabled");
        }
      }
      if (version === revision) render();
    }

    rack.addEventListener("click", event => {
      const button = event.target.closest("button");
      if (!button || button.hidden || button.getAttribute("aria-disabled") === "true" || pending) return;
      run(button === choose && state.status === "unavailable" ? "state" : button.dataset.action);
    });

    function visible() {
      return !workspace.hidden && !document.hidden;
    }

    window.addEventListener("keydown", event => {
      if (!visible() || state?.status !== "active" || event.defaultPrevented || event.repeat ||
          event.isComposing || document.querySelector("dialog[open]") ||
          !(event.ctrlKey || event.metaKey) || !event.shiftKey || event.altKey || event.key.toLowerCase() !== "b") return;
      event.preventDefault();
      run("bypass");
    });

    function syncVisibility() {
      clearInterval(interval);
      if (!visible()) return;
      if (!rack.isConnected) {
        diagram.hidden = true;
        diagram.after(rack);
        const isolation = document.getElementById("tapBIsolationNote");
        if (isolation) {
          isolation.hidden = true;
          isolation.after(rack.querySelector(".insert-note"));
        }
        choose.setAttribute("aria-disabled", "true");
        setText(label, "VST3");
        setText(name, "Checking plug-in host…");
      }
      run("state");
      interval = setInterval(() => run("state"), 750);
    }

    new MutationObserver(syncVisibility).observe(workspace, { attributes: true, attributeFilter: ["hidden"] });
    document.addEventListener("visibilitychange", syncVisibility);
    syncVisibility();
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init);
  else init();
})();
