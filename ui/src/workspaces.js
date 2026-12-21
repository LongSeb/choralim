// SPDX-License-Identifier: Apache-2.0
// The bridge owns take readiness and the single transport shared by both views.
// Layout preferences only narrow what's visible, never enable unavailable tools.
(() => {
  "use strict";

  const modes = ["hidden", "pitch", "split", "overlay"];
  const docks = ["left", "right", "top", "bottom"];
  const sizes = {
    width: { min: 25, max: 48, unit: "%" },
    height: { min: 144, max: 320, unit: "px" }
  };
  const studio = {
    overview: true, clips: true, waveform: true, inspector: true, fretboard: true,
    mode: "hidden", dock: "right", width: 34, height: 200
  };
  const presets = {
    Studio: studio,
    Focus: { ...studio, overview: false, clips: false, waveform: false, inspector: false, fretboard: false },
    Pitch: { ...studio, overview: false, clips: false, fretboard: false, mode: "pitch", width: 40 }
  };
  const key = name => "choralim.layout.v1." + name;

  function load(name) {
    const layout = { ...studio };
    try {
      const saved = JSON.parse(window.localStorage.getItem(key(name)));
      if (modes.includes(saved?.mode)) layout.mode = saved.mode;
      if (docks.includes(saved?.dock)) layout.dock = saved.dock;
      for (const field of Object.keys(layout)) {
        if (typeof layout[field] === "boolean" && typeof saved?.[field] === "boolean") layout[field] = saved[field];
      }
      for (const [field, { min, max }] of Object.entries(sizes)) {
        if (Number.isInteger(saved?.[field])) layout[field] = Math.min(max, Math.max(min, saved[field]));
      }
    } catch { /* Invalid or unavailable storage leaves a usable studio. */ }
    return layout;
  }

  window.ChoralimWorkspaces = function () {
    const layouts = { record: load("record"), tablature: load("tablature") };
    const stage = document.querySelector("#takeTransport .timeline-stage");
    const dock = document.createElement("div");
    dock.className = "workspace-dock";
    stage.before(dock);
    const panel = document.createElement("div");
    panel.id = "performancePanel";
    panel.hidden = true;
    dock.append(stage, panel);
    const preview = document.getElementById("tabPreview");

    const control = document.createElement("div");
    control.className = "layout-control";
    control.innerHTML = `
      <button type="button" class="btn-hairline layout-trigger" aria-expanded="false" aria-controls="layoutOptions">
        <svg width="16" height="16" viewBox="0 0 16 16" fill="none" stroke="currentColor" aria-hidden="true">
          <rect x="1.5" y="2.5" width="13" height="11" rx="1"/><path d="M2 6.5h12M9.5 7v6"/>
        </svg>Layout
        <svg width="10" height="6" viewBox="0 0 10 6" fill="none" stroke="currentColor" aria-hidden="true">
          <path d="m1 1 4 4 4-4"/>
        </svg>
      </button>
      <section id="layoutOptions" hidden>
        <div class="layout-heading">
          <strong></strong>
          <button type="button" class="layout-reset">Reset layout</button>
        </div>
        <div class="layout-presets" role="group" aria-label="Presets">
          ${Object.keys(presets).map(name => `
            <button type="button" data-preset="${name}">
              <span aria-hidden="true"></span>${name}
            </button>`).join("")}
        </div>
        <fieldset class="layout-panels">
          <legend></legend>
          <label><input type="checkbox" name="overview">Song overview</label>
          <label><input type="checkbox" name="clips">Clip tools</label>
          <label><input type="checkbox" name="waveform">Waveform</label>
          <label><input type="checkbox" name="inspector">Note controls</label>
          <label><input type="checkbox" name="fretboard">Fretboard</label>
        </fieldset>
        <label class="layout-row">Pitch &amp; video
          <select name="mode" aria-controls="performancePanel">
            <option value="hidden">Hidden</option>
            <option value="pitch">Pitch only</option>
            <option value="split">Side by side</option>
            <option value="overlay">Overlay on video</option>
          </select>
        </label>
        <div class="layout-position">
          <label class="layout-row">Dock
            <select name="dock">
              <option value="left">Left</option><option value="right">Right</option>
              <option value="top">Top</option><option value="bottom">Bottom</option>
            </select>
          </label>
          <div class="layout-row">
            <label for="layoutSize"></label>
            <input id="layoutSize" type="range">
            <output class="mono" for="layoutSize"></output>
          </div>
        </div>
        <span class="layout-feedback" role="status"></span>
      </section>`;
    const trigger = control.querySelector(".layout-trigger");
    const options = control.querySelector("#layoutOptions");
    const legend = options.querySelector("legend");
    const checks = options.querySelectorAll("input[type=checkbox]");
    const buttons = options.querySelectorAll("[data-preset]");
    const view = options.querySelector('[name="mode"]');
    const position = options.querySelector('[name="dock"]');
    const range = options.querySelector("#layoutSize");
    const feedback = options.querySelector(".layout-feedback");
    let active = null;
    let host = dock;

    function toggle(open) {
      options.hidden = !open;
      trigger.setAttribute("aria-expanded", String(open));
    }
    trigger.addEventListener("click", () => toggle(options.hidden));
    // WebKit doesn't always focus a clicked button. Escape must still close
    // the disclosure before the editor handles it as Clear selection.
    document.addEventListener("keydown", event => {
      if (!options.hidden && !event.defaultPrevented && event.key === "Escape") {
        event.preventDefault();
        toggle(false);
        trigger.focus();
      }
    });
    const dismiss = event => {
      if (!options.hidden && !control.contains(event.target)) toggle(false);
    };
    document.addEventListener("pointerdown", dismiss, true);
    document.addEventListener("focusin", dismiss);

    function render() {
      const layout = layouts[active];
      panel.hidden = !layout || layout.mode === "hidden";
      if (!layout) return;
      const workspace = document.getElementById("workspace-" + active);
      const title = active === "record" ? "Record layout" : "Tablature layout";
      options.setAttribute("aria-label", title);
      options.querySelector("strong").textContent = title;
      for (const check of checks) {
        check.parentElement.hidden = active === "record" && !["overview", "clips"].includes(check.name);
        check.checked = layout[check.name];
        workspace.classList.toggle("hide-" + check.name, !check.parentElement.hidden && !check.checked);
      }
      for (const button of buttons) {
        const preset = presets[button.dataset.preset];
        const selected = Object.keys(preset).every(k => preset[k] === layout[k]);
        button.setAttribute("aria-pressed", String(selected));
      }
      view.value = layout.mode;
      position.value = layout.dock;
      options.querySelector(".layout-position").hidden = panel.hidden;
      const side = ["left", "right"].includes(layout.dock);
      const field = side ? "width" : "height";
      const { min, max, unit } = sizes[field];
      const size = layout[field] + unit;
      options.querySelector("label[for=layoutSize]").textContent = side ? "Width" : "Height";
      Object.assign(range, { min, max, name: field, value: layout[field] });
      range.setAttribute("aria-valuetext", size);
      options.querySelector("output").value = size;
      host.dataset.dock = layout.dock;
      host.style.setProperty("--dock-size", size);
    }

    function notify() {
      window.dispatchEvent(new CustomEvent("choralim-layout", { detail: mode() }));
    }

    function change(values, reset = false) {
      if (!active) return;
      Object.assign(layouts[active], values);
      render();
      feedback.textContent = reset ? "Layout reset." : "";
      try {
        if (reset) window.localStorage.removeItem(key(active));
        else window.localStorage.setItem(key(active), JSON.stringify(layouts[active]));
      } catch {
        feedback.textContent = "Layout changes apply only to this session.";
      }
      notify();
    }

    function mode() { return layouts[active]?.mode ?? "hidden"; }
    function show(value) {
      if (modes.includes(value) && value !== mode()) change({ mode: value });
    }
    for (const button of buttons) button.addEventListener("click", () => change(presets[button.dataset.preset]));
    for (const check of checks) check.addEventListener("change", () => change({ [check.name]: check.checked }));
    view.addEventListener("change", () => show(view.value));
    position.addEventListener("change", () => change({ dock: position.value }));
    range.addEventListener("input", () => change({ [range.name]: range.valueAsNumber }));
    options.querySelector(".layout-reset").addEventListener("click", () => change(studio, true));

    function update(name, take) {
      const next = name === "record" || name === "tablature" ? name : null;
      const heading = take?.phase === "ready" ? "Panels" : "Panels after transcription";
      if (legend.textContent !== heading) legend.textContent = heading;
      // The bridge leaves the transport in Record until the score is ready.
      const target = next === "tablature" && take?.phase !== "ready" ? preview : dock;
      if (active === next && target === host) return;
      if (active !== next) {
        toggle(false);
        feedback.textContent = "";
        active = next;
        if (active) document.querySelector("#workspace-" + active + " .subbar-right").append(control);
      }
      if (target !== host) {
        host = target;
        host.append(panel);
      }
      render();
      notify();
    }

    return { update, show, mode };
  };
})();
