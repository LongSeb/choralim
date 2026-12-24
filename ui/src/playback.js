// SPDX-License-Identifier: Apache-2.0
// The native take owns audio, render state and time. The mixer only sends
// settings. Keep disabled loop bounds locally so L can recall the phrase.
(() => {
  "use strict";

  window.ChoralimPlayback = ({ command, cursor, takeTime, announce }) => {
    const byId = id => document.getElementById(id);
    const bar = byId("playbackControls");
    const modes = [...bar.querySelectorAll("[data-mode]")];
    const mix = byId("playbackMix");
    const panel = byId("playbackPanel");
    const loop = byId("playbackLoop");
    const a = byId("loopStart");
    const b = byId("loopEnd");
    const region = byId("playbackRegion");
    const sliders = { originalGain: byId("originalGain"), synthGain: byId("synthGain"), speed: byId("playbackSpeed") };
    const defaults = { mode: "original", originalGain: 1, synthGain: 0.7, speed: 1, loopStart: 0, loopEnd: 0 };
    let settings, takeId, duration, bounds, changingSpeed = false;

    function openMix(open) {
      panel.hidden = !open;
      mix.setAttribute("aria-expanded", String(open));
    }
    mix.addEventListener("click", () => openMix(panel.hidden));
    for (const event of ["pointerdown", "focusin"]) {
      document.addEventListener(event, e => {
        if (!panel.hidden && !mix.parentElement.contains(e.target)) openMix(false);
      });
    }
    mix.parentElement.addEventListener("keydown", event => {
      if (event.key !== "Escape" || panel.hidden) return;
      event.preventDefault();
      openMix(false);
      mix.focus();
    });

    function readout(input) {
      const value = Number(input.value);
      const speed = input === sliders.speed;
      byId(input.id + "Value").textContent = speed ? value.toFixed(2) + "×" : Math.round(value * 100) + "%";
      input.setAttribute("aria-valuetext", Math.round(value * 100) + (speed ? "% speed" : "%"));
      input.style.setProperty("--level", (value - Number(input.min)) / (input.max - input.min) * 100 + "%");
    }

    function apply(change) {
      if (bar.hidden || bar.inert) return;
      settings = { ...settings, ...change };
      command("playback", settings);
    }

    for (const mode of modes) {
      mode.addEventListener("click", () => {
        if (settings.mode !== mode.dataset.mode) apply({ mode: mode.dataset.mode });
      });
    }
    for (const [field, input] of Object.entries(sliders)) {
      const commit = () => {
        const value = Number(input.value);
        readout(input);
        if (settings[field] !== value) apply({ [field]: value });
      };
      input.addEventListener("input", () => {
        if (field !== "speed") return commit();
        // Rates can require a fresh render. Preview until the gesture ends.
        changingSpeed = true;
        readout(input);
      });
      input.addEventListener("change", () => {
        if (field === "speed") changingSpeed = false;
        commit();
      });
    }
    sliders.speed.addEventListener("pointercancel", () => {
      changingSpeed = false;
      sliders.speed.value = settings.speed;
      readout(sliders.speed);
    });

    const off = { loopStart: 0, loopEnd: 0 };
    loop.addEventListener("click", () => apply(settings.loopEnd ? off : bounds));
    function mark(start) {
      const seconds = Math.max(0, Math.min(cursor(), duration));
      if (start ? seconds >= duration : seconds <= 0) {
        announce(start ? "Set A before the end of the take." : "Set B after the start of the take.");
        return;
      }
      // Marking beyond the old phrase starts a new one at that boundary.
      const loopStart = start ? seconds : seconds > bounds.loopStart ? bounds.loopStart : 0;
      const loopEnd = !start ? seconds : seconds < bounds.loopEnd ? bounds.loopEnd : duration;
      bounds = { loopStart, loopEnd };
      apply(bounds);
      announce("Loop from " + takeTime(loopStart) + " to " + takeTime(loopEnd));
    }
    a.addEventListener("click", () => mark(true));
    b.addEventListener("click", () => mark(false));
    byId("playbackReset").addEventListener("click", () => {
      bounds = { loopStart: 0, loopEnd: duration };
      apply(defaults);
    });
    panel.addEventListener("click", event => {
      const button = event.target.closest("button[data-operation]");
      if (!button || button.disabled || panel.getAttribute("aria-busy") === "true") return;
      const slot = button.closest("[data-slot]").dataset.slot;
      command("tabPlugin", { slot, operation: button.dataset.operation });
    });

    function render(take, pending, choosing) {
      const playback = take.playback;
      bar.hidden = take.phase !== "ready" || !playback || !take.durationSec;
      for (const key of document.querySelectorAll(".playback-key")) key.hidden = bar.hidden;
      if (bar.hidden || takeId !== take.takeId || duration !== take.durationSec) {
        takeId = take.takeId;
        duration = take.durationSec;
        bounds = { loopStart: 0, loopEnd: duration };
        region.hidden = true;
        changingSpeed = false;
        openMix(false);
      }
      if (bar.hidden) return;
      bar.inert = !!playback.rendering;
      if (bar.inert) openMix(false);
      panel.setAttribute("aria-busy", String(choosing));
      // Never echo an earlier native response over a later queued gesture.
      settings = {};
      for (const field of Object.keys(defaults)) settings[field] = pending?.[field] ?? playback[field] ?? defaults[field];
      for (const mode of modes) {
        const checked = mode.dataset.mode === settings.mode;
        mode.setAttribute("aria-checked", String(checked));
        mode.tabIndex = checked ? 0 : -1;
      }
      for (const [field, input] of Object.entries(sliders)) {
        if (field === "speed" && changingSpeed) continue;
        input.value = settings[field];
        readout(input);
      }
      for (const slot of panel.querySelectorAll("[data-slot]")) {
        const name = playback[slot.dataset.slot];
        const choose = slot.querySelector('[data-operation="choose"]');
        const label = name || (slot.dataset.slot === "instrument" ? "Built-in" : "None");
        choose.firstElementChild.textContent = label;
        choose.title = label + " · Choose VST3 " + slot.dataset.slot;
        slot.querySelector('[data-operation="clear"]').disabled = !name;
      }
      mix.classList.toggle("has-plugin", !!(playback.instrument || playback.effect));
      const enabled = settings.loopEnd > settings.loopStart;
      if (enabled) bounds = { loopStart: settings.loopStart, loopEnd: settings.loopEnd };
      loop.setAttribute("aria-pressed", String(enabled));
      for (const button of [a, b]) {
        const time = takeTime(bounds[button.id]);
        button.querySelector("span").textContent = time;
        button.setAttribute("aria-label", button.title + ", " + time);
      }
      region.hidden = !enabled;
      if (enabled) {
        region.style.left = bounds.loopStart / duration * 100 + "%";
        region.style.width = (bounds.loopEnd - bounds.loopStart) / duration * 100 + "%";
      }
    }

    function shortcut(event) {
      if (bar.hidden || bar.inert || event.metaKey || event.ctrlKey || event.altKey) return;
      const key = event.key.toLowerCase();
      const button = event.shiftKey ? { a, b }[key] : key === "l" ? loop : null;
      if (!button) return;
      event.preventDefault();
      if (!event.repeat) button.click();
      return true;
    }
    return { render, shortcut };
  };
})();
