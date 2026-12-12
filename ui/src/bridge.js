/* ==========================================================================
   CHORALIM STUDIO — JUCE 8 NATIVE BRIDGE & STUDIO UI CONTROLLER
   SPDX-License-Identifier: Apache-2.0

   Vanilla ES2020 · Zero external dependencies · Runs identically inside:
     1. JUCE 8 WebBrowserComponent (WKWebView macOS / WebView2 Windows)
     2. Standalone desktop browser (honest idle preview mode)
   ========================================================================== */

(function () {
  "use strict";

  /* ------------------------------------------------------------------------
     CONSTANTS & TUNING PRESET LIBRARY
     ------------------------------------------------------------------------ */
  const THEME_STORAGE_KEY = "choralim.theme";
  const VALID_THEMES = new Set(["obsidian-amber", "royal-purple"]);

  const WORKSPACE_ORDER = ["calibrate", "signal", "record", "tablature"];

  const TRIM_MIN_DB = -24.0;
  const TRIM_MAX_DB = 24.0;
  const TRIM_DEFAULT_DB = 0.0;
  const KNOB_SWEEP_HALF_DEG = 135.0;
  const KNOB_CENTER = 88.0;
  const KNOB_ARC_RADIUS = 54.0;

  const METER_SEGMENT_COUNT = 20;
  const TAP_A_SEGMENT_COUNT = 32;
  const METER_MIN_DB = -60.0;
  const METER_MAX_DB = 0.0;
  const SILENCE_FLOOR_DB = -90.0;

  const NOTE_NAMES = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"];
  const GAUGES_6 = [".046w", ".036w", ".026w", ".017", ".013", ".010"];
  const GAUGES_7 = [".059w", ".046w", ".036w", ".026w", ".017", ".013", ".010"];

  // Midis ordered lowest-pitched string (Str 6 or 7) -> highest-pitched string (Str 1)
  const TUNING_PRESETS = [
    { id: "e-standard",   name: "E Standard",         strings: 6, midis: [40, 45, 50, 55, 59, 64] },
    { id: "drop-d",       name: "Drop D",             strings: 6, midis: [38, 45, 50, 55, 59, 64] },
    { id: "eb-standard",  name: "Eb Standard",        strings: 6, midis: [39, 44, 49, 54, 58, 63] },
    { id: "dadgad",       name: "DADGAD",             strings: 6, midis: [38, 45, 50, 55, 57, 62] },
    { id: "drop-c",       name: "Drop C",             strings: 6, midis: [36, 43, 48, 53, 57, 62] },
    { id: "open-g",       name: "Open G",             strings: 6, midis: [38, 43, 50, 55, 59, 62] },
    { id: "b-standard-7", name: "B Standard (7-Str)", strings: 7, midis: [35, 40, 45, 50, 55, 59, 64] },
    { id: "drop-a-7",     name: "Drop A (7-Str)",     strings: 7, midis: [33, 40, 45, 50, 55, 59, 64] }
  ];

  /* ------------------------------------------------------------------------
     APPLICATION STATE
     ------------------------------------------------------------------------ */
  const state = {
    nativeConnected: false,
    hostMode: "preview", // "preview" | "standalone" | "daw"
    activeWorkspace: "signal",
    theme: "obsidian-amber",

    inputTrimDb: TRIM_DEFAULT_DB,
    dcFilterEnabled: true,
    monitorEnabled: false,
    channelLabel: "CH 1 \u00B7 HI-Z",
    deviceName: "",
    deviceType: "",
    deviceOpen: false,
    audioError: "",

    sampleRate: 48000,
    bufferSize: 128,
    latencyMs: 5.3,

    peakDb: -Infinity,
    rmsDb: -Infinity,
    peakHoldDb: -Infinity,
    peakHoldUpdatedAt: 0,
    clipped: false,
    droppedSamples: 0,

    calibrated: false,
    activePresetId: "e-standard"
  };

  let isDraggingTrim = false;
  let pendingTrimSendRaf = 0;

  /* ------------------------------------------------------------------------
     JUCE 8 NATIVE INTEGRATION BRIDGE (window.__JUCE__.backend)
     ------------------------------------------------------------------------ */
  class JuceNativeBridge {
    constructor() {
      this.backend = this.detectBackend();
      this.nextPromiseId = 1;
      this.pendingPromises = new Map();
      this.eventTokens = [];

      if (this.backend) {
        this.bindCompletionListener();
      }
    }

    detectBackend() {
      if (typeof window !== "undefined" && window.__JUCE__ && window.__JUCE__.backend) {
        return window.__JUCE__.backend;
      }
      return null;
    }

    isAvailable() {
      return this.backend !== null;
    }

    bindCompletionListener() {
      const token = this.backend.addEventListener("__juce__complete", (payload) => {
        if (!payload || typeof payload !== "object") return;
        const id = payload.promiseId !== undefined ? payload.promiseId : payload.resultId;
        if (id === undefined || !this.pendingPromises.has(id)) return;

        const entry = this.pendingPromises.get(id);
        this.pendingPromises.delete(id);
        clearTimeout(entry.timer);
        entry.resolve(payload.result);
      });
      this.eventTokens.push(token);
    }

    invoke(name, ...params) {
      if (!this.backend) {
        return Promise.resolve(null);
      }

      const resultId = this.nextPromiseId++;
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
          if (this.pendingPromises.has(resultId)) {
            this.pendingPromises.delete(resultId);
            reject(new Error("Native function timed out: " + name));
          }
        }, 4000);

        this.pendingPromises.set(resultId, { resolve, reject, timer });

        try {
          this.backend.emitEvent("__juce__invoke", {
            name: name,
            params: params,
            resultId: resultId
          });
        } catch (err) {
          clearTimeout(timer);
          this.pendingPromises.delete(resultId);
          reject(err);
        }
      });
    }

    on(eventId, handler) {
      if (!this.backend || typeof handler !== "function") return null;
      const token = this.backend.addEventListener(eventId, handler);
      this.eventTokens.push(token);
      return token;
    }

    getInitialState() {
      return this.invoke("getInitialState");
    }

    setTheme(theme) {
      return this.invoke("setTheme", theme);
    }

    setInputTrimDb(trimDb) {
      return this.invoke("setInputTrimDb", trimDb);
    }

    setDcFilterEnabled(enabled) {
      return this.invoke("setDcFilterEnabled", Boolean(enabled));
    }

    setMonitorEnabled(enabled) {
      return this.invoke("setMonitorEnabled", Boolean(enabled));
    }

    clearClip() {
      return this.invoke("clearClip");
    }
  }

  const bridge = new JuceNativeBridge();

  /* ------------------------------------------------------------------------
     DOM CACHE
     ------------------------------------------------------------------------ */
  const dom = {};

  function cacheDom() {
    dom.tabButtons = Array.from(document.querySelectorAll(".ws-tab"));
    dom.workspaceViews = {
      calibrate: document.getElementById("workspace-calibrate"),
      signal: document.getElementById("workspace-signal"),
      record: document.getElementById("workspace-record"),
      tablature: document.getElementById("workspace-tablature")
    };
    dom.calStatusDot = document.getElementById("calStatusDot");

    // Topbar telemetry & controls
    dom.topbarMeterBay = document.getElementById("topbarMeterBay");
    dom.meterSegments = document.getElementById("meterSegments");
    dom.meterRmsFill = document.getElementById("meterRmsFill");
    dom.meterPeakText = document.getElementById("meterPeakText");
    dom.clipLatchBtn = document.getElementById("clipLatchBtn");
    dom.ioTelemetryText = document.getElementById("ioTelemetryText");
    dom.ioModeBadge = document.getElementById("ioModeBadge");
    dom.themeButtons = Array.from(document.querySelectorAll("[data-theme-choice]"));

    // Workspace 02: Signal Routing
    dom.runtimeBridgeBadge = document.getElementById("runtimeBridgeBadge");
    dom.runtimeBridgeDot = document.getElementById("runtimeBridgeDot");
    dom.runtimeBridgeText = document.getElementById("runtimeBridgeText");
    dom.inputChannelTag = document.getElementById("inputChannelTag");

    dom.inputTrimKnob = document.getElementById("inputTrimKnob");
    dom.trimTickGroup = document.getElementById("trimTickGroup");
    dom.trimValueArc = document.getElementById("trimValueArc");
    dom.trimKnobCap = document.getElementById("trimKnobCap");
    dom.trimValueReadout = document.getElementById("trimValueReadout");

    dom.dcFilterToggle = document.getElementById("dcFilterToggle");
    dom.dcFilterStateText = document.getElementById("dcFilterStateText");

    dom.busPipeDi = document.getElementById("busPipeDi");
    dom.busPipeMonitor = document.getElementById("busPipeMonitor");
    dom.busArrowMonitor = document.getElementById("busArrowMonitor");
    dom.forkMonitorLabel = document.getElementById("forkMonitorLabel");

    dom.tapAJewel = document.getElementById("tapAJewel");
    dom.tapALockLabel = document.getElementById("tapALockLabel");
    dom.tapAPeakVal = document.getElementById("tapAPeakVal");
    dom.tapARmsVal = document.getElementById("tapARmsVal");
    dom.tapADropsVal = document.getElementById("tapADropsVal");
    dom.tapAIntegrityVal = document.getElementById("tapAIntegrityVal");
    dom.tapAMeterSegments = document.getElementById("tapAMeterSegments");
    dom.tapABallisticRms = document.getElementById("tapABallisticRms");

    dom.tapBLane = document.getElementById("tapBLane");
    dom.tapBRouteTitle = document.getElementById("tapBRouteTitle");
    dom.tapBRouteDest = document.getElementById("tapBRouteDest");
    dom.tapBMonitorBtn = document.getElementById("tapBMonitorBtn");
    dom.tapBJewel = document.getElementById("tapBJewel");
    dom.tapBStatusLabel = document.getElementById("tapBStatusLabel");
    dom.tapBModeVal = document.getElementById("tapBModeVal");
    dom.tapBModeSub = document.getElementById("tapBModeSub");
    dom.tapBPdcVal = document.getElementById("tapBPdcVal");
    dom.tapBIsolationNote = document.getElementById("tapBIsolationNote");

    // Console Status Rail
    dom.railProfileBtn = document.getElementById("railProfileBtn");
    dom.diagClockSub = document.getElementById("diagClockSub");
    dom.diagRingStatus = document.getElementById("diagRingStatus");
    dom.diagActiveProfile = document.getElementById("diagActiveProfile");
    dom.diagProfileNotes = document.getElementById("diagProfileNotes");

    // Workspace 01: Calibrate
    dom.calActiveStringsBadge = document.getElementById("calActiveStringsBadge");
    dom.tuningPresetMatrix = document.getElementById("tuningPresetMatrix");
    dom.calPresetHeading = document.getElementById("calPresetHeading");
    dom.calPresetNotesBadge = document.getElementById("calPresetNotesBadge");
    dom.calStringTableBody = document.getElementById("calStringTableBody");

    // Workspace 03 & 04
    dom.recordTapMirror = document.getElementById("recordTapMirror");
    dom.tabTuningChip = document.getElementById("tabTuningChip");
    dom.tabStaffGrid = document.getElementById("tabStaffGrid");
    dom.studioAnnouncer = document.getElementById("studioAnnouncer");
  }

  /* ------------------------------------------------------------------------
     PURE MATH & FORMATTING HELPERS
     ------------------------------------------------------------------------ */
  function clamp(val, min, max) {
    return Math.min(max, Math.max(min, val));
  }

  function roundToStep(val, step) {
    return Math.round(val / step) * step;
  }

  function midiToNoteName(midi) {
    const idx = ((midi % 12) + 12) % 12;
    const octave = Math.floor(midi / 12) - 1;
    return NOTE_NAMES[idx] + String(octave);
  }

  function midiToStaffLabel(midi, isHighestString) {
    const idx = ((midi % 12) + 12) % 12;
    const note = NOTE_NAMES[idx];
    if (isHighestString && note === "E") return "e";
    return note;
  }

  function midiToHz(midi) {
    return 440.0 * Math.pow(2.0, (midi - 69) / 12.0);
  }

  function formatTrimDb(db) {
    const normalized = Math.abs(db) < 0.05 ? 0.0 : db;
    const sign = normalized > 0 ? "+" : "";
    return sign + normalized.toFixed(1) + " dB";
  }

  function formatDbfs(db, compact) {
    if (typeof db !== "number" || !Number.isFinite(db) || db <= SILENCE_FLOOR_DB) {
      return compact ? "-inf" : "-inf dBFS";
    }
    const clamped = clamp(db, SILENCE_FLOOR_DB, 12.0);
    const sign = clamped > 0 ? "+" : "";
    return compact ? sign + clamped.toFixed(1) : sign + clamped.toFixed(1) + " dBFS";
  }

  function dbToPercent(db) {
    if (typeof db !== "number" || !Number.isFinite(db) || db <= METER_MIN_DB) {
      return 0;
    }
    const norm = (clamp(db, METER_MIN_DB, METER_MAX_DB) - METER_MIN_DB) / (METER_MAX_DB - METER_MIN_DB);
    return clamp(norm * 100, 0, 100);
  }

  function formatSampleRateKhz(sr) {
    if (typeof sr !== "number" || !Number.isFinite(sr) || sr <= 0) {
      return "48.0 kHz";
    }
    const khz = sr >= 1000 ? sr / 1000 : sr;
    return khz.toFixed(1) + " kHz";
  }

  function announce(message) {
    if (!dom.studioAnnouncer) return;
    dom.studioAnnouncer.textContent = "";
    window.requestAnimationFrame(() => {
      dom.studioAnnouncer.textContent = message;
    });
  }

  function readSavedTheme() {
    try {
      const saved = window.localStorage.getItem(THEME_STORAGE_KEY);
      if (VALID_THEMES.has(saved)) return saved;
    } catch (_) {
      /* ignore storage errors */
    }
    const attr = document.documentElement.getAttribute("data-theme");
    return VALID_THEMES.has(attr) ? attr : "obsidian-amber";
  }

  function persistThemeLocal(theme) {
    try {
      window.localStorage.setItem(THEME_STORAGE_KEY, theme);
    } catch (_) {
      /* ignore storage errors */
    }
  }

  /* ------------------------------------------------------------------------
     INITIAL HARDWARE DOM CONSTRUCTION (METERS & CALIBRATED ROTARY DIAL)
     ------------------------------------------------------------------------ */
  function buildTopbarMeterSegments() {
    if (!dom.meterSegments) return;
    dom.meterSegments.innerHTML = "";
    dom.meterSegNodes = [];

    for (let i = 0; i < METER_SEGMENT_COUNT; i++) {
      const seg = document.createElement("span");
      const segDb = METER_MIN_DB + ((i + 1) / METER_SEGMENT_COUNT) * (METER_MAX_DB - METER_MIN_DB);
      let zoneClass = "zone-good";
      if (segDb > -1.0) {
        zoneClass = "zone-clip";
      } else if (segDb > -6.0) {
        zoneClass = "zone-warn";
      }
      seg.className = "meter-seg " + zoneClass;
      dom.meterSegments.appendChild(seg);
      dom.meterSegNodes.push(seg);
    }
  }

  function buildTapAMeterSegments() {
    if (!dom.tapAMeterSegments) return;
    dom.tapAMeterSegments.innerHTML = "";
    dom.tapASegNodes = [];

    for (let i = 0; i < TAP_A_SEGMENT_COUNT; i++) {
      const seg = document.createElement("span");
      const segDb = METER_MIN_DB + ((i + 1) / TAP_A_SEGMENT_COUNT) * (METER_MAX_DB - METER_MIN_DB);
      let zoneClass = "zone-di";
      if (segDb > -1.0) {
        zoneClass = "zone-clip";
      } else if (segDb > -6.0) {
        zoneClass = "zone-warn";
      }
      seg.className = "bus-seg " + zoneClass;
      dom.tapAMeterSegments.appendChild(seg);
      dom.tapASegNodes.push(seg);
    }
  }

  function buildTrimKnobTicks() {
    if (!dom.trimTickGroup) return;
    const svgNs = "http://www.w3.org/2000/svg";
    dom.trimTickGroup.innerHTML = "";

    const majorLabels = {
      0: "-24",
      6: "-12",
      12: "0",
      18: "+12",
      24: "+24"
    };

    const totalTicks = 25; // -135 deg to +135 deg in 11.25 deg increments (2 dB per tick)
    for (let i = 0; i < totalTicks; i++) {
      const ratio = i / (totalTicks - 1);
      const degFromTop = -KNOB_SWEEP_HALF_DEG + ratio * (KNOB_SWEEP_HALF_DEG * 2);
      const rad = (degFromTop * Math.PI) / 180.0;

      const isCenter = i === 12;
      const isMajor = i % 6 === 0;
      const innerR = 58.5;
      const outerR = isCenter ? 66.0 : isMajor ? 64.5 : 61.5;

      const x1 = KNOB_CENTER + innerR * Math.sin(rad);
      const y1 = KNOB_CENTER - innerR * Math.cos(rad);
      const x2 = KNOB_CENTER + outerR * Math.sin(rad);
      const y2 = KNOB_CENTER - outerR * Math.cos(rad);

      const line = document.createElementNS(svgNs, "line");
      line.setAttribute("x1", x1.toFixed(2));
      line.setAttribute("y1", y1.toFixed(2));
      line.setAttribute("x2", x2.toFixed(2));
      line.setAttribute("y2", y2.toFixed(2));
      line.setAttribute(
        "class",
        isCenter ? "rotary-tick is-center" : isMajor ? "rotary-tick is-major" : "rotary-tick"
      );
      dom.trimTickGroup.appendChild(line);

      if (majorLabels[i] !== undefined) {
        const labelR = isCenter ? 75.5 : 75.0;
        const lx = KNOB_CENTER + labelR * Math.sin(rad);
        const ly = KNOB_CENTER - labelR * Math.cos(rad);
        const label = document.createElementNS(svgNs, "text");
        label.setAttribute("x", lx.toFixed(2));
        label.setAttribute("y", ly.toFixed(2));
        label.setAttribute("text-anchor", "middle");
        label.setAttribute("dominant-baseline", "central");
        label.setAttribute("class", isCenter ? "rotary-scale-label is-center" : "rotary-scale-label");
        label.textContent = majorLabels[i];
        dom.trimTickGroup.appendChild(label);
      }
    }
  }

  /* ------------------------------------------------------------------------
     RENDER FUNCTIONS
     ------------------------------------------------------------------------ */
  function renderTheme() {
    document.documentElement.setAttribute("data-theme", state.theme);
    dom.themeButtons.forEach((btn) => {
      const selected = btn.getAttribute("data-theme-choice") === state.theme;
      btn.classList.toggle("is-active", selected);
      btn.setAttribute("aria-checked", selected ? "true" : "false");
    });
  }

  function renderWorkspaceTabs() {
    dom.tabButtons.forEach((btn) => {
      const key = btn.getAttribute("data-workspace");
      const active = key === state.activeWorkspace;
      btn.classList.toggle("is-active", active);
      btn.setAttribute("aria-selected", active ? "true" : "false");
    });

    WORKSPACE_ORDER.forEach((key) => {
      const section = dom.workspaceViews[key];
      if (!section) return;
      const active = key === state.activeWorkspace;
      section.classList.toggle("is-active", active);
      section.hidden = !active;
    });

    if (dom.calStatusDot) {
      dom.calStatusDot.classList.toggle("is-calibrated", state.calibrated);
    }
  }

  function renderInputTrim() {
    const db = clamp(state.inputTrimDb, TRIM_MIN_DB, TRIM_MAX_DB);
    const angleDeg = (db / TRIM_MAX_DB) * KNOB_SWEEP_HALF_DEG;

    if (dom.trimKnobCap) {
      dom.trimKnobCap.style.transform = "rotate(" + angleDeg.toFixed(2) + "deg)";
    }

    if (dom.trimValueArc) {
      if (Math.abs(db) < 0.05) {
        dom.trimValueArc.setAttribute("d", "");
      } else {
        const rad = (angleDeg * Math.PI) / 180.0;
        const startX = KNOB_CENTER;
        const startY = KNOB_CENTER - KNOB_ARC_RADIUS;
        const endX = KNOB_CENTER + KNOB_ARC_RADIUS * Math.sin(rad);
        const endY = KNOB_CENTER - KNOB_ARC_RADIUS * Math.cos(rad);
        const sweepFlag = db > 0 ? 1 : 0;
        const pathData =
          "M " +
          startX.toFixed(2) +
          " " +
          startY.toFixed(2) +
          " A " +
          KNOB_ARC_RADIUS +
          " " +
          KNOB_ARC_RADIUS +
          " 0 0 " +
          sweepFlag +
          " " +
          endX.toFixed(2) +
          " " +
          endY.toFixed(2);
        dom.trimValueArc.setAttribute("d", pathData);
      }
    }

    const formatted = formatTrimDb(db);
    if (dom.trimValueReadout) {
      dom.trimValueReadout.textContent = formatted;
      dom.trimValueReadout.classList.toggle("is-active", isDraggingTrim || Math.abs(db) >= 0.05);
    }

    if (dom.inputTrimKnob) {
      dom.inputTrimKnob.setAttribute("aria-valuenow", db.toFixed(1));
      dom.inputTrimKnob.setAttribute("aria-valuetext", formatted);
    }
  }

  function renderDcFilter() {
    if (!dom.dcFilterToggle) return;
    dom.dcFilterToggle.setAttribute("aria-checked", state.dcFilterEnabled ? "true" : "false");
    if (dom.dcFilterStateText) {
      dom.dcFilterStateText.textContent = state.dcFilterEnabled ? "ON" : "OFF";
    }
  }

  function renderHostAndRuntimeMode() {
    const isDaw = state.hostMode === "daw";
    const isNative = state.nativeConnected;
    const hasLiveAudio = isNative && (isDaw || state.deviceOpen);
    const monitorLit = isDaw ? isNative : state.monitorEnabled;

    const ioStr =
      formatSampleRateKhz(state.sampleRate) +
      " \u00B7 " +
      String(Math.round(state.bufferSize)) +
      " smp \u00B7 " +
      Number(state.latencyMs).toFixed(1) +
      " ms";

    if (dom.ioTelemetryText) {
      dom.ioTelemetryText.textContent = ioStr;
    }

    if (dom.ioModeBadge) {
      dom.ioModeBadge.classList.remove("is-daw", "is-preview");
      if (!isNative) {
        dom.ioModeBadge.textContent = "PREVIEW";
        dom.ioModeBadge.classList.add("is-preview");
      } else if (isDaw) {
        dom.ioModeBadge.textContent = "DAW INSERT";
        dom.ioModeBadge.classList.add("is-daw");
      } else {
        dom.ioModeBadge.textContent = "STANDALONE";
      }
    }

    if (dom.runtimeBridgeBadge && dom.runtimeBridgeDot && dom.runtimeBridgeText) {
      dom.runtimeBridgeBadge.classList.remove("is-good", "is-accent", "is-warn");
      dom.runtimeBridgeDot.classList.remove("is-good", "is-accent", "is-warn");

      if (!isNative) {
        dom.runtimeBridgeText.textContent = "NO AUDIO DEVICE";
      } else if (isDaw) {
        dom.runtimeBridgeBadge.classList.add("is-accent");
        dom.runtimeBridgeDot.classList.add("is-accent");
        dom.runtimeBridgeText.textContent = state.deviceType
          ? state.deviceType.toUpperCase() + " INSERT \u00B7 0 SMP PDC"
          : "DAW INSERT \u00B7 0 SMP PDC";
      } else if (!state.deviceOpen) {
        dom.runtimeBridgeBadge.classList.add("is-warn");
        dom.runtimeBridgeDot.classList.add("is-warn");
        dom.runtimeBridgeText.textContent = state.audioError
          ? "AUDIO DEVICE OFFLINE"
          : "NO AUDIO DEVICE";
      } else {
        dom.runtimeBridgeBadge.classList.add("is-good");
        dom.runtimeBridgeDot.classList.add("is-good");
        dom.runtimeBridgeText.textContent = state.deviceType
          ? state.deviceType.toUpperCase() + " \u00B7 ACTIVE"
          : "AUDIO ENGINE ACTIVE";
      }
    }

    if (dom.inputChannelTag) {
      dom.inputChannelTag.textContent = state.deviceName
        ? state.deviceName.toUpperCase().slice(0, 22)
        : state.channelLabel;
    }

    // Tap B Monitor Path Mode, Schematic Luminance & Faceted Pilot Jewel Lamp
    if (dom.tapBRouteTitle && dom.tapBRouteDest && dom.tapBModeVal && dom.tapBModeSub && dom.tapBPdcVal) {
      if (isDaw) {
        dom.tapBRouteTitle.textContent = "DAW Insert";
        dom.tapBRouteDest.textContent = "\u2192 Track Slot 1";
        dom.tapBModeVal.textContent = "0-Sample Passthrough";
        dom.tapBModeSub.textContent = "Pre-Amp Track Output";
        dom.tapBPdcVal.textContent = "0 smp";
        if (dom.tapBIsolationNote) {
          dom.tapBIsolationNote.textContent = "PRE-FX INSERT \u00B7 ISOLATED FROM TAP A";
        }
      } else {
        dom.tapBRouteTitle.textContent = "Direct Monitor";
        dom.tapBRouteDest.textContent = "\u2192 Hardware Out";
        dom.tapBModeVal.textContent = state.monitorEnabled ? "Direct Passthrough" : "Monitor Muted";
        dom.tapBModeSub.textContent = hasLiveAudio ? "Hardware Output" : "Output Bus (Idle)";
        dom.tapBPdcVal.textContent = "0 smp";
        if (dom.tapBIsolationNote) {
          dom.tapBIsolationNote.textContent = "ISOLATED FROM TAP A";
        }
      }
    }

    if (dom.tapBMonitorBtn && dom.tapBJewel && dom.tapBStatusLabel) {
      dom.tapBMonitorBtn.disabled = isDaw;
      dom.tapBMonitorBtn.setAttribute("aria-pressed", monitorLit ? "true" : "false");
      dom.tapBJewel.classList.toggle("is-accent-lit", monitorLit);
      if (isDaw) {
        dom.tapBStatusLabel.textContent = isNative ? "PASSTHROUGH" : "STANDBY";
      } else {
        dom.tapBStatusLabel.textContent = state.monitorEnabled ? "MONITOR ON" : "MUTED";
      }
    }

    // Reflect Tap B active/muted state directly on the orthographic split schematic
    const monitorMuted = !monitorLit;
    if (dom.tapBLane) {
      dom.tapBLane.classList.toggle("is-muted", monitorMuted);
    }
    if (dom.busPipeMonitor) {
      dom.busPipeMonitor.classList.toggle("is-muted", monitorMuted);
    }
    if (dom.busArrowMonitor) {
      dom.busArrowMonitor.classList.toggle("is-muted", monitorMuted);
    }
    if (dom.forkMonitorLabel) {
      dom.forkMonitorLabel.classList.toggle("is-muted", monitorMuted);
      dom.forkMonitorLabel.textContent = isDaw ? "INSERT" : "MONITOR";
    }

    // Console Status Rail Device Context
    if (dom.diagClockSub) {
      if (!isNative) {
        dom.diagClockSub.textContent = "PREVIEW \u00B7 NO AUDIO DEVICE";
      } else if (state.deviceName) {
        dom.diagClockSub.textContent = state.deviceName.toUpperCase();
      } else {
        dom.diagClockSub.textContent = isDaw ? "DAW HOST CLOCK" : "NATIVE AUDIO CLOCK";
      }
    }
  }

  function renderTelemetry() {
    const now = performance.now();
    if (state.peakDb >= state.peakHoldDb || now - state.peakHoldUpdatedAt > 650) {
      state.peakHoldDb = state.peakDb;
      state.peakHoldUpdatedAt = now;
    }

    const peakPct = dbToPercent(state.peakDb);
    const holdPct = dbToPercent(state.peakHoldDb);
    const rmsPct = dbToPercent(state.rmsDb);

    // Topbar 20-Segment Gain-Staging Meter
    if (dom.meterSegNodes) {
      const litCount = Math.round((peakPct / 100) * METER_SEGMENT_COUNT);
      const holdIndex =
        holdPct > 0 ? Math.min(METER_SEGMENT_COUNT - 1, Math.floor((holdPct / 100) * METER_SEGMENT_COUNT)) : -1;

      for (let i = 0; i < METER_SEGMENT_COUNT; i++) {
        const seg = dom.meterSegNodes[i];
        seg.classList.toggle("is-lit", i < litCount);
        seg.classList.toggle("is-peak-hold", i === holdIndex && holdIndex >= litCount);
      }
    }

    if (dom.meterRmsFill) {
      dom.meterRmsFill.style.width = rmsPct.toFixed(1) + "%";
    }

    if (dom.meterPeakText) {
      dom.meterPeakText.textContent = formatDbfs(state.peakDb, true);
    }

    if (dom.topbarMeterBay) {
      dom.topbarMeterBay.title =
        "Peak: " + formatDbfs(state.peakDb, false) + " \u00B7 RMS: " + formatDbfs(state.rmsDb, false);
    }

    // Colorblind-Safe Geometric Clip Latch (Zero Exclamation Marks)
    if (dom.clipLatchBtn) {
      dom.clipLatchBtn.classList.toggle("is-clipped", state.clipped);
      dom.clipLatchBtn.setAttribute(
        "aria-label",
        state.clipped
          ? "Input clip latched. Click to clear clip hold."
          : "Input clip indicator. Clean."
      );
    }

    // Tap A Live Readouts & 32-Segment Ballistic Bus Bargraph
    const peakStr = formatDbfs(state.peakDb, false);
    const rmsStr = formatDbfs(state.rmsDb, false);

    if (dom.tapAPeakVal) {
      dom.tapAPeakVal.textContent = peakStr;
      dom.tapAPeakVal.classList.toggle("is-clip", state.clipped);
      dom.tapAPeakVal.classList.toggle("is-di", !state.clipped);
    }

    if (dom.tapARmsVal) {
      dom.tapARmsVal.textContent = rmsStr;
    }

    if (dom.recordTapMirror) {
      dom.recordTapMirror.textContent = "TAP A PEAK \u00B7 " + peakStr;
    }

    if (dom.tapASegNodes) {
      const litCount = Math.round((peakPct / 100) * TAP_A_SEGMENT_COUNT);
      const holdIndex =
        holdPct > 0 ? Math.min(TAP_A_SEGMENT_COUNT - 1, Math.floor((holdPct / 100) * TAP_A_SEGMENT_COUNT)) : -1;

      for (let i = 0; i < TAP_A_SEGMENT_COUNT; i++) {
        const seg = dom.tapASegNodes[i];
        seg.classList.toggle("is-lit", i < litCount);
        seg.classList.toggle("is-peak-hold", i === holdIndex && holdIndex >= litCount);
      }
    }

    if (dom.tapABallisticRms) {
      dom.tapABallisticRms.style.width = rmsPct.toFixed(1) + "%";
    }

    // SPSC Ring Dropped-Sample Counter
    const drops = Math.max(0, Math.floor(Number(state.droppedSamples) || 0));
    const dropLabel = drops + (drops === 1 ? " DROP" : " DROPS");
    if (dom.tapADropsVal) {
      dom.tapADropsVal.textContent = dropLabel;
      dom.tapADropsVal.classList.toggle("is-good", drops === 0);
      dom.tapADropsVal.classList.toggle("is-clip", drops > 0);
    }
    if (dom.diagRingStatus) {
      dom.diagRingStatus.textContent = "SPSC RING \u00B7 " + dropLabel;
      dom.diagRingStatus.classList.toggle("is-good", drops === 0);
      dom.diagRingStatus.classList.toggle("is-clip", drops > 0);
    }

    // Tap A Signal Presence & Capture State
    const signalPresent = Number.isFinite(state.rmsDb) && state.rmsDb > -72.0;
    const isDeviceReady = state.nativeConnected && (state.hostMode === "daw" || state.deviceOpen);
    if (dom.tapAIntegrityVal) {
      dom.tapAIntegrityVal.classList.toggle("is-streaming", isDeviceReady && signalPresent);
      if (!isDeviceReady) {
        dom.tapAIntegrityVal.textContent = "STANDBY";
      } else if (signalPresent) {
        dom.tapAIntegrityVal.textContent = "STREAMING";
      } else {
        dom.tapAIntegrityVal.textContent = "ARMED";
      }
    }

    // Real-signal luminosity on orthographic split pipes (zero fake idle animation)
    const activeOpacity = (0.82 + (rmsPct / 100) * 0.18).toFixed(2);
    if (dom.busPipeDi) {
      dom.busPipeDi.style.opacity = activeOpacity;
    }
    if (dom.busPipeMonitor) {
      const monitorLit = state.hostMode === "daw" ? state.nativeConnected : state.monitorEnabled;
      dom.busPipeMonitor.style.opacity = monitorLit ? activeOpacity : "0.75";
    }
  }

  function getActivePreset() {
    return TUNING_PRESETS.find((p) => p.id === state.activePresetId) || TUNING_PRESETS[0];
  }

  function renderTuningPresetWorkspace() {
    const activePreset = getActivePreset();
    const notesLowToHigh = activePreset.midis.map(midiToNoteName);
    const notesSummary = notesLowToHigh.join(" ");

    // 1. Render 8-preset matrix
    if (dom.tuningPresetMatrix) {
      dom.tuningPresetMatrix.innerHTML = "";
      TUNING_PRESETS.forEach((preset) => {
        const selected = preset.id === activePreset.id;
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = "preset-btn" + (selected ? " is-selected" : "");
        btn.setAttribute("role", "radio");
        btn.setAttribute("aria-checked", selected ? "true" : "false");
        btn.dataset.presetId = preset.id;

        const top = document.createElement("div");
        top.className = "preset-top";

        const nameEl = document.createElement("span");
        nameEl.className = "preset-name";
        nameEl.textContent = preset.name;

        const countEl = document.createElement("span");
        countEl.className = "preset-strings-tag mono";
        countEl.textContent = preset.strings + "-STR";

        top.appendChild(nameEl);
        top.appendChild(countEl);

        const notesEl = document.createElement("span");
        notesEl.className = "preset-notes mono";
        notesEl.textContent = preset.midis.map(midiToNoteName).join(" ");

        btn.appendChild(top);
        btn.appendChild(notesEl);

        btn.addEventListener("click", () => {
          state.activePresetId = preset.id;
          renderTuningPresetWorkspace();
          announce("Tuning preset selected: " + preset.name);
        });

        dom.tuningPresetMatrix.appendChild(btn);
      });
    }

    // 2. Render Per-String Acoustic Target Table (String N lowest -> String 1 highest)
    if (dom.calActiveStringsBadge) {
      dom.calActiveStringsBadge.textContent = activePreset.strings + "-STRING";
    }
    if (dom.calPresetHeading) {
      dom.calPresetHeading.textContent = activePreset.name;
    }
    if (dom.calPresetNotesBadge) {
      dom.calPresetNotesBadge.textContent = notesSummary;
    }

    if (dom.calStringTableBody) {
      dom.calStringTableBody.innerHTML = "";
      const gauges = activePreset.strings === 7 ? GAUGES_7 : GAUGES_6;

      activePreset.midis.forEach((midi, idx) => {
        const stringNumber = activePreset.strings - idx;
        const row = document.createElement("div");
        row.className = "string-table-row";

        const cStr = document.createElement("span");
        cStr.className = "str-index mono";
        cStr.textContent = String(stringNumber);

        const cNote = document.createElement("span");
        cNote.className = "str-note mono";
        cNote.textContent = midiToNoteName(midi);

        const cHz = document.createElement("span");
        cHz.className = "str-hz mono";
        cHz.textContent = midiToHz(midi).toFixed(2) + " Hz";

        const cGauge = document.createElement("span");
        cGauge.className = "str-gauge mono";
        cGauge.textContent = gauges[idx] || ".010";

        const cB = document.createElement("span");
        cB.className = "str-pending mono";
        cB.textContent = "\u2014";

        const cStatus = document.createElement("span");
        cStatus.className = "str-state-tag mono";
        cStatus.textContent = "AWAITING PLUCK";

        row.appendChild(cStr);
        row.appendChild(cNote);
        row.appendChild(cHz);
        row.appendChild(cGauge);
        row.appendChild(cB);
        row.appendChild(cStatus);
        dom.calStringTableBody.appendChild(row);
      });
    }

    // 3. Sync Workspace 02 Console Status Rail Active Profile
    const profileShort = activePreset.strings + "-STR \u00B7 " + activePreset.name.toUpperCase();
    if (dom.diagActiveProfile) {
      dom.diagActiveProfile.textContent = profileShort;
    }
    if (dom.diagProfileNotes) {
      dom.diagProfileNotes.textContent = notesSummary;
    }

    // 4. Sync Workspace 04 Tablature Staff (String 1 highest at top -> String N lowest at bottom)
    if (dom.tabTuningChip) {
      dom.tabTuningChip.textContent = profileShort;
    }
    if (dom.tabStaffGrid) {
      dom.tabStaffGrid.innerHTML = "";
      const highToLowMidis = activePreset.midis.slice().reverse();

      highToLowMidis.forEach((midi, idx) => {
        const line = document.createElement("div");
        line.className = "tab-string-line";

        const name = document.createElement("span");
        name.className = "tab-string-name mono";
        name.textContent = midiToStaffLabel(midi, idx === 0);

        const rule = document.createElement("div");
        rule.className = "tab-string-rule";

        line.appendChild(name);
        line.appendChild(rule);
        dom.tabStaffGrid.appendChild(line);
      });

      const barlines = document.createElement("div");
      barlines.className = "tab-barlines";
      barlines.setAttribute("aria-hidden", "true");
      for (let b = 0; b < 4; b++) {
        const col = document.createElement("span");
        col.className = "tab-barline-col";
        barlines.appendChild(col);
      }
      dom.tabStaffGrid.appendChild(barlines);
    }
  }

  /* ------------------------------------------------------------------------
     STATE MUTATION & NATIVE SYNCHRONIZATION
     ------------------------------------------------------------------------ */
  function setWorkspace(key) {
    if (!WORKSPACE_ORDER.includes(key) || state.activeWorkspace === key) return;
    state.activeWorkspace = key;
    renderWorkspaceTabs();
    announce("Workspace " + key);
  }

  function setTheme(theme, pushToNative) {
    if (!VALID_THEMES.has(theme)) return;
    state.theme = theme;
    persistThemeLocal(theme);
    renderTheme();

    if (pushToNative && bridge.isAvailable()) {
      bridge.setTheme(theme).catch(() => {
        /* native host may reject if shutting down */
      });
    }
  }

  function flushInputTrimNative() {
    pendingTrimSendRaf = 0;
    if (bridge.isAvailable()) {
      bridge.setInputTrimDb(state.inputTrimDb).catch(() => {
        /* ignore transient IPC errors */
      });
    }
  }

  function setInputTrimDb(db, pushToNative, immediate) {
    const next = clamp(roundToStep(Number(db), 0.1), TRIM_MIN_DB, TRIM_MAX_DB);
    const normalized = Math.abs(next) < 0.05 ? 0.0 : Number(next.toFixed(1));
    state.inputTrimDb = normalized;
    renderInputTrim();

    if (pushToNative && bridge.isAvailable()) {
      if (immediate) {
        if (pendingTrimSendRaf) {
          cancelAnimationFrame(pendingTrimSendRaf);
          pendingTrimSendRaf = 0;
        }
        flushInputTrimNative();
      } else if (!pendingTrimSendRaf) {
        pendingTrimSendRaf = window.requestAnimationFrame(flushInputTrimNative);
      }
    }
  }

  function setDcFilterEnabled(enabled, pushToNative) {
    state.dcFilterEnabled = Boolean(enabled);
    renderDcFilter();

    if (pushToNative && bridge.isAvailable()) {
      bridge.setDcFilterEnabled(state.dcFilterEnabled).catch(() => {
        /* ignore transient IPC errors */
      });
    }
  }

  function setMonitorEnabled(enabled, pushToNative) {
    state.monitorEnabled = Boolean(enabled);
    renderHostAndRuntimeMode();
    renderTelemetry();

    if (pushToNative && bridge.isAvailable()) {
      bridge.setMonitorEnabled(state.monitorEnabled).catch(() => {
        /* ignore transient IPC errors */
      });
    }
  }

  function clearClipLatch(pushToNative) {
    state.clipped = false;
    state.peakHoldDb = state.peakDb;
    renderTelemetry();

    if (pushToNative && bridge.isAvailable()) {
      bridge.clearClip().catch(() => {
        /* ignore transient IPC errors */
      });
    }
    announce("Input clip latch cleared.");
  }

  function parseHostMode(payload) {
    if (!payload || typeof payload !== "object") return null;
    const rawMode =
      typeof payload.mode === "string"
        ? payload.mode
        : typeof payload.hostMode === "string"
          ? payload.hostMode
          : "";
    if (rawMode) {
      const m = rawMode.toLowerCase();
      if (m.includes("daw") || m.includes("plugin") || m.includes("insert")) return "daw";
      if (m.includes("standalone")) return "standalone";
    }
    if (payload.isPlugin === true || payload.pluginMode === true || payload.isDawInsert === true) {
      return "daw";
    }
    if (payload.isPlugin === false || payload.isStandalone === true) {
      return "standalone";
    }
    return null;
  }

  function applyNativeState(payload) {
    if (!payload || typeof payload !== "object") return;

    if (VALID_THEMES.has(payload.theme)) {
      setTheme(payload.theme, false);
    }

    if (!isDraggingTrim) {
      const trimCandidate =
        payload.inputTrimDb !== undefined
          ? payload.inputTrimDb
          : payload.trimDb !== undefined
            ? payload.trimDb
            : undefined;
      if (typeof trimCandidate === "number" && Number.isFinite(trimCandidate)) {
        setInputTrimDb(trimCandidate, false, false);
      }
    }

    const dcCandidate =
      payload.dcFilterEnabled !== undefined
        ? payload.dcFilterEnabled
        : payload.dcHpfEnabled !== undefined
          ? payload.dcHpfEnabled
          : undefined;
    if (typeof dcCandidate === "boolean") {
      setDcFilterEnabled(dcCandidate, false);
    }

    if (typeof payload.monitorEnabled === "boolean") {
      state.monitorEnabled = payload.monitorEnabled;
    }

    if (typeof payload.deviceName === "string") {
      state.deviceName = payload.deviceName.trim();
    }
    if (typeof payload.deviceType === "string") {
      state.deviceType = payload.deviceType.trim();
    }
    if (typeof payload.deviceOpen === "boolean") {
      state.deviceOpen = payload.deviceOpen;
    }
    if (typeof payload.audioError === "string") {
      state.audioError = payload.audioError.trim();
    }

    if (typeof payload.sampleRate === "number" && Number.isFinite(payload.sampleRate) && payload.sampleRate > 0) {
      state.sampleRate = payload.sampleRate;
    }
    if (typeof payload.bufferSize === "number" && Number.isFinite(payload.bufferSize) && payload.bufferSize > 0) {
      state.bufferSize = payload.bufferSize;
    }
    if (typeof payload.latencyMs === "number" && Number.isFinite(payload.latencyMs) && payload.latencyMs >= 0) {
      state.latencyMs = payload.latencyMs;
    } else if (
      typeof payload.sampleRate === "number" &&
      typeof payload.bufferSize === "number" &&
      payload.sampleRate > 0
    ) {
      state.latencyMs = (payload.bufferSize / payload.sampleRate) * 1000.0;
    }

    if (typeof payload.channelLabel === "string" && payload.channelLabel.trim()) {
      state.channelLabel = payload.channelLabel.trim();
    }

    if (typeof payload.calibrated === "boolean") {
      state.calibrated = payload.calibrated;
      renderWorkspaceTabs();
    }

    const parsedMode = parseHostMode(payload);
    if (parsedMode) {
      state.hostMode = parsedMode;
    } else if (state.nativeConnected && state.hostMode === "preview") {
      state.hostMode = "standalone";
    }

    renderHostAndRuntimeMode();

    // Also process any telemetry fields bundled into initial state snapshots
    if (
      payload.peakDb !== undefined ||
      payload.peakDbfs !== undefined ||
      payload.rmsDb !== undefined ||
      payload.tapADropped !== undefined ||
      payload.droppedSamples !== undefined ||
      payload.clipped !== undefined
    ) {
      applyTelemetry(payload);
    }
  }

  function applyTelemetry(payload) {
    if (!payload || typeof payload !== "object") return;

    const peakVal =
      payload.peakDb !== undefined
        ? payload.peakDb
        : payload.peakDbfs !== undefined
          ? payload.peakDbfs
          : payload.tapAPeakDb;
    if (typeof peakVal === "number") {
      state.peakDb = Number.isFinite(peakVal) ? peakVal : -Infinity;
    }

    const rmsVal =
      payload.rmsDb !== undefined
        ? payload.rmsDb
        : payload.rmsDbfs !== undefined
          ? payload.rmsDbfs
          : payload.tapARmsDb;
    if (typeof rmsVal === "number") {
      state.rmsDb = Number.isFinite(rmsVal) ? rmsVal : -Infinity;
    }

    const clipVal =
      payload.clipped !== undefined
        ? payload.clipped
        : payload.clipLatched !== undefined
          ? payload.clipLatched
          : payload.isClipped;
    if (typeof clipVal === "boolean") {
      state.clipped = clipVal;
    } else if (Number.isFinite(state.peakDb) && state.peakDb > -0.3) {
      state.clipped = true;
    }

    const dropsVal =
      payload.tapADropped !== undefined
        ? payload.tapADropped
        : payload.droppedSamples !== undefined
          ? payload.droppedSamples
          : payload.ringDrops !== undefined
            ? payload.ringDrops
            : payload.drops;
    if (typeof dropsVal === "number" && Number.isFinite(dropsVal)) {
      state.droppedSamples = Math.max(0, Math.floor(dropsVal));
    }

    // Reconcile control mirrors pushed in 60 Hz telemetry packets
    if (!isDraggingTrim && typeof payload.inputTrimDb === "number" && Number.isFinite(payload.inputTrimDb)) {
      const incomingTrim = Number(clamp(payload.inputTrimDb, TRIM_MIN_DB, TRIM_MAX_DB).toFixed(1));
      if (Math.abs(incomingTrim - state.inputTrimDb) >= 0.05) {
        state.inputTrimDb = incomingTrim;
        renderInputTrim();
      }
    }

    if (typeof payload.dcFilterEnabled === "boolean" && payload.dcFilterEnabled !== state.dcFilterEnabled) {
      state.dcFilterEnabled = payload.dcFilterEnabled;
      renderDcFilter();
    }

    let ioChanged = false;
    if (typeof payload.monitorEnabled === "boolean" && payload.monitorEnabled !== state.monitorEnabled) {
      state.monitorEnabled = payload.monitorEnabled;
      ioChanged = true;
    }
    if (typeof payload.deviceOpen === "boolean" && payload.deviceOpen !== state.deviceOpen) {
      state.deviceOpen = payload.deviceOpen;
      ioChanged = true;
    }
    const parsedMode = parseHostMode(payload);
    if (parsedMode && parsedMode !== state.hostMode) {
      state.hostMode = parsedMode;
      ioChanged = true;
    }
    if (typeof payload.sampleRate === "number" && payload.sampleRate > 0 && payload.sampleRate !== state.sampleRate) {
      state.sampleRate = payload.sampleRate;
      ioChanged = true;
    }
    if (typeof payload.bufferSize === "number" && payload.bufferSize > 0 && payload.bufferSize !== state.bufferSize) {
      state.bufferSize = payload.bufferSize;
      ioChanged = true;
    }
    if (typeof payload.latencyMs === "number" && payload.latencyMs >= 0 && payload.latencyMs !== state.latencyMs) {
      state.latencyMs = payload.latencyMs;
      ioChanged = true;
    }
    if (ioChanged) {
      renderHostAndRuntimeMode();
    }

    renderTelemetry();
  }

  /* ------------------------------------------------------------------------
     INTERACTIVE CONTROLS WIRING
     ------------------------------------------------------------------------ */
  function bindWorkspaceControls() {
    dom.tabButtons.forEach((btn) => {
      btn.addEventListener("click", () => {
        setWorkspace(btn.getAttribute("data-workspace"));
      });
    });

    if (dom.railProfileBtn) {
      dom.railProfileBtn.addEventListener("click", () => {
        setWorkspace("calibrate");
      });
    }

    // Global Studio Keyboard Shortcuts: Ctrl/Cmd + 1..4
    window.addEventListener("keydown", (event) => {
      if (!(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) return;
      const idx = parseInt(event.key, 10) - 1;
      if (idx >= 0 && idx < WORKSPACE_ORDER.length) {
        event.preventDefault();
        setWorkspace(WORKSPACE_ORDER[idx]);
      }
    });
  }

  function bindThemeSwitcher() {
    dom.themeButtons.forEach((btn) => {
      btn.addEventListener("click", () => {
        const nextTheme = btn.getAttribute("data-theme-choice");
        setTheme(nextTheme, true);
        announce("Theme switched to " + (nextTheme === "royal-purple" ? "Royal Purple" : "Obsidian Amber"));
      });
    });
  }

  function bindInputTrimKnob() {
    const knob = dom.inputTrimKnob;
    if (!knob) return;

    let activePointerId = null;
    let lastClientY = 0;
    let currentDragDb = state.inputTrimDb;

    knob.addEventListener("pointerdown", (event) => {
      if (event.button !== 0) return;
      event.preventDefault();
      knob.focus();

      // Alt/Option + Click resets to 0.0 dB
      if (event.altKey) {
        setInputTrimDb(TRIM_DEFAULT_DB, true, true);
        announce("Input Trim reset to 0.0 dB");
        return;
      }

      isDraggingTrim = true;
      activePointerId = event.pointerId;
      lastClientY = event.clientY;
      currentDragDb = state.inputTrimDb;
      knob.classList.add("is-dragging");
      if (typeof knob.setPointerCapture === "function") {
        knob.setPointerCapture(event.pointerId);
      }
      renderInputTrim();
    });

    knob.addEventListener("pointermove", (event) => {
      if (!isDraggingTrim || event.pointerId !== activePointerId) return;
      const deltaY = lastClientY - event.clientY;
      lastClientY = event.clientY;

      // 180px vertical drag = full 48 dB sweep; Shift = 10x fine-tune (1800px)
      const fullSweepPx = event.shiftKey ? 1800.0 : 180.0;
      const deltaDb = (deltaY / fullSweepPx) * (TRIM_MAX_DB - TRIM_MIN_DB);
      currentDragDb = clamp(currentDragDb + deltaDb, TRIM_MIN_DB, TRIM_MAX_DB);
      setInputTrimDb(currentDragDb, true, false);
    });

    function finishDrag(event) {
      if (!isDraggingTrim || event.pointerId !== activePointerId) return;
      isDraggingTrim = false;
      activePointerId = null;
      knob.classList.remove("is-dragging");
      if (typeof knob.releasePointerCapture === "function") {
        try {
          knob.releasePointerCapture(event.pointerId);
        } catch (_) {
          /* ignore if already released */
        }
      }
      setInputTrimDb(state.inputTrimDb, true, true);
    }

    knob.addEventListener("pointerup", finishDrag);
    knob.addEventListener("pointercancel", finishDrag);

    knob.addEventListener("dblclick", (event) => {
      event.preventDefault();
      setInputTrimDb(TRIM_DEFAULT_DB, true, true);
      announce("Input Trim reset to 0.0 dB");
    });

    if (dom.trimValueReadout) {
      dom.trimValueReadout.addEventListener("dblclick", (event) => {
        event.preventDefault();
        setInputTrimDb(TRIM_DEFAULT_DB, true, true);
        announce("Input Trim reset to 0.0 dB");
      });
    }

    knob.addEventListener(
      "wheel",
      (event) => {
        event.preventDefault();
        const step = event.shiftKey ? 0.1 : 0.5;
        const dir = event.deltaY < 0 ? 1 : -1;
        setInputTrimDb(state.inputTrimDb + dir * step, true, true);
      },
      { passive: false }
    );

    knob.addEventListener("keydown", (event) => {
      const fineStep = 0.5;
      const coarseStep = 3.0;
      const step = event.shiftKey ? coarseStep : fineStep;

      if (event.key === "ArrowUp" || event.key === "ArrowRight") {
        event.preventDefault();
        setInputTrimDb(state.inputTrimDb + step, true, true);
      } else if (event.key === "ArrowDown" || event.key === "ArrowLeft") {
        event.preventDefault();
        setInputTrimDb(state.inputTrimDb - step, true, true);
      } else if (event.key === "PageUp") {
        event.preventDefault();
        setInputTrimDb(state.inputTrimDb + 6.0, true, true);
      } else if (event.key === "PageDown") {
        event.preventDefault();
        setInputTrimDb(state.inputTrimDb - 6.0, true, true);
      } else if (event.key === "Home") {
        event.preventDefault();
        setInputTrimDb(TRIM_MIN_DB, true, true);
      } else if (event.key === "End") {
        event.preventDefault();
        setInputTrimDb(TRIM_MAX_DB, true, true);
      } else if (event.key === "0" || event.key === "Backspace" || event.key === "Delete") {
        event.preventDefault();
        setInputTrimDb(TRIM_DEFAULT_DB, true, true);
      }
    });
  }

  function bindHardwareSwitches() {
    if (dom.dcFilterToggle) {
      dom.dcFilterToggle.addEventListener("click", () => {
        const next = !state.dcFilterEnabled;
        setDcFilterEnabled(next, true);
        announce("20 Hz DC High-Pass Filter " + (next ? "enabled" : "bypassed"));
      });
    }

    if (dom.clipLatchBtn) {
      dom.clipLatchBtn.addEventListener("click", () => {
        clearClipLatch(true);
      });
    }

    if (dom.tapBMonitorBtn) {
      dom.tapBMonitorBtn.addEventListener("click", () => {
        if (state.hostMode === "daw") return;
        const next = !state.monitorEnabled;
        setMonitorEnabled(next, true);
        announce("Direct Monitor " + (next ? "enabled" : "muted"));
      });
    }
  }

  /* ------------------------------------------------------------------------
     BOOTSTRAP & NATIVE HYDRATION
     ------------------------------------------------------------------------ */
  function hydrateFromNativeHost() {
    if (!bridge.isAvailable()) {
      state.nativeConnected = false;
      state.hostMode = "preview";
      renderHostAndRuntimeMode();
      renderTelemetry();
      return;
    }

    state.nativeConnected = true;
    state.hostMode = "standalone";

    bridge.on("telemetry", (payload) => {
      applyTelemetry(payload);
    });

    bridge.on("state", (payload) => {
      applyNativeState(payload);
    });

    renderHostAndRuntimeMode();

    bridge
      .getInitialState()
      .then((initial) => {
        if (initial && typeof initial === "object") {
          applyNativeState(initial);
        } else {
          renderHostAndRuntimeMode();
          renderTelemetry();
        }
      })
      .catch(() => {
        renderHostAndRuntimeMode();
        renderTelemetry();
      });
  }

  function init() {
    cacheDom();
    state.theme = readSavedTheme();

    buildTopbarMeterSegments();
    buildTapAMeterSegments();
    buildTrimKnobTicks();

    bindWorkspaceControls();
    bindThemeSwitcher();
    bindInputTrimKnob();
    bindHardwareSwitches();

    renderTheme();
    renderWorkspaceTabs();
    renderInputTrim();
    renderDcFilter();
    renderTuningPresetWorkspace();
    renderHostAndRuntimeMode();
    renderTelemetry();

    hydrateFromNativeHost();

    // Clean read/write hook for native diagnostics and automated UI inspection
    window.ChoralimUI = {
      getState: () => Object.assign({}, state),
      setTheme: (theme) => setTheme(theme, true),
      setWorkspace: (workspace) => setWorkspace(workspace),
      applyState: (payload) => applyNativeState(payload),
      applyTelemetry: (payload) => applyTelemetry(payload)
    };
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
