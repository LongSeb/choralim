/* ==========================================================================
   CHORALIM STUDIO — JUCE 8 NATIVE BRIDGE & STUDIO UI CONTROLLER
   SPDX-License-Identifier: Apache-2.0

   Vanilla ES2020 · Zero external dependencies · Runs identically inside:
     1. JUCE 8 WebBrowserComponent (WKWebView macOS / WebView2 Windows)
     2. Standalone desktop browser (preview mode with explicit preview triggers)
   ========================================================================== */

(function () {
  "use strict";

  /* ------------------------------------------------------------------------
     CONSTANTS & UNIFIED TUNING PRESET LIBRARY (Matches core/tuning.cpp)
     ------------------------------------------------------------------------ */
  const THEME_STORAGE_KEY = "choralim.theme";
  const PREVIEW_PROFILES_KEY = "choralim.preview.profiles";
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

  const A4_MIN_HZ = 415.0;
  const A4_MAX_HZ = 466.0;
  const A4_DEFAULT_HZ = 440.0;

  // Hold local optimistic state after user drag/toggle so in-flight 60 Hz telemetry never flickers back
  const OPTIMISTIC_HOLD_MS = 280;

  const NOTE_NAMES = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"];
  const MIN_STRING_HZ = 20;
  const MAX_STRING_HZ = 1400;

  // Unified kebab-case IDs & String 1 (highest) -> String N (lowest) ordering matching core/tuning.cpp
  const TUNING_PRESETS = [
    { id: "e-standard",   name: "E Standard",         strings: 6, midis: [64, 59, 55, 50, 45, 40] },
    { id: "drop-d",       name: "Drop D",             strings: 6, midis: [64, 59, 55, 50, 45, 38] },
    { id: "eb-standard",  name: "Eb Standard",        strings: 6, midis: [63, 58, 54, 49, 44, 39] },
    { id: "dadgad",       name: "DADGAD",             strings: 6, midis: [62, 57, 55, 50, 45, 38] },
    { id: "drop-c",       name: "Drop C",             strings: 6, midis: [62, 57, 53, 48, 43, 36] },
    { id: "open-g",       name: "Open G",             strings: 6, midis: [62, 59, 55, 50, 43, 38] },
    { id: "b-standard-7", name: "B Standard (7-Str)", strings: 7, midis: [64, 59, 55, 50, 45, 40, 35] },
    { id: "drop-a-7",     name: "Drop A (7-Str)",     strings: 7, midis: [64, 59, 55, 50, 45, 40, 33] }
  ];

  const PICKUP_XP_RATIOS = {
    "Neck": 0.242,
    "Pos 4": 0.208,
    "Middle": 0.162,
    "Pos 2": 0.118,
    "Bridge": 0.076,
    "Split Coil": 0.192
  };

  // Authentic physical open-string Fletcher B baseline by string index 1..7 (plain G3 exhibits higher B than wound D3)
  const PREVIEW_STRING_BASE_B = {
    1: 3.82e-5,
    2: 9.85e-5,
    3: 2.58e-4,
    4: 1.06e-4,
    5: 9.15e-5,
    6: 7.85e-5,
    7: 1.04e-4
  };

  const PREVIEW_STRING_TILT = {
    1: -7.9,
    2: -7.2,
    3: -6.8,
    4: -6.3,
    5: -6.0,
    6: -5.8,
    7: -5.4
  };

  /* ------------------------------------------------------------------------
     APPLICATION STATE
     ------------------------------------------------------------------------ */
  function createEmptyStringData(stringNumber, midiNote, referenceA4Hz) {
    return {
      stringNumber: stringNumber,
      midiNote: midiNote,
      targetHz: midiToHz(midiNote, referenceA4Hz),
      calibrated: false,
      f0Hz: null,
      fletcherB: null,
      fretScalingGamma: 2.0,
      spectralTiltDbPerOct: null,
      pickupRatio: null,
      partials: [],
      fret12Locked: false
    };
  }

  function buildInitialStringMap(preset, referenceA4Hz) {
    const map = {};
    for (let i = 0; i < preset.strings; i++) {
      const strNum = i + 1;
      map[strNum] = createEmptyStringData(strNum, preset.midis[i], referenceA4Hz);
    }
    return map;
  }

  const defaultPreset = TUNING_PRESETS[0];

  const state = {
    nativeConnected: false,
    hostMode: "preview", // "preview" | "standalone" | "daw"
    activeWorkspace: "calibrate",
    theme: "obsidian-amber",

    // Workspace 02: Signal & Hardware Input
    inputTrimDb: TRIM_DEFAULT_DB,
    dcFilterEnabled: true,
    monitorEnabled: false,
    channelLabel: "",
    deviceName: "",
    deviceType: "",
    deviceOpen: false,
    audioError: "",

    sampleRate: 48000,
    bufferSize: 128,
    latencyMs: null,
    inputChannelActive: true,
    analysisWorkerRunning: true,

    peakDb: -Infinity,
    rmsDb: -Infinity,
    peakHoldDb: -Infinity,
    peakHoldUpdatedAt: 0,
    clipped: false,
    droppedSamples: null,

    // Audio Interface I/O Popover State
    audioIo: {
      open: false,
      loading: false,
      applying: false,
      error: "",
      request: 0,
      deviceTypes: [],
      inputDevices: [],
      outputDevices: [],
      inputChannels: [],
      availableSampleRates: [],
      availableBufferSizes: [],
      selectedDriver: "",
      selectedInputDevice: "",
      selectedOutputDevice: "",
      selectedInputChannel: 0,
      selectedSampleRate: 0,
      selectedBufferSize: 0,
      currentDriver: "",
      currentInput: "",
      currentOutput: ""
    },

    // Workspace 01: Live Calibration Studio State
    calibrated: false,
    calibration: {
      phase: "idle", // "idle" | "noise_floor" | "open_string" | "fret12" | "complete"
      isRunning: false,
      stringCount: defaultPreset.strings,
      presetId: defaultPreset.id,
      isCustom: false,
      midis: defaultPreset.midis.slice(), // indexed [0] = String 1 (highest) .. [N-1] = lowest
      referenceA4Hz: A4_DEFAULT_HZ,
      scaleLengthMm: 635.0,
      pickupLabel: "Neck",
      enableFret12Pass: false,
      instrumentName: "Electric Guitar",
      manualHz: {},
      draft: false,
      nameEdited: false,
      busy: false,
      traceString: null,
      activeProfileId: "",

      activeString: defaultPreset.strings, // Lowest string (Str 6) selected initially
      inspectedString: defaultPreset.strings,
      takesCaptured: 0,
      takesRequired: 2,
      captureProgress: 0, // 0..1
      captureHint: "",
      commandError: "",
      rejectionReason: "",
      rejectionIsClip: false,

      noiseFloorDb: null,
      mainsHumHz: null,

      // Real-time tuner state
      pitchValid: false,
      detectedHz: null,
      centsOffset: 0.0,
      lastPitchAt: 0,
      unclearPitch: false,
      pitchStatusSince: null,

      strings: buildInitialStringMap(defaultPreset, A4_DEFAULT_HZ),
      savedProfiles: []
    }
  };

  // Async-setter optimistic hold timestamps (prevents 60 Hz telemetry snap-back)
  const optimisticUntil = {
    inputTrimDb: 0,
    dcFilterEnabled: 0,
    monitorEnabled: 0,
    clipped: 0
  };

  let isDraggingTrim = false;
  let pendingTrimSendRaf = 0;
  let isDraggingA4 = false;
  let isEditingA4 = false;

  // Critically damped optical tuner animation state
  const tunerAnim = {
    rafId: 0,
    lastFrameMs: 0,
    needleCents: 0,
    needleVel: 0,
    strobePhase: 0,
    reducedMotion: false
  };

  // Preview-only simulation state (never used when native JUCE backend exists)
  const previewSim = {
    pluckActive: false,
    pluckStartMs: 0,
    pluckDurationMs: 1350,
    pluckStringNum: 6,
    pluckIsFret12: false,
    pluckInitialCents: 0,
    pluckTargetCents: 0,
  };

  let canvasTokens = {};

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

      const timeoutMs = name === "setAudioConfig" || name === "getAudioDevices" ? 7000 : 4500;
      const resultId = this.nextPromiseId++;
      return new Promise((resolve, reject) => {
        // A native file picker may stay open until the player returns.
        const picker = name === "exportTake" || name === "projectFile" ||
          (name === "takeCommand" && params[0]?.action === "tabPlugin" && params[0].operation === "choose") ||
          (name === "mediaCommand" && ["choose", "import", "saveVideo"].includes(params[0]?.action)) ||
          (name === "monitorCommand" && params[0]?.action === "choose");
        const timer = picker ? null : setTimeout(() => {
          if (this.pendingPromises.has(resultId)) {
            this.pendingPromises.delete(resultId);
            reject(new Error("Native function timed out: " + name));
          }
        }, timeoutMs);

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

    // M1.1 Native API (Preserved verbatim)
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

    // M1.2 Audio Interface I/O Native API
    getAudioDevices(driver) {
      return driver ? this.invoke("getAudioDevices", driver) : this.invoke("getAudioDevices");
    }

    setAudioConfig(cfg) {
      return this.invoke("setAudioConfig", cfg);
    }

    // M1.2 Per-String Calibration Native API
    getCalibrationState() {
      return this.invoke("getCalibrationState");
    }

    configureCalibration(cfg) {
      return this.invoke("configureCalibration", cfg);
    }

    startCalibration() {
      return this.invoke("startCalibration");
    }

    cancelCalibration() {
      return this.invoke("cancelCalibration");
    }

    skipNoiseFloor() {
      return this.invoke("skipNoiseFloor");
    }

    selectCalibrationString(strNum) {
      return this.invoke("selectCalibrationString", Number(strNum));
    }

    retryCalibrationString() {
      return this.invoke("retryCalibrationString");
    }

    saveCalibrationProfile(name) {
      return this.invoke("saveCalibrationProfile", String(name));
    }

    loadCalibrationProfile(profileId) {
      return this.invoke("loadCalibrationProfile", String(profileId));
    }

    listCalibrationProfiles() {
      return this.invoke("listCalibrationProfiles");
    }
  }

  const bridge = new JuceNativeBridge();
  if (window.__JUCE__?.initialisationData?.__juce__functions?.includes("monitorCommand")) {
    window.choralimMonitorCommand = request => bridge.invoke("monitorCommand", request);
  }
  let takeStudio = null; // Only installed when the standalone host advertises take support.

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
    dom.tabCalibrate = document.getElementById("tab-calibrate");
    dom.calStatusDot = document.getElementById("calStatusDot");

    // Topbar telemetry & controls
    dom.topbarMeterBay = document.getElementById("topbarMeterBay");
    dom.meterSegments = document.getElementById("meterSegments");
    dom.meterRmsFill = document.getElementById("meterRmsFill");
    dom.meterPeakText = document.getElementById("meterPeakText");
    dom.clipLatchBtn = document.getElementById("clipLatchBtn");
    dom.themeButtons = Array.from(document.querySelectorAll("[data-theme-choice]"));

    // Audio I/O Trigger & Popover
    dom.ioPopoverTrigger = document.getElementById("ioPopoverTrigger");
    dom.ioDeviceChip = document.getElementById("ioDeviceChip");
    dom.ioTelemetryText = document.getElementById("ioTelemetryText");
    dom.ioModeBadge = document.getElementById("ioModeBadge");
    dom.audioIoPopover = document.getElementById("audioIoPopover");
    dom.ioPopoverRtl = document.getElementById("ioPopoverRtl");
    dom.ioPopoverCloseBtn = document.getElementById("ioPopoverCloseBtn");
    dom.ioErrorBanner = document.getElementById("ioErrorBanner");
    dom.ioHint = document.getElementById("ioHint");
    dom.ioErrorText = document.getElementById("ioErrorText");
    dom.ioStandaloneForm = document.getElementById("ioStandaloneForm");
    dom.ioDriverSelect = document.getElementById("ioDriverSelect");
    dom.ioInputDeviceSelect = document.getElementById("ioInputDeviceSelect");
    dom.ioOutputDeviceSelect = document.getElementById("ioOutputDeviceSelect");
    dom.ioInputChannelSelect = document.getElementById("ioInputChannelSelect");
    dom.ioSampleRateGroup = document.getElementById("ioSampleRateGroup");
    dom.ioBufferSizeGroup = document.getElementById("ioBufferSizeGroup");
    dom.ioLowLatencyBtn = document.getElementById("ioLowLatencyBtn");
    dom.ioBufferLatencyMeta = document.getElementById("ioBufferLatencyMeta");
    dom.ioRefreshBtn = document.getElementById("ioRefreshBtn");
    dom.ioApplyBtn = document.getElementById("ioApplyBtn");
    dom.ioDawChannelSelect = document.getElementById("ioDawChannelSelect");
    dom.ioDawApplyBtn = document.getElementById("ioDawApplyBtn");
    dom.ioDawChannelField = document.getElementById("ioDawChannelField");
    dom.ioDawReadonlyPanel = document.getElementById("ioDawReadonlyPanel");
    dom.ioDawHostVal = document.getElementById("ioDawHostVal");
    dom.ioDawRateVal = document.getElementById("ioDawRateVal");
    dom.ioDawBlockVal = document.getElementById("ioDawBlockVal");

    // Workspace 01: Live Calibration Studio
    dom.calStringCountBtns = Array.from(document.querySelectorAll("[data-string-count]"));
    dom.calPresetSelect = document.getElementById("calPresetSelect");
    dom.calA4Control = document.getElementById("calA4Control");
    dom.calA4Readout = document.getElementById("calA4Readout");
    dom.calA4Input = document.getElementById("calA4Input");
    dom.calScaleSelect = document.getElementById("calScaleSelect");
    dom.calPickupSelect = document.getElementById("calPickupSelect");
    dom.calFret12Toggle = document.getElementById("calFret12Toggle");
    dom.calStringNoteChips = document.getElementById("calStringNoteChips");
    dom.calCustomBadge = document.getElementById("calCustomBadge");
    dom.calResetTuningBtn = document.getElementById("calResetTuningBtn");

    dom.calStageEyebrow = document.getElementById("calStageEyebrow");
    dom.tunerFocus = document.getElementById("tunerFocus");
    dom.calTargetTitle = document.getElementById("calTargetTitle");
    dom.calTargetHz = document.getElementById("calTargetHz");
    dom.calMeasuredHz = document.getElementById("calMeasuredHz");
    dom.calDirFlat = document.getElementById("calDirFlat");
    dom.calDirLock = document.getElementById("calDirLock");
    dom.calDirSharp = document.getElementById("calDirSharp");
    dom.calCentsHero = document.getElementById("calCentsHero");
    dom.calNeedleTicks = document.getElementById("calNeedleTicks");
    dom.calNeedleCarriage = document.getElementById("calNeedleCarriage");
    dom.calStrobeCanvas = document.getElementById("calStrobeCanvas");
    dom.calCaptureProgress = document.getElementById("calCaptureProgress");
    dom.calPromptText = document.getElementById("calPromptText");
    dom.calRejectionLine = document.getElementById("calRejectionLine");
    dom.calRejectionText = document.getElementById("calRejectionText");
    dom.calPreviewPluckBtn = document.getElementById("calPreviewPluckBtn");
    dom.calDiscardBtn = document.getElementById("calDiscardBtn");
    dom.calSkipNoiseBtn = document.getElementById("calSkipNoiseBtn");
    dom.calRetryStringBtn = document.getElementById("calRetryStringBtn");
    dom.calCancelBtn = document.getElementById("calCancelBtn");
    dom.calStartBtn = document.getElementById("calStartBtn");

    dom.calTraceStringTag = document.getElementById("calTraceStringTag");
    dom.calReadoutB = document.getElementById("calReadoutB");
    dom.calReadoutF0 = document.getElementById("calReadoutF0");
    dom.calReadoutTilt = document.getElementById("calReadoutTilt");
    dom.calReadoutXp = document.getElementById("calReadoutXp");
    dom.calHarmonicCanvas = document.getElementById("calHarmonicCanvas");

    dom.calLockCountBadge = document.getElementById("calLockCountBadge");
    dom.calRailRow = document.getElementById("calRailRow");
    dom.calStringRailList = document.getElementById("calStringRailList");
    dom.calSavedProfileSelect = document.getElementById("calSavedProfileSelect");
    dom.calInstrumentNameInput = document.getElementById("calInstrumentNameInput");
    dom.calNoiseFloorVal = document.getElementById("calNoiseFloorVal");
    dom.calMainsHumVal = document.getElementById("calMainsHumVal");
    dom.calSaveProfileBtn = document.getElementById("calSaveProfileBtn");
    dom.calSaveFeedback = document.getElementById("calSaveFeedback");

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
    dom.ioPluginDelay = document.getElementById("ioPluginDelay");
    dom.ioAccessibleLabel = document.getElementById("ioAccessibleLabel");
    dom.calTraceSelect = document.getElementById("calTraceSelect");
    dom.diagActiveProfile = document.getElementById("diagActiveProfile");
    dom.diagProfileNotes = document.getElementById("diagProfileNotes");

    // Workspace 03 & 04
    dom.checkInputBtn = document.getElementById("checkInputBtn");
    dom.tabTuningChip = document.getElementById("tabTuningChip");
    dom.tabStaffGrid = document.getElementById("tabStaffGrid");
    dom.studioAnnouncer = document.getElementById("studioAnnouncer");
  }

  /* ------------------------------------------------------------------------
     PURE MATH, PHYSICS & FORMATTING HELPERS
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

  function midiToHz(midi, refA4) {
    const a4 = typeof refA4 === "number" && Number.isFinite(refA4) && refA4 > 0 ? refA4 : A4_DEFAULT_HZ;
    return a4 * Math.pow(2.0, (midi - 69) / 12.0);
  }

  function noteRange(a4) {
    return {
      low: Math.ceil(69 + 12 * Math.log2(MIN_STRING_HZ / a4)),
      high: Math.floor(69 + 12 * Math.log2(MAX_STRING_HZ / a4))
    };
  }

  function getPresetById(id) {
    return TUNING_PRESETS.find((p) => p.id === id) || TUNING_PRESETS[0];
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

  function formatCents(cents) {
    if (typeof cents !== "number" || !Number.isFinite(cents)) return "\u2014";
    const norm = Math.abs(cents) < 0.05 ? 0.0 : cents;
    const sign = norm > 0 ? "+" : "";
    return sign + norm.toFixed(1) + "\u00A2";
  }

  function formatScientificB(bVal) {
    if (typeof bVal !== "number" || !Number.isFinite(bVal) || bVal <= 0) {
      return "\u2014";
    }
    const exp = Math.floor(Math.log10(bVal));
    const mantissa = bVal / Math.pow(10, exp);
    return mantissa.toFixed(2) + "e" + String(exp);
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

  function bufferDurationMs(sampleRate, bufferSize) {
    if (!sampleRate || !bufferSize || sampleRate <= 0) return 0.0;
    return bufferSize * 1000 / sampleRate;
  }

  function announce(message) {
    if (!dom.studioAnnouncer || !message) return;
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

  function refreshCanvasTokens() {
    const cs = window.getComputedStyle(document.documentElement);
    const read = (name) => cs.getPropertyValue(name).trim();
    canvasTokens = {
      bgRecessed: read("--surface-recessed"),
      surface1: read("--surface-1"),
      borderHairline: read("--border-hairline"),
      gridMinor: read("--cal-grid-minor"),
      gridMajor: read("--cal-grid-major"),
      idealTick: read("--cal-ideal-tick"),
      strobeIdle: read("--cal-strobe-idle"),
      inkPrimary: read("--ink-primary"),
      inkSecondary: read("--ink-secondary"),
      inkMuted: read("--ink-muted"),
      accentPrimary: read("--accent-primary"),
      accentSoft: read("--accent-primary-soft"),
      accentWash: read("--accent-primary-wash"),
      good: read("--telemetry-good"),
      goodWash: read("--telemetry-good-wash"),
      warn: read("--telemetry-warn"),
      clip: read("--telemetry-clip"),
      di: read("--telemetry-di"),
      diSoft: read("--telemetry-di-soft"),
      diWash: read("--telemetry-di-wash"),
      fontMono: read("--font-mono") || "monospace"
    };
  }

  /* ------------------------------------------------------------------------
     INITIAL HARDWARE DOM CONSTRUCTION (METERS, ROTARY DIAL, NEEDLE RULER)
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

    const totalTicks = 25;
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

  function buildCalNeedleTicks() {
    if (!dom.calNeedleTicks) return;
    dom.calNeedleTicks.innerHTML = "";
    // Ticks from -50c to +50c in 2.5c increments (major ticks at -50, -25, -10, 0, +10, +25, +50)
    const majorSet = new Set([-50, -25, -10, 0, 10, 25, 50]);
    for (let c = -50; c <= 50; c += 2.5) {
      const tick = document.createElement("span");
      const pct = ((c + 50) / 100) * 100;
      let cls = "cal-scale-tick";
      if (c === 0) {
        cls += " is-zero";
      } else if (majorSet.has(c)) {
        cls += " is-major";
      }
      tick.className = cls;
      tick.style.left = pct.toFixed(2) + "%";
      dom.calNeedleTicks.appendChild(tick);
    }
  }

  /* ------------------------------------------------------------------------
     RENDER: GLOBAL SHELL, THEME, WORKSPACE TABS & SIGNAL WORKSPACE (02)
     ------------------------------------------------------------------------ */
  function renderTheme() {
    document.documentElement.setAttribute("data-theme", state.theme);
    dom.themeButtons.forEach((btn) => {
      const selected = btn.getAttribute("data-theme-choice") === state.theme;
      btn.classList.toggle("is-active", selected);
      btn.setAttribute("aria-pressed", String(selected));
    });
    refreshCanvasTokens();
    renderHarmonicCanvas();
    drawStrobeCanvas(0);
  }

  function renderWorkspaceTabs() {
    dom.tabButtons.forEach((btn) => {
      const key = btn.getAttribute("data-workspace");
      const active = key === state.activeWorkspace;
      btn.classList.toggle("is-active", active);
      btn.setAttribute("aria-selected", active ? "true" : "false");
      btn.tabIndex = active ? 0 : -1;
    });

    WORKSPACE_ORDER.forEach((key) => {
      const section = dom.workspaceViews[key];
      if (!section) return;
      const active = key === state.activeWorkspace;
      section.classList.toggle("is-active", active);
      section.hidden = !active;
    });

    renderCalibrationStatusDot();
    takeStudio?.refresh();

    if (state.activeWorkspace === "calibrate") {
      ensureTunerAnimationLoop();
      window.requestAnimationFrame(() => {
        renderHarmonicCanvas();
      });
    } else {
      stopTunerAnimationLoop();
    }
  }

  function renderCalibrationStatusDot() {
    const cal = state.calibration;
    let lockedCount = 0;
    for (let s = 1; s <= cal.stringCount; s++) {
      if (cal.strings[s] && cal.strings[s].calibrated) {
        lockedCount++;
      }
    }
    const allLocked = lockedCount === cal.stringCount && !cal.isRunning;
    state.calibrated = allLocked;

    if (dom.calStatusDot) {
      dom.calStatusDot.classList.toggle("is-calibrated", state.calibrated);
    }
    if (dom.tabCalibrate) {
      const count = lockedCount + " of " + cal.stringCount + " strings";
      dom.tabCalibrate.title = state.nativeConnected
        ? "Chromatic tuner and calibration (Ctrl+1 / Cmd+1) · " + count + " locked"
        : "Calibration preview · " + count;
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

  function hasInput() {
    return state.nativeConnected && state.deviceOpen && state.inputChannelActive && state.analysisWorkerRunning;
  }

  function hasSignal(rmsDb) {
    return Number.isFinite(rmsDb) && rmsDb > -72;
  }

  function renderHostAndRuntimeMode() {
    takeStudio?.refresh();
    if (state.nativeConnected && !hasInput()) {
      state.calibration.pitchValid = false;
      state.calibration.detectedHz = null;
      state.calibration.captureHint = "";
      state.calibration.unclearPitch = false;
      state.calibration.pitchStatusSince = null;
    }
    const isDaw = state.hostMode === "daw";
    const isNative = state.nativeConnected;
    const channel = state.channelLabel || (isDaw ? "Track input" : "Input");
    const hasLiveAudio = isNative && state.deviceOpen;
    const monitorLit = hasLiveAudio && (isDaw || state.monitorEnabled);
    const delay = hasLiveAudio && isDaw && state.latencyMs !== null ?
      Math.round(state.latencyMs * state.sampleRate / 1000) + " samples" : "";
    const ioStr = formatSampleRateKhz(state.sampleRate) + " · " + Math.round(state.bufferSize) + " samples";
    dom.ioTelemetryText.textContent = hasLiveAudio ? ioStr : "Audio I/O";
    dom.ioAccessibleLabel.textContent = "Audio interface settings. " + (hasInput() ? channel : "No input");
    dom.ioPluginDelay.textContent = delay || "—";

    if (dom.ioDeviceChip) {
      const displayDevice = state.deviceName;
      if (displayDevice) {
        dom.ioDeviceChip.textContent = displayDevice;
        dom.ioDeviceChip.hidden = false;
      } else {
        dom.ioDeviceChip.textContent = "";
        dom.ioDeviceChip.hidden = true;
      }
    }

    if (dom.ioPopoverRtl) {
      dom.ioPopoverRtl.textContent = !hasLiveAudio ? "Offline" :
        !isDaw && state.latencyMs > 0 ? state.latencyMs.toFixed(1) + " ms est. round trip" :
        bufferDurationMs(state.sampleRate, state.bufferSize).toFixed(2) + " ms per buffer";
      dom.ioPopoverRtl.title = hasLiveAudio && !isDaw && state.latencyMs > 0 ?
        "Estimated delay through the current devices and active monitor effects." : "";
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
          ? state.deviceType.toUpperCase() + " INSERT"
          : "DAW INSERT";
      } else if (!hasInput()) {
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
      dom.inputChannelTag.textContent = hasInput() ? channel : "NO INPUT";
      dom.inputChannelTag.title = hasInput() ? [state.deviceName, channel].filter(Boolean).join(" · ") : "";
    }

    if (dom.tapBRouteTitle && dom.tapBRouteDest && dom.tapBModeVal && dom.tapBModeSub && dom.tapBPdcVal) {
      if (isDaw) {
        dom.tapBRouteTitle.textContent = "DAW Insert";
        dom.tapBRouteDest.textContent = "\u2192 Track Slot 1";
        dom.tapBModeVal.textContent = hasLiveAudio ? "Passthrough" : "Idle";
        dom.tapBModeSub.textContent = "Pre-Amp Track Output";
        dom.tapBPdcVal.hidden = !delay;
        dom.tapBPdcVal.textContent = delay;
        if (dom.tapBIsolationNote) {
          dom.tapBIsolationNote.textContent = "PRE-FX INSERT \u00B7 ISOLATED FROM TAP A";
        }
      } else {
        dom.tapBRouteTitle.textContent = window.choralimMonitorCommand ? "Input monitor" : "Direct Monitor";
        dom.tapBRouteDest.textContent = "\u2192 Hardware Out";
        dom.tapBModeVal.textContent = state.monitorEnabled ? "Direct Passthrough" : "Monitor Muted";
        dom.tapBModeSub.textContent = hasLiveAudio ? "Hardware Output" : "Output Bus (Idle)";
        dom.tapBPdcVal.hidden = true;
        if (dom.tapBIsolationNote) {
          dom.tapBIsolationNote.textContent = "ISOLATED FROM TAP A";
        }
      }
    }

    if (dom.tapBMonitorBtn && dom.tapBJewel && dom.tapBStatusLabel) {
      dom.tapBMonitorBtn.disabled = isDaw || !hasLiveAudio;
      dom.tapBMonitorBtn.setAttribute("aria-pressed", monitorLit ? "true" : "false");
      dom.tapBJewel.classList.toggle("is-accent-lit", monitorLit);
      if (isDaw) {
        dom.tapBStatusLabel.textContent = hasLiveAudio ? "PASSTHROUGH" : "STANDBY";
      } else {
        dom.tapBStatusLabel.textContent = !isNative ? "PREVIEW ONLY" : monitorLit ? "MONITOR ON" : "MUTED";
      }
    }

    const monitorMuted = !monitorLit;
    const recordMonitor = document.getElementById("takeMonitor");
    recordMonitor.hidden = !takeStudio || isDaw;
    recordMonitor.disabled = !hasLiveAudio;
    recordMonitor.setAttribute("aria-pressed", String(monitorLit));
    recordMonitor.textContent = monitorLit ? "Monitor on" : "Monitor off";
    if (dom.tapBLane) dom.tapBLane.classList.toggle("is-muted", monitorMuted);
    if (dom.busPipeMonitor) dom.busPipeMonitor.classList.toggle("is-muted", monitorMuted);
    if (dom.busArrowMonitor) dom.busArrowMonitor.classList.toggle("is-muted", monitorMuted);
    if (dom.forkMonitorLabel) {
      dom.forkMonitorLabel.classList.toggle("is-muted", monitorMuted);
      dom.forkMonitorLabel.textContent = isDaw ? "INSERT" : "MONITOR";
    }

    if (dom.diagClockSub) {
      if (!isNative) {
        dom.diagClockSub.textContent = "PREVIEW \u00B7 NO AUDIO DEVICE";
      } else if (state.deviceName) {
        dom.diagClockSub.textContent = state.deviceName.toUpperCase();
      } else {
        dom.diagClockSub.textContent = isDaw ? "DAW HOST CLOCK" : "NATIVE AUDIO CLOCK";
      }
    }

    // Preview pluck button strictly hidden in native JUCE mode
    if (dom.calPreviewPluckBtn) {
      dom.calPreviewPluckBtn.hidden = isNative;
    }

    renderCalibrationTunerReadouts();
    renderCalibrationRailAndFooter();
    if (state.audioIo.open) {
      renderAudioIoPopover();
    }
  }

  function renderTelemetry() {
    if (!hasInput()) {
      state.droppedSamples = null;
      state.peakDb = state.peakHoldDb = state.rmsDb = -Infinity;
      state.clipped = false;
    }
    const now = performance.now();
    if (state.peakDb >= state.peakHoldDb || now - state.peakHoldUpdatedAt > 650) {
      state.peakHoldDb = state.peakDb;
      state.peakHoldUpdatedAt = now;
    }

    const peakPct = dbToPercent(state.peakDb);
    const holdPct = dbToPercent(state.peakHoldDb);
    const rmsPct = dbToPercent(state.rmsDb);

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

    if (dom.meterRmsFill) dom.meterRmsFill.style.width = rmsPct.toFixed(1) + "%";
    if (dom.meterPeakText) dom.meterPeakText.textContent = formatDbfs(state.peakDb, true);

    if (dom.topbarMeterBay) {
      dom.topbarMeterBay.title =
        "Peak: " + formatDbfs(state.peakDb, false) + " \u00B7 RMS: " + formatDbfs(state.rmsDb, false);
    }

    if (dom.clipLatchBtn) {
      dom.clipLatchBtn.classList.toggle("is-clipped", state.clipped);
      dom.clipLatchBtn.setAttribute(
        "aria-label",
        state.clipped
          ? "Input clip latched. Click to clear clip hold."
          : "Input clip indicator. Clean."
      );
    }

    const peakStr = formatDbfs(state.peakDb, false);
    const rmsStr = formatDbfs(state.rmsDb, false);

    if (dom.tapAPeakVal) {
      dom.tapAPeakVal.textContent = peakStr;
      dom.tapAPeakVal.classList.toggle("is-clip", state.clipped);
      dom.tapAPeakVal.classList.toggle("is-di", !state.clipped);
    }
    if (dom.tapARmsVal) dom.tapARmsVal.textContent = rmsStr;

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

    if (dom.tapABallisticRms) dom.tapABallisticRms.style.width = rmsPct.toFixed(1) + "%";
    window.choralimMonitorLevels?.(peakPct, rmsPct, state.deviceOpen ? state.sampleRate : 0,
      state.deviceOpen && state.monitorEnabled ? state.latencyMs : null);

    const isDeviceReady = hasInput();
    const signalPresent = isDeviceReady && hasSignal(state.rmsDb);
    dom.tapADropsVal.hidden = !isDeviceReady || state.droppedSamples === null;
    dom.tapADropsVal.textContent = dom.tapADropsVal.hidden ? "" : "Dropped samples · " + state.droppedSamples;
    dom.tapADropsVal.classList.toggle("is-clip", state.droppedSamples > 0);
    dom.tapAJewel.classList.toggle("is-di-lit", signalPresent);
    dom.tapALockLabel.textContent = !isDeviceReady ? "No input" : signalPresent ? "Dry DI active" : "Listening";

    const activeOpacity = (0.82 + (rmsPct / 100) * 0.18).toFixed(2);
    if (dom.busPipeDi) dom.busPipeDi.style.opacity = activeOpacity;
    if (dom.busPipeMonitor) {
      const monitorLit = state.hostMode === "daw" ? state.nativeConnected : state.monitorEnabled;
      dom.busPipeMonitor.style.opacity = monitorLit ? activeOpacity : "0.75";
    }
  }

  /* ------------------------------------------------------------------------
     RENDER: AUDIO INTERFACE I/O POPOVER (TOP BAR RIGHT)
     ------------------------------------------------------------------------ */
  function populateSelectOptions(select, items, current, indexed = false) {
    const key = JSON.stringify(items);
    if (select.dataset.options !== key) {
      select.dataset.options = key;
      select.replaceChildren(...items.map((label, i) => new Option(label, indexed ? String(i) : label)));
      if (!items.length) select.add(new Option("Unavailable", ""));
    }
    select.value = items.length ? String(current) : "";
  }

  function renderAudioChoices(group, values, field, disabled) {
    const io = state.audioIo;
    const key = values.join(",");
    if (group.dataset.options !== key) {
      group.dataset.options = key;
      group.replaceChildren(...values.map((value) => {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "io-seg-btn";
        button.setAttribute("role", "radio");
        button.value = value;
        button.textContent = field === "selectedSampleRate" ? String(value / 1000) : String(value);
        button.addEventListener("click", () => {
          io[field] = value;
          renderAudioIoPopover();
        });
        return button;
      }));
    }
    for (const button of group.children) {
      const checked = Number(button.value) === io[field];
      button.classList.toggle("is-active", checked);
      button.setAttribute("aria-checked", String(checked));
      button.tabIndex = checked ? 0 : -1;
      button.disabled = disabled;
    }
  }

  function lowLatencyBuffer(io) {
    // Scale 32 samples at 48 kHz with the clock. The host list is sorted smallest first.
    const target = 32 * Math.max(1, Math.round(io.selectedSampleRate / 48000));
    const sizes = io.availableBufferSizes.filter(size => Number.isInteger(size) && size >= 32);
    return sizes.filter(size => size <= target).pop() || sizes[0];
  }

  function renderAudioIoPopover() {
    const io = state.audioIo;
    const isDaw = state.hostMode === "daw";
    dom.audioIoPopover.hidden = !io.open;
    dom.ioPopoverTrigger.setAttribute("aria-expanded", String(io.open));
    if (!io.open) return;
    const busy = io.loading || io.applying;
    const capturing = state.calibration.isRunning || takeStudio?.active();
    const errMsg = io.error || (!isDaw && state.nativeConnected && !state.deviceOpen ? state.audioError : "");
    dom.ioErrorBanner.hidden = !errMsg;
    if (dom.ioErrorText.textContent !== errMsg) dom.ioErrorText.textContent = errMsg;
    dom.ioStandaloneForm.hidden = isDaw;
    dom.ioDawReadonlyPanel.hidden = !isDaw;
    if (isDaw) {
      dom.ioDawHostVal.textContent = [state.deviceName, state.deviceType].filter(Boolean).join(" · ") || "DAW Insert";
      dom.ioDawRateVal.textContent = state.deviceOpen ? formatSampleRateKhz(state.sampleRate) : "—";
      dom.ioDawBlockVal.textContent = state.deviceOpen ? Math.round(state.bufferSize) + " smp" : "—";
      dom.ioDawChannelField.hidden = !io.inputChannels.length;
      populateSelectOptions(dom.ioDawChannelSelect, io.inputChannels, io.selectedInputChannel, true);
      dom.ioDawApplyBtn.disabled = dom.ioDawChannelSelect.disabled = busy || capturing || io.inputChannels.length < 2;
      return;
    }

    const changingDevice = io.selectedDriver !== io.currentDriver ||
      io.selectedInputDevice !== io.currentInput || io.selectedOutputDevice !== io.currentOutput;
    const unavailable = !state.nativeConnected;
    const locked = busy || unavailable || capturing;
    populateSelectOptions(dom.ioDriverSelect, io.deviceTypes, io.selectedDriver);
    populateSelectOptions(dom.ioInputDeviceSelect, io.inputDevices, io.selectedInputDevice);
    populateSelectOptions(dom.ioOutputDeviceSelect, io.outputDevices, io.selectedOutputDevice);
    populateSelectOptions(dom.ioInputChannelSelect, changingDevice ? [] : io.inputChannels, io.selectedInputChannel, true);
    dom.ioDriverSelect.disabled = locked || !io.deviceTypes.length;
    dom.ioInputDeviceSelect.disabled = locked || !io.inputDevices.length;
    dom.ioOutputDeviceSelect.disabled = locked || !io.outputDevices.length;
    dom.ioInputChannelSelect.disabled = locked || changingDevice || !io.inputChannels.length;
    renderAudioChoices(dom.ioSampleRateGroup, changingDevice ? [] : io.availableSampleRates, "selectedSampleRate", locked);
    renderAudioChoices(dom.ioBufferSizeGroup, changingDevice ? [] : io.availableBufferSizes, "selectedBufferSize", locked);
    const preset = !changingDevice && state.deviceOpen && io.selectedSampleRate && lowLatencyBuffer(io);
    dom.ioLowLatencyBtn.disabled = locked || !preset || !io.selectedInputDevice;
    dom.ioLowLatencyBtn.title = preset ? "Select " + preset + " samples, then apply audio settings." : "";
    const duration = bufferDurationMs(io.selectedSampleRate, io.selectedBufferSize);
    dom.ioBufferLatencyMeta.textContent = duration && !changingDevice ? duration.toFixed(2) + " ms per buffer" : "samples";
    dom.ioApplyBtn.disabled = locked || !io.selectedDriver || !io.selectedInputDevice;
    dom.ioApplyBtn.textContent = io.applying ? "Applying…" : changingDevice ? "Apply Device" : "Apply Audio I/O";
    dom.ioRefreshBtn.disabled = unavailable || busy;
    dom.ioHint.textContent = unavailable ? "Device settings are available in the desktop app." :
      takeStudio?.active() ? "Stop recording or playback before changing audio settings." :
      capturing ? "Stop calibration before changing audio settings." :
      io.loading ? "Reading audio devices…" :
      changingDevice ? "Apply the device to see its channels, sample rates and buffer sizes." :
      !io.selectedInputDevice ? "Connect an audio input, then refresh." :
      preset ? "Smaller buffers reduce delay. Raise the buffer size if you hear crackles." : "";
  }

  function applyAudioDevicesResponse(res) {
    const io = state.audioIo;
    const select = (options, value) => options.includes(value) ? value : options[0];
    const numbers = (list, current) => Array.from(new Set([...(list || []), current]))
      .filter((n) => Number.isFinite(n) && n > 0).sort((a, b) => a - b);
    if (res.mode) state.hostMode = parseHostMode(res) || state.hostMode;
    io.deviceTypes = res.deviceTypes || [];
    io.inputDevices = res.inputDevices || [];
    io.outputDevices = res.outputDevices || [];
    io.inputChannels = (res.inputChannels || []).map((name, i) => name || "Channel " + (i + 1));
    io.currentDriver = res.currentDeviceType || "";
    io.currentInput = res.currentInputDevice || "";
    io.currentOutput = res.currentOutputDevice || "";
    io.selectedDriver = select(io.deviceTypes, res.queriedDeviceType || io.currentDriver) || "";
    io.selectedInputDevice = select(io.inputDevices, io.currentInput) || "";
    io.selectedOutputDevice = select(io.outputDevices, io.currentOutput) || "";
    io.selectedInputChannel = clamp(res.currentInputChannel || 0, 0, Math.max(0, io.inputChannels.length - 1));
    io.availableSampleRates = numbers(res.sampleRates, res.currentSampleRate);
    io.availableBufferSizes = numbers(res.bufferSizes, res.currentBufferSize);
    io.selectedSampleRate = select(io.availableSampleRates, res.currentSampleRate) || 0;
    io.selectedBufferSize = select(io.availableBufferSizes, res.currentBufferSize) || 0;
    io.error = res.error || "";
  }

  async function refreshAudioDevicesFromHost(driver) {
    if (!bridge.isAvailable()) return;
    const io = state.audioIo;
    const request = ++io.request;
    io.loading = true;
    renderAudioIoPopover();
    try {
      const result = await bridge.getAudioDevices(driver);
      if (request === io.request) applyAudioDevicesResponse(result);
    } catch (error) {
      if (request === io.request) io.error = error.message || "Could not read audio devices.";
    } finally {
      if (request === io.request) {
        io.loading = false;
        renderAudioIoPopover();
      }
    }
  }

  function setAudioPopoverOpen(open) {
    const io = state.audioIo;
    if (io.open === open) return;
    io.open = open;
    io.error = "";
    renderAudioIoPopover();
    if (open) {
      if (!io.applying) refreshAudioDevicesFromHost();
      dom.ioPopoverCloseBtn.focus();
    } else {
      io.request++;
      io.loading = false;
      if (dom.audioIoPopover.contains(document.activeElement)) dom.ioPopoverTrigger.focus();
    }
  }

  async function submitAudioConfig() {
    const io = state.audioIo;
    if (io.loading || io.applying || !state.nativeConnected || state.calibration.isRunning || takeStudio?.active()) return;
    const isDaw = state.hostMode === "daw";
    const changingDevice = !isDaw && (io.selectedDriver !== io.currentDriver ||
      io.selectedInputDevice !== io.currentInput || io.selectedOutputDevice !== io.currentOutput);
    const cfg = { inputChannelIndex: changingDevice ? 0 : io.selectedInputChannel };
    if (!isDaw) Object.assign(cfg, {
      deviceType: io.selectedDriver,
      inputDevice: io.selectedInputDevice,
      outputDevice: io.selectedOutputDevice,
      sampleRate: changingDevice ? 0 : io.selectedSampleRate,
      bufferSize: changingDevice ? 0 : io.selectedBufferSize
    });
    io.applying = true;
    takeStudio?.refresh();
    io.error = "";
    renderAudioIoPopover();
    renderCalibrationTunerReadouts();
    try {
      const res = await bridge.setAudioConfig(cfg);
      if (res?.state) applyNativeState(res.state);
      if (!res?.ok) throw new Error(res?.error || "Could not apply the audio settings.");
      if (changingDevice && io.open) {
        await refreshAudioDevicesFromHost();
      } else if (io.open) {
        setAudioPopoverOpen(false);
        dom.ioPopoverTrigger.focus();
      }
      announce("Audio settings applied.");
    } catch (error) {
      io.error = error.message;
    } finally {
      io.applying = false;
      takeStudio?.refresh();
      renderAudioIoPopover();
      renderCalibrationTunerReadouts();
      if (io.open && changingDevice && !io.error) dom.ioInputChannelSelect.focus();
    }
  }

  /* ------------------------------------------------------------------------
     RENDER: WORKSPACE 01 — LIVE CALIBRATION STUDIO & SHARED TUNING SYNC
     ------------------------------------------------------------------------ */
  function getLowToHighStringNumbers() {
    const nums = [];
    for (let s = state.calibration.stringCount; s >= 1; s--) {
      nums.push(s);
    }
    return nums;
  }

  function buildTuningSummaryStrings() {
    const cal = state.calibration;
    const preset = getPresetById(cal.presetId);
    const notesLowToHigh = getLowToHighStringNumbers().map((s) => midiToNoteName(cal.midis[s - 1]));
    const label = cal.isCustom ? "CUSTOM" : preset.name.toUpperCase();
    return {
      shortTitle: cal.stringCount + "-STR \u00B7 " + label,
      notesText: notesLowToHigh.join(" ")
    };
  }

  function syncSharedTuningDisplays() {
    const cal = state.calibration;
    const summary = buildTuningSummaryStrings();

    // Workspace 02 Console Status Rail
    if (dom.diagActiveProfile) dom.diagActiveProfile.textContent = summary.shortTitle;
    if (dom.diagProfileNotes) dom.diagProfileNotes.textContent = summary.notesText;

    // Workspace 04 Tablature Staff (String 1 highest at top -> String N lowest at bottom)
    if (dom.tabTuningChip) dom.tabTuningChip.textContent = summary.shortTitle;
    if (dom.tabStaffGrid) {
      dom.tabStaffGrid.setAttribute("aria-label", "Tab tuning, low to high. " + summary.notesText);
      dom.tabStaffGrid.innerHTML = "";
      for (let i = 0; i < cal.stringCount; i++) {
        const midi = cal.midis[i];
        const line = document.createElement("div");
        line.className = "tab-string-line";

        const name = document.createElement("span");
        name.className = "tab-string-name mono";
        name.textContent = midiToStaffLabel(midi, i === 0);

        const rule = document.createElement("div");
        rule.className = "tab-string-rule";

        line.appendChild(name);
        line.appendChild(rule);
        dom.tabStaffGrid.appendChild(line);
      }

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

  function renderCalibrationConfigStrip() {
    const cal = state.calibration;

    const locked = cal.isRunning || cal.busy;
    // 6-STR / 7-STR segmented toggle
    dom.calStringCountBtns.forEach((btn) => {
      const count = Number(btn.getAttribute("data-string-count"));
      const active = count === cal.stringCount;
      btn.classList.toggle("is-active", active);
      btn.setAttribute("aria-pressed", String(active));
      btn.disabled = locked;
    });
    for (const field of [dom.calPresetSelect, dom.calScaleSelect, dom.calPickupSelect,
      dom.calResetTuningBtn, dom.calFret12Toggle, dom.calA4Input]) field.disabled = locked;
    dom.calA4Control.tabIndex = locked ? -1 : 0;
    dom.calA4Control.setAttribute("aria-disabled", String(locked));

    // Preset selector
    if (dom.calPresetSelect) {
      const customOpt = dom.calPresetSelect.querySelector('option[value="custom"]');
      if (customOpt) {
        customOpt.hidden = !cal.isCustom;
      }
      dom.calPresetSelect.value = cal.isCustom ? "custom" : cal.presetId;
    }

    // A4 reference pitch readout
    if (dom.calA4Control && dom.calA4Readout) {
      const a4Str = cal.referenceA4Hz.toFixed(1) + " Hz";
      dom.calA4Readout.textContent = a4Str;
      dom.calA4Control.classList.toggle("is-custom", Math.abs(cal.referenceA4Hz - A4_DEFAULT_HZ) >= 0.05);
      dom.calA4Control.setAttribute("aria-valuenow", cal.referenceA4Hz.toFixed(1));
      dom.calA4Control.setAttribute("aria-valuetext", a4Str);
    }

    // Scale Length & Pickup selectors
    if (dom.calScaleSelect) {
      const targetVal = String(cal.scaleLengthMm);
      const matchOpt = Array.from(dom.calScaleSelect.options).find(
        (o) => Math.abs(Number(o.value) - cal.scaleLengthMm) < 0.001
      );
      if (matchOpt) {
        dom.calScaleSelect.value = matchOpt.value;
      } else {
        dom.calScaleSelect.add(new Option(targetVal + " mm", targetVal));
        dom.calScaleSelect.value = targetVal;
      }
    }

    if (dom.calPickupSelect) {
      const hasPickup = Array.from(dom.calPickupSelect.options).some((o) => o.value === cal.pickupLabel);
      if (!hasPickup && cal.pickupLabel) {
        const opt = document.createElement("option");
        opt.value = cal.pickupLabel;
        opt.textContent = cal.pickupLabel;
        dom.calPickupSelect.appendChild(opt);
      }
      dom.calPickupSelect.value = cal.pickupLabel;
    }

    if (dom.calFret12Toggle) {
      dom.calFret12Toggle.setAttribute("aria-checked", cal.enableFret12Pass ? "true" : "false");
    }

    // Keep controls mounted while live readings arrive and while a player edits a target.
    if (dom.calStringNoteChips.childElementCount !== cal.stringCount) {
      dom.calStringNoteChips.replaceChildren(...getLowToHighStringNumbers().map(buildTargetChip));
    }
    const preset = getPresetById(cal.presetId);
    const { low, high } = noteRange(cal.referenceA4Hz);
    for (const chip of dom.calStringNoteChips.children) {
      const n = Number(chip.dataset.string);
      const data = cal.strings[n];
      const note = chip.querySelector("select");
      const hz = chip.querySelector("input");
      chip.classList.toggle("is-custom", data.midiNote !== preset.midis[n - 1] || n in cal.manualHz);
      chip.classList.toggle("is-active-target", cal.isRunning && n === cal.activeString && cal.phase !== "noise_floor");
      // At the edge of the tracker range an exact target can round to a
      // note whose equal-tempered frequency is outside that range.
      const first = Math.min(low, data.midiNote);
      const last = Math.max(high, data.midiNote);
      const range = [low, high, first, last].join(",");
      if (note.dataset.range !== range) {
        const options = [];
        for (let m = first; m <= last; m++) {
          if ((m < low || m > high) && m !== data.midiNote) continue;
          const option = new Option(midiToNoteName(m), String(m));
          option.disabled = m < low || m > high;
          options.push(option);
        }
        note.replaceChildren(...options);
        note.dataset.range = range;
      }
      note.value = String(data.midiNote);
      note.disabled = hz.disabled = locked;
      if (document.activeElement !== hz) hz.value = formatTarget(data);
    }

    if (dom.calCustomBadge) dom.calCustomBadge.hidden = !cal.isCustom;
    if (dom.calResetTuningBtn) dom.calResetTuningBtn.hidden = !cal.isCustom;

    syncSharedTuningDisplays();
  }

  function formatTarget(data) {
    return data.stringNumber in state.calibration.manualHz ? String(data.targetHz) : data.targetHz.toFixed(2);
  }

  function buildTargetChip(n) {
    const chip = document.createElement("div");
    chip.className = "cal-string-chip mono";
    chip.dataset.string = n;
    const label = document.createElement("span");
    label.className = "cal-chip-num";
    label.textContent = n;
    const note = document.createElement("select");
    note.className = "cal-chip-select mono";
    note.setAttribute("aria-label", "String " + n + " target note");
    note.addEventListener("change", () => setStringTarget(n, Number(note.value)));

    const hz = document.createElement("input");
    hz.className = "cal-chip-hz mono";
    hz.inputMode = "decimal";
    hz.setAttribute("aria-label", "String " + n + " target in Hz");
    hz.title = "Exact frequency in Hz. Clear to follow the selected note and A4.";
    hz.addEventListener("focus", () => hz.select());
    hz.addEventListener("keydown", (event) => {
      if (event.key === "Escape") {
        hz.value = formatTarget(state.calibration.strings[n]);
      } else if (event.key === "Enter") {
        event.preventDefault();
        hz.blur();
      }
    });
    hz.addEventListener("change", () => {
      const cal = state.calibration;
      const value = hz.value.trim().replace(",", ".");
      const target = value ? Number(value) : midiToHz(cal.midis[n - 1], cal.referenceA4Hz);
      if (!Number.isFinite(target) || target < MIN_STRING_HZ || target > MAX_STRING_HZ) {
        hz.value = formatTarget(cal.strings[n]);
        cal.commandError = "Choose a note or enter a frequency from 20 to 1400 Hz.";
        renderCalibrationTunerReadouts();
        return;
      }
      const midi = Math.round(69 + 12 * Math.log2(target / cal.referenceA4Hz));
      setStringTarget(n, midi, value ? target : undefined);
      hz.value = formatTarget(cal.strings[n]);
    });
    const dot = document.createElement("span");
    dot.className = "cal-chip-custom-dot";
    dot.setAttribute("aria-hidden", "true");
    chip.append(label, note, hz, dot);
    return chip;
  }

  function getActiveTargetStringData() {
    const cal = state.calibration;
    const strNum = cal.isRunning ? cal.activeString : cal.inspectedString || cal.activeString;
    return cal.strings[strNum] || cal.strings[cal.stringCount] || Object.values(cal.strings)[0];
  }

  function setTunerFocus(large) {
    dom.workspaceViews.calibrate.classList.toggle("tuner-only", large);
    dom.tunerFocus.setAttribute("aria-pressed", String(large));
    dom.tunerFocus.querySelector("span").textContent = large ? "Exit large tuner" : "Expand";
    if (large) {
      dom.tunerFocus.focus({ preventScroll: true });
      dom.workspaceViews.calibrate.parentElement.scrollTop = 0;
    } else {
      renderHarmonicCanvas();
    }
  }

  function renderCalibrationTunerReadouts() {
    const cal = state.calibration;
    const target = getActiveTargetStringData();
    if (!target) return;

    const chromatic = state.nativeConnected && !cal.isRunning;
    // Keep the dial still as the mic gate opens and closes. Only calibration
    // state changes whether there is a spectrum worth showing.
    const showSpectrum = Object.values(cal.strings).some(s => s.calibrated || s.partials?.length);
    dom.workspaceViews.calibrate.classList.toggle("free-tuning", chromatic && !showSpectrum);
    dom.tunerFocus.hidden = !chromatic;
    if (!chromatic && dom.workspaceViews.calibrate.classList.contains("tuner-only")) setTunerFocus(false);
    const isFret12 = cal.phase === "fret12";
    const measuringNoise = cal.phase === "noise_floor";
    const hasPitch = cal.pitchValid && Number.isFinite(cal.detectedHz) && !measuringNoise;
    const noteName = midiToNoteName(target.midiNote + (isFret12 ? 12 : 0));
    const expectedHz = isFret12 ? target.targetHz * 2.0 : target.targetHz;
    const pitch = hasPitch ? 69 + 12 * Math.log2(cal.detectedHz / cal.referenceA4Hz) : null;
    const nearest = hasPitch ? midiToNoteName(Math.round(pitch)) : "—";
    // An unsent A4 edit can differ from the host's reference. Keep the note,
    // cents, needle and strobe on the same reference even between snapshots.
    if (chromatic && hasPitch) cal.centsOffset = (pitch - Math.round(pitch)) * 100;

    let stage;
    if (!state.nativeConnected) {
      stage = "PREVIEW · " + (isFret12 ? "FRET 12" : "OPEN STRING");
    } else if (chromatic) {
      stage = "CHROMATIC TUNER";
    } else if (measuringNoise) {
      stage = "MEASURING NOISE FLOOR";
    } else if (isFret12) {
      stage = "STEP 2/2 · FRETTED NOTES";
    } else {
      stage = cal.enableFret12Pass ? "STEP 1/2 · OPEN STRING CAPTURE" : "OPEN STRING CAPTURE";
    }
    dom.calStageEyebrow.classList.toggle("is-active", state.nativeConnected);
    dom.calStageEyebrow.textContent = stage;

    const title = chromatic ? nearest :
      measuringNoise ? "Ambient Noise Floor" :
      "String " + target.stringNumber + " · " + noteName + (isFret12 ? " (12th Fret)" : "");
    dom.calTargetTitle.parentElement.classList.toggle("is-chromatic", chromatic);
    if (dom.calTargetTitle.textContent !== title) dom.calTargetTitle.textContent = title;
    dom.calTargetHz.textContent = chromatic ? "A4 " + cal.referenceA4Hz.toFixed(1) + " Hz" :
      measuringNoise ? "HANDS OFF" : expectedHz.toFixed(2) + " Hz";
    dom.calMeasuredHz.hidden = !hasPitch && !chromatic;
    dom.calMeasuredHz.previousElementSibling.hidden = dom.calMeasuredHz.hidden;
    dom.calMeasuredHz.classList.toggle("is-live", hasPitch);
    if (hasPitch) {
      const source = !state.nativeConnected ? "Example · " : chromatic ? "LIVE " : "LIVE " + nearest + " · ";
      dom.calMeasuredHz.textContent = source + cal.detectedHz.toFixed(2) + " Hz";
    } else {
      const status = !hasInput() ? "No input" : cal.unclearPitch ? "No clear pitch" : "Listening";
      dom.calMeasuredHz.textContent = chromatic ? status : "";
    }

    // Cents Hero + Colorblind-Safe Tuning Direction Triad
    const cents = hasPitch ? cal.centsOffset : 0;
    const absCents = Math.abs(cents);
    const zone = !hasPitch
      ? "idle"
      : absCents <= 2.0
        ? "good"
        : absCents <= 15.0
          ? "warn"
          : "clip";

    if (dom.calCentsHero) {
      dom.calCentsHero.classList.remove("is-good", "is-warn", "is-clip");
      if (hasPitch) {
        dom.calCentsHero.textContent = formatCents(cents);
        dom.calCentsHero.setAttribute("aria-label", absCents.toFixed(1) + " cents " +
          (zone === "good" ? "in tune" : cents < 0 ? "flat" : "sharp"));
        dom.calCentsHero.classList.add("is-" + zone);
      } else {
        dom.calCentsHero.textContent = "\u2014";
        dom.calCentsHero.setAttribute("aria-label", "No pitch");
      }
    }

    if (dom.calDirFlat && dom.calDirLock && dom.calDirSharp) {
      dom.calDirFlat.classList.remove("is-warn-lit", "is-clip-lit");
      dom.calDirLock.classList.remove("is-good-lit");
      dom.calDirSharp.classList.remove("is-warn-lit", "is-clip-lit");

      if (hasPitch) {
        if (zone === "good") {
          dom.calDirLock.classList.add("is-good-lit");
        } else if (cents < 0) {
          dom.calDirFlat.classList.add(zone === "clip" ? "is-clip-lit" : "is-warn-lit");
        } else {
          dom.calDirSharp.classList.add(zone === "clip" ? "is-clip-lit" : "is-warn-lit");
        }
      }
    }

    // Guided Action Strip & Progress Bar
    if (dom.calCaptureProgress) {
      const pct = clamp((Number(cal.captureProgress) || 0) * 100, 0, 100);
      dom.calCaptureProgress.style.width = pct.toFixed(1) + "%";
      dom.calCaptureProgress.classList.toggle("is-good", zone === "good" || cal.phase === "complete");
    }

    const capturing = cal.isRunning && !measuringNoise;
    const offline = state.nativeConnected && !hasInput();
    const take = Math.min(cal.takesCaptured + 1, cal.takesRequired);
    let prompt;
    if (!state.nativeConnected) {
      prompt = capturing ? "Use Simulate pluck for string " + target.stringNumber + " (" + noteName + "), " +
        take + " of " + cal.takesRequired + (isFret12 ? " at fret 12." : " open.") :
        state.calibrated ? "Example complete." : "Preview only. Start calibration to try a sequence without audio.";
    } else if (offline) {
      if (state.deviceOpen && state.inputChannelActive && !state.analysisWorkerRunning) {
        prompt = state.hostMode === "daw" ? "Pitch analysis stopped. Restart audio in your DAW." :
          "Pitch analysis stopped. " + (cal.isRunning ? "Cancel calibration, then reopen Audio I/O." : "Reopen Audio I/O and check the device.");
      } else if (state.hostMode === "daw") {
        prompt = "Enable input monitoring on the guitar track and check its input channel.";
      } else if (cal.isRunning) {
        prompt = "Input lost. Reconnect the interface or cancel calibration to change Audio I/O.";
      } else {
        prompt = "Choose your guitar input and channel in Audio I/O.";
      }
    } else if (measuringNoise) {
      prompt = "Mute the strings and keep still while the noise floor is measured.";
    } else if (capturing) {
      const instruction = isFret12 ? "Fret string " + target.stringNumber + " at the 12th fret and pluck" :
        "Pluck string " + target.stringNumber + " (" + noteName + ") open";
      prompt = instruction + " · " + take + " of " + cal.takesRequired + ".";
      if (!cal.captureHint && !cal.rejectionReason) prompt += " Let it ring, then mute.";
    } else if (state.calibrated) {
      prompt = cal.activeProfileId ? "Pluck any string to tune. Your saved profile stays unchanged." :
        "Calibration complete. Save your profile or keep tuning freely.";
    } else if (cal.phase === "complete") {
      prompt = "Select an unmeasured string to finish calibration.";
    } else {
      prompt = cal.draft ? "Draft setup. Starting a capture replaces the current measurements. Saved profiles stay on disk." :
        "Pluck any string to tune. Your setup stays unchanged.";
    }
    if (dom.calPromptText.textContent !== prompt) dom.calPromptText.textContent = prompt;

    // The last rejection can outlive the condition that caused it. Prefer
    // the worker's current guidance as the player adjusts the input.
    const issue = cal.commandError || (offline ? "" : cal.captureHint || cal.rejectionReason);
    dom.calRejectionLine.hidden = !issue;
    dom.calRejectionLine.classList.toggle("is-clip", cal.rejectionIsClip || Boolean(cal.commandError));
    if (dom.calRejectionText.textContent !== issue) dom.calRejectionText.textContent = issue;

    dom.calDiscardBtn.hidden = !state.nativeConnected || !cal.draft || cal.isRunning;
    dom.calDiscardBtn.disabled = cal.busy;
    dom.calStartBtn.hidden = cal.isRunning;
    dom.calStartBtn.textContent = state.calibrated ? "Recalibrate All" : "Start Calibration";
    dom.calStartBtn.disabled = cal.busy || offline || state.audioIo.applying || Boolean(takeStudio?.active());
    dom.calSkipNoiseBtn.hidden = !measuringNoise;
    dom.calRetryStringBtn.hidden = !capturing;
    dom.calCancelBtn.hidden = !cal.isRunning;
    dom.calSkipNoiseBtn.disabled = dom.calRetryStringBtn.disabled = dom.calCancelBtn.disabled = cal.busy;
    dom.calPreviewPluckBtn.hidden = state.nativeConnected;
    dom.calPreviewPluckBtn.disabled = measuringNoise || previewSim.pluckActive;
  }

  function renderCalibrationRailAndFooter() {
    const cal = state.calibration;
    const list = dom.calStringRailList;
    if (list.childElementCount !== cal.stringCount) {
      list.replaceChildren(...getLowToHighStringNumbers().map((n) => {
        const row = dom.calRailRow.content.firstElementChild.cloneNode(true);
        row.dataset.string = n;
        row.querySelector(".cal-rail-num").textContent = n + " ·";
        row.addEventListener("click", () => selectCalibrationStringFromUi(n));
        return row;
      }));
    }

    let locked = 0;
    for (const row of list.children) {
      const n = Number(row.dataset.string);
      const data = cal.strings[n];
      const active = cal.isRunning && cal.phase !== "noise_floor" && cal.activeString === n;
      const fretted = cal.phase === "fret12";
      const name = midiToNoteName(data.midiNote);
      if (data.calibrated) locked++;
      row.classList.toggle("is-active", active);
      row.classList.toggle("is-locked", data.calibrated && !active);
      row.classList.toggle("is-selected", cal.inspectedString === n);
      row.disabled = cal.busy || cal.phase === "noise_floor" || (state.nativeConnected && !hasInput());
      row.title = (state.nativeConnected ? "Measure string " : "Simulate string ") + n + " (" + name + ")" + (fretted ? " at fret 12" : " open");
      row.querySelector(".cal-rail-note").textContent = name;
      row.querySelector(".cal-rail-glyph").textContent = active ? "◉" : data.calibrated ? "●" : "○";
      row.querySelector(".cal-rail-hz").textContent = active ? (fretted ? "Fret 12" : "Open") :
        (data.calibrated ? data.f0Hz : data.targetHz).toFixed(2) + " Hz";
      row.querySelector(".cal-rail-b").textContent = active ?
        "Take " + Math.min(cal.takesCaptured + 1, cal.takesRequired) + " of " + cal.takesRequired :
        "B " + formatScientificB(data.fletcherB);
      const status = active ? (state.nativeConnected ? "Active" : "Simulate") :
        data.calibrated ? (state.nativeConnected ? "Locked" : "Example") : "Ready";
      row.querySelector(".cal-rail-badge").textContent = status;
      if (active && (row.offsetTop < list.scrollTop || row.offsetTop + row.offsetHeight > list.scrollTop + list.clientHeight)) {
        list.scrollTop = row.offsetTop;
      }
    }
    dom.calLockCountBadge.textContent = cal.phase === "fret12" ? "FRET 12" : locked + " / " + cal.stringCount + (state.nativeConnected ? " LOCKED" : " EXAMPLE");
    dom.calLockCountBadge.classList.toggle("is-good", state.calibrated);
    dom.calNoiseFloorVal.textContent = Number.isFinite(cal.noiseFloorDb) ? cal.noiseFloorDb.toFixed(1) + " dBFS" : "— dBFS";
    dom.calMainsHumVal.textContent = cal.mainsHumHz > 0 ? Math.round(cal.mainsHumHz) + " Hz" : "—";
    if (document.activeElement !== dom.calInstrumentNameInput) dom.calInstrumentNameInput.value = cal.instrumentName;
    dom.calSavedProfileSelect.disabled = cal.busy || cal.isRunning || !cal.savedProfiles.length;
    dom.calSaveProfileBtn.disabled = cal.busy || !state.calibrated || !cal.instrumentName.trim();
    dom.calInstrumentNameInput.disabled = cal.busy;
    const updating = canReplaceProfile(cal);
    dom.calSaveProfileBtn.textContent = state.nativeConnected
      ? (updating ? "Update Guitar Profile" : "Save Guitar Profile")
      : (updating ? "Replace example" : "Save example");
    renderSavedProfilesDropdown();
  }

  function canReplaceProfile(cal) {
    return cal.savedProfiles.some((p) => p.id === cal.activeProfileId && p.name === cal.instrumentName.trim());
  }

  function profileLabel(profile) {
    let tuning = TUNING_PRESETS.find((p) => p.id === profile.presetId)?.name;
    // Native summaries carry the base preset ID even for modified tunings.
    if (tuning && !profile.midis) tuning = "Base " + tuning;
    if (profile.isCustom && Array.isArray(profile.midis)) {
      const { midis, manualHz } = profile;
      tuning = midis.map((m, i) => manualHz?.[i + 1] ? manualHz[i + 1] + " Hz" : NOTE_NAMES[m % 12])
        .reverse().join(" ");
    }
    return [profile.name, profile.pickupLabel, tuning || (profile.stringCount && profile.stringCount + "-Str")]
      .filter(Boolean).join(" · ");
  }

  function renderSavedProfilesDropdown() {
    const cal = state.calibration;
    const labels = cal.savedProfiles.map((p) => [p.id, profileLabel(p)]);
    const signature = JSON.stringify([state.nativeConnected, labels]);
    if (dom.calSavedProfileSelect.dataset.profiles === signature) {
      dom.calSavedProfileSelect.value = cal.savedProfiles.some((p) => p.id === cal.activeProfileId) ? cal.activeProfileId : "";
      return;
    }
    const select = dom.calSavedProfileSelect;
    select.dataset.profiles = signature;
    select.labels[0].textContent = state.nativeConnected ? "Saved profile" : "Saved example";
    const choose = state.nativeConnected ? "Select saved profile" : "Select saved example";
    const placeholder = new Option(labels.length ? choose : "Unsaved session", "");
    placeholder.disabled = true;
    select.replaceChildren(placeholder, ...labels.map(([id, name]) => new Option(name, id)));
    select.value = labels.some(([id]) => id === cal.activeProfileId) ? cal.activeProfileId : "";
  }

  function getTraceString() {
    const cal = state.calibration;
    return cal.strings[cal.traceString] || getActiveTargetStringData();
  }

  function renderHarmonicTelemetryHeader() {
    const target = getTraceString();
    if (!target) return;

    const noteName = midiToNoteName(target.midiNote);
    const inspect = !state.calibration.isRunning && Object.values(state.calibration.strings).some((s) => s.calibrated);
    dom.calTraceSelect.hidden = !inspect;
    dom.calTraceSelect.setAttribute("aria-label", state.nativeConnected ? "Inspect measured string" : "Inspect example string");
    dom.calTraceStringTag.hidden = inspect;
    if (inspect) {
      const labels = getLowToHighStringNumbers().map((n) => "STR " + n + " · " + midiToNoteName(state.calibration.midis[n - 1]));
      populateSelectOptions(dom.calTraceSelect, labels, state.calibration.stringCount - target.stringNumber, true);
    }
    if (dom.calTraceStringTag) {
      dom.calTraceStringTag.textContent = "STR " + target.stringNumber + " \u00B7 " + noteName;
    }
    if (dom.calReadoutB) {
      dom.calReadoutB.textContent = formatScientificB(target.fletcherB);
    }
    if (dom.calReadoutF0) {
      dom.calReadoutF0.textContent =
        typeof target.f0Hz === "number" && Number.isFinite(target.f0Hz)
          ? target.f0Hz.toFixed(2) + " Hz"
          : "\u2014";
    }
    if (dom.calReadoutTilt) {
      dom.calReadoutTilt.textContent =
        typeof target.spectralTiltDbPerOct === "number" && Number.isFinite(target.spectralTiltDbPerOct)
          ? target.spectralTiltDbPerOct.toFixed(1) + " dB/oct"
          : "\u2014";
    }
    if (dom.calReadoutXp) {
      dom.calReadoutXp.textContent =
        typeof target.pickupRatio === "number" && Number.isFinite(target.pickupRatio)
          ? target.pickupRatio.toFixed(2)
          : "\u2014";
    }
  }

  function renderAllCalibration() {
    renderCalibrationStatusDot();
    renderCalibrationConfigStrip();
    renderCalibrationTunerReadouts();
    renderCalibrationRailAndFooter();
    renderHarmonicTelemetryHeader();
    renderHarmonicCanvas();
    takeStudio?.refresh();
  }

  /* ------------------------------------------------------------------------
     HIGH-DPI CANVAS RENDERERS (60 FPS OPTICAL STROBE & HARMONIC SIGNATURE)
     ------------------------------------------------------------------------ */
  function resizeCanvasHiDpi(canvas) {
    if (!canvas) return null;
    const rect = canvas.getBoundingClientRect();
    const width = Math.max(1, Math.floor(rect.width));
    const height = Math.max(1, Math.floor(rect.height));
    const dpr = Math.min(window.devicePixelRatio || 1, 2.5);
    const targetW = Math.round(width * dpr);
    const targetH = Math.round(height * dpr);

    if (canvas.width !== targetW || canvas.height !== targetH) {
      canvas.width = targetW;
      canvas.height = targetH;
    }

    const ctx = canvas.getContext("2d");
    if (!ctx) return null;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    return { ctx, width, height };
  }

  function drawStrobeCanvas(dtSec) {
    const canvas = dom.calStrobeCanvas;
    if (!canvas || state.activeWorkspace !== "calibrate") return;
    const surface = resizeCanvasHiDpi(canvas);
    if (!surface) return;

    const { ctx, width, height } = surface;
    const cal = state.calibration;
    const hasPitch = cal.pitchValid && cal.phase !== "noise_floor";
    const cents = hasPitch ? clamp(Number(cal.centsOffset) || 0, -50.0, 50.0) : 0;
    const absCents = Math.abs(cents);
    const isLocked = hasPitch && absCents <= 2.0;

    // Advance phase smoothly proportional to cents offset; freezes rock-solid when locked
    if (hasPitch && !isLocked && !tunerAnim.reducedMotion && dtSec > 0) {
      // Non-linear perceptual velocity curve: clear gentle crawl near 2-5c, crisp sweep further out
      const sign = cents < 0 ? -1 : 1;
      const speedCyclesPerSec = sign * (0.28 + Math.min(absCents, 50) * 0.085);
      tunerAnim.strobePhase = (tunerAnim.strobePhase + speedCyclesPerSec * dtSec) % 1.0;
      if (tunerAnim.strobePhase < 0) tunerAnim.strobePhase += 1.0;
    }

    ctx.clearRect(0, 0, width, height);

    const activeColor = !hasPitch
      ? canvasTokens.strobeIdle
      : isLocked
        ? canvasTokens.good
        : absCents <= 15.0
          ? canvasTokens.warn
          : canvasTokens.clip;

    // Band 1 (Upper Fine Harmonic Strobe Vernier) + Band 2 (Lower Fundamental Strobe Bars)
    const upperY = 6;
    const upperH = Math.max(8, Math.floor((height - 15) * 0.42));
    const lowerY = upperY + upperH + 3;
    const lowerH = Math.max(10, height - lowerY - 6);

    const drawPhaseTrack = (y, h, periodPx, phaseMul, baseAlpha) => {
      const barW = periodPx * 0.48;
      const phaseOffset = ((tunerAnim.strobePhase * phaseMul) % 1.0 + 1.0) % 1.0;
      const startX = -periodPx + phaseOffset * periodPx;

      for (let x = startX; x < width + periodPx; x += periodPx) {
        const centerNorm = Math.abs((x + barW * 0.5) / width - 0.5) * 2.0;
        const focusGain = 1.0 - 0.25 * centerNorm * centerNorm;
        ctx.globalAlpha = clamp(baseAlpha * focusGain, 0.08, 1.0);
        ctx.fillStyle = activeColor;
        ctx.fillRect(Math.round(x), y, Math.max(2, Math.round(barW)), h);
      }
    };

    if (!hasPitch) {
      drawPhaseTrack(upperY, upperH, 24, 1.0, 0.45);
      drawPhaseTrack(lowerY, lowerH, 48, 1.0, 0.55);
    } else {
      drawPhaseTrack(upperY, upperH, 22, 2.0, isLocked ? 0.85 : 0.72);
      drawPhaseTrack(lowerY, lowerH, 44, 1.0, isLocked ? 0.96 : 0.86);
    }

    // Crisp horizontal separator groove between dual strobe tracks
    ctx.globalAlpha = 1.0;
    ctx.fillStyle = canvasTokens.bgRecessed;
    ctx.fillRect(0, upperY + upperH, width, 3);
  }

  function updateNeedleAndStrobeFrame(nowMs) {
    if (state.activeWorkspace !== "calibrate") {
      tunerAnim.rafId = 0;
      return;
    }

    const dt = tunerAnim.lastFrameMs ? clamp((nowMs - tunerAnim.lastFrameMs) / 1000.0, 0.001, 0.05) : 0.016;
    tunerAnim.lastFrameMs = nowMs;

    // Step browser preview pluck envelope if active
    if (previewSim.pluckActive && !state.nativeConnected) {
      stepPreviewPluckSimulation(nowMs);
    }

    const cal = state.calibration;

    // Expire stale pitch lock if the native backend stops reporting live signal.
    if (
      state.nativeConnected &&
      cal.pitchValid &&
      cal.lastPitchAt > 0 &&
      nowMs - cal.lastPitchAt > 1600
    ) {
      cal.pitchValid = false;
      renderCalibrationTunerReadouts();
    }

    const hasPitch = cal.pitchValid && cal.phase !== "noise_floor";
    const targetCents = hasPitch ? clamp(Number(cal.centsOffset) || 0, -50.0, 50.0) : 0.0;

    // Critically damped 2nd-order filter: zero overshoot, dead-stop studio hardware response
    if (tunerAnim.reducedMotion) {
      tunerAnim.needleCents = targetCents;
      tunerAnim.needleVel = 0;
    } else {
      const omega = 22.0;
      const error = tunerAnim.needleCents - targetCents;
      const initial = tunerAnim.needleVel + omega * error;
      const decay = Math.exp(-omega * dt);
      tunerAnim.needleVel = (tunerAnim.needleVel - omega * initial * dt) * decay;
      tunerAnim.needleCents = targetCents + (error + initial * dt) * decay;
    }

    if (dom.calNeedleCarriage) {
      const pct = ((tunerAnim.needleCents + 50.0) / 100.0) * 100.0;
      dom.calNeedleCarriage.style.left = pct.toFixed(2) + "%";

      const absLive = Math.abs(targetCents);
      dom.calNeedleCarriage.classList.toggle("is-live", hasPitch);
      dom.calNeedleCarriage.classList.toggle("is-good", hasPitch && absLive <= 2.0);
      dom.calNeedleCarriage.classList.toggle("is-warn", hasPitch && absLive > 2.0 && absLive <= 15.0);
      dom.calNeedleCarriage.classList.toggle("is-clip", hasPitch && absLive > 15.0);
    }

    drawStrobeCanvas(dt);

    // Once the needle has returned to center the idle canvas needs no frame loop.
    const settling = Math.abs(tunerAnim.needleCents) > 0.001 || Math.abs(tunerAnim.needleVel) > 0.01;
    tunerAnim.rafId = hasPitch || previewSim.pluckActive || settling
      ? window.requestAnimationFrame(updateNeedleAndStrobeFrame) : 0;
  }

  function ensureTunerAnimationLoop() {
    if (tunerAnim.rafId) return;
    tunerAnim.lastFrameMs = performance.now();
    tunerAnim.rafId = window.requestAnimationFrame(updateNeedleAndStrobeFrame);
  }

  function stopTunerAnimationLoop() {
    if (!tunerAnim.rafId) return;
    window.cancelAnimationFrame(tunerAnim.rafId);
    tunerAnim.rafId = 0;
  }

  function renderHarmonicCanvas() {
    const canvas = dom.calHarmonicCanvas;
    if (!canvas || state.activeWorkspace !== "calibrate") return;
    const surface = resizeCanvasHiDpi(canvas);
    if (!surface) return;

    const { ctx, width, height } = surface;
    const target = getTraceString();
    const maxHarmonics = 12;

    const padL = 42;
    const padR = 50;
    const padT = 18;
    const padB = 26;
    const plotW = Math.max(40, width - padL - padR);
    const plotH = Math.max(40, height - padT - padB);

    const dbMin = -48;
    const dbMax = 6;
    const dbToY = (db) => {
      const norm = clamp((db - dbMin) / (dbMax - dbMin), 0, 1);
      return padT + plotH * (1 - norm);
    };

    const harmonicX = (n) => padL + ((n - 0.5) / maxHarmonics) * plotW;

    ctx.clearRect(0, 0, width, height);

    // 1. Recessed 1px Hairline Amplitude Grid (Left Y-Axis: dB)
    const dbTicks = [0, -12, -24, -36, -48];
    ctx.font = "500 9.5px " + canvasTokens.fontMono;
    ctx.textBaseline = "middle";

    dbTicks.forEach((db) => {
      const y = Math.round(dbToY(db)) + 0.5;
      ctx.strokeStyle = db === 0 || db === -48 ? canvasTokens.gridMajor : canvasTokens.gridMinor;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(padL + plotW, y);
      ctx.stroke();

      ctx.fillStyle = canvasTokens.inkMuted;
      ctx.textAlign = "right";
      ctx.fillText((db === 0 ? "0" : String(db)) + "dB", padL - 7, y);
    });

    // 2. Ideal Pure-Integer Harmonic Reference Markers (f1 .. f12)
    for (let n = 1; n <= maxHarmonics; n++) {
      const x = Math.round(harmonicX(n)) + 0.5;
      ctx.save();
      ctx.strokeStyle = canvasTokens.gridMinor;
      ctx.setLineDash([2, 3]);
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, padT);
      ctx.lineTo(x, padT + plotH);
      ctx.stroke();
      ctx.restore();

      // Ideal integer harmonic bottom tick
      ctx.strokeStyle = canvasTokens.idealTick;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, padT + plotH);
      ctx.lineTo(x, padT + plotH + 4);
      ctx.stroke();

      ctx.fillStyle = canvasTokens.inkMuted;
      ctx.textAlign = "center";
      ctx.textBaseline = "top";
      ctx.fillText("f" + String(n), x, padT + plotH + 8);
    }

    const hasMeasuredPartials =
      target && Array.isArray(target.partials) && target.partials.length > 0;
    const hasB = target && typeof target.fletcherB === "number" && Number.isFinite(target.fletcherB) && target.fletcherB > 0;

    if (!hasMeasuredPartials && !hasB) return;

    // 3. Determine Right Y-Axis Dispersion Scale (cents stretch at f12)
    const bVal = hasB ? target.fletcherB : 0;
    const maxTheoreticalStretch = bVal > 0 ? 865.617 * bVal * maxHarmonics * maxHarmonics : 12;
    const maxStretchAxis = Math.max(16, Math.ceil(maxTheoreticalStretch / 8) * 8);
    const centsToY = (c) => {
      const norm = clamp(c / maxStretchAxis, 0, 1);
      return padT + plotH * (1 - norm);
    };

    // Right axis ticks (accent dispersion cents)
    const stretchTicks = [0, Math.round(maxStretchAxis * 0.5), maxStretchAxis];
    ctx.font = "500 9.5px " + canvasTokens.fontMono;
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    stretchTicks.forEach((cVal) => {
      const y = Math.round(centsToY(cVal)) + 0.5;
      ctx.fillStyle = cVal > 0 ? canvasTokens.accentPrimary : canvasTokens.inkMuted;
      ctx.fillText("+" + String(cVal) + "\u00A2", padL + plotW + 7, y);
    });

    // 4. Measured Harmonic Partial Stems (f1 .. f12) in Dry DI Blue (--telemetry-di)
    const partials = hasMeasuredPartials ? target.partials : [];
    const baseY = padT + plotH;

    partials.forEach((p) => {
      const n = Number(p.n || p.harmonic);
      if (!Number.isFinite(n) || n < 1 || n > maxHarmonics) return;

      const relDb = typeof p.amplitudeDb === "number" && Number.isFinite(p.amplitudeDb) ? p.amplitudeDb : -36;
      const stretchCents =
        typeof p.stretchCents === "number" && Number.isFinite(p.stretchCents)
          ? p.stretchCents
          : bVal > 0
            ? 865.617 * bVal * n * n
            : 0;
      const isNotch = Boolean(p.isNotch);

      const idealX = harmonicX(n);
      // Slight horizontal micro-offset visualising positive Fletcher inharmonicity stretch vs ideal guide
      const stretchPx = clamp((stretchCents / maxStretchAxis) * 9.0, -3.0, 9.5);
      const x = idealX + stretchPx;
      const y = dbToY(relDb);

      // Vertical luminous stem
      ctx.strokeStyle = isNotch ? canvasTokens.inkMuted : canvasTokens.di;
      ctx.lineWidth = isNotch ? 1.25 : 2.0;
      ctx.globalAlpha = isNotch ? 0.5 : 0.88;
      ctx.beginPath();
      ctx.moveTo(x, baseY);
      ctx.lineTo(x, y);
      ctx.stroke();

      // Stem head marker (hollow notch diamond vs bright partial cap)
      ctx.globalAlpha = 1.0;
      if (isNotch) {
        ctx.strokeStyle = canvasTokens.warn;
        ctx.lineWidth = 1.2;
        ctx.beginPath();
        ctx.moveTo(x - 3.5, y - 3);
        ctx.lineTo(x + 3.5, y - 3);
        ctx.lineTo(x, y + 3);
        ctx.closePath();
        ctx.stroke();
      } else {
        ctx.fillStyle = canvasTokens.diSoft;
        ctx.beginPath();
        ctx.arc(x, y, 2.7, 0, Math.PI * 2);
        ctx.fill();
      }
    });

    // 5. Smooth Fletcher Stiff-String Dispersion Curve in Primary Theme Accent (--accent-primary)
    if (bVal > 0) {
      const curveSteps = 60;
      ctx.save();
      ctx.beginPath();
      for (let i = 0; i <= curveSteps; i++) {
        const n = 1 + (i / curveSteps) * (maxHarmonics - 1);
        const x = harmonicX(n);
        const stretch = 865.617 * bVal * n * n;
        const y = centsToY(stretch);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }

      ctx.strokeStyle = canvasTokens.accentPrimary;
      ctx.lineWidth = 1.75;
      ctx.stroke();

      // Subtle translucent area fill under dispersion curve
      ctx.save();
      ctx.lineTo(harmonicX(maxHarmonics), baseY);
      ctx.lineTo(harmonicX(1), baseY);
      ctx.closePath();
      ctx.fillStyle = canvasTokens.accentWash;
      ctx.fill();
      ctx.restore();

      // End-point node & exact +cents@f12 callout
      const endX = harmonicX(maxHarmonics);
      const endStretch = 865.617 * bVal * maxHarmonics * maxHarmonics;
      const endY = centsToY(endStretch);
      ctx.fillStyle = canvasTokens.accentSoft;
      ctx.beginPath();
      ctx.arc(endX, endY, 3.0, 0, Math.PI * 2);
      ctx.fill();

      ctx.fillStyle = canvasTokens.accentSoft;
      ctx.font = "600 9.5px " + canvasTokens.fontMono;
      ctx.textAlign = "right";
      ctx.textBaseline = "bottom";
      ctx.fillText("+" + endStretch.toFixed(1) + "\u00A2 @ f12", endX - 6, Math.max(padT + 11, endY - 5));
      ctx.restore();
    }
  }

  /* ------------------------------------------------------------------------
     CALIBRATION CONFIGURATION & NATIVE SYNC
     ------------------------------------------------------------------------ */
  function buildCalibrationConfigPayload() {
    const cal = state.calibration;
    return {
      stringCount: cal.stringCount,
      presetId: cal.presetId,
      strings: cal.midis.map((midiNote, i) => ({
        stringNumber: i + 1, midiNote, targetHz: cal.strings[i + 1].targetHz
      })),
      referenceA4Hz: cal.referenceA4Hz,
      scaleLengthMm: cal.scaleLengthMm,
      pickupLabel: cal.pickupLabel,
      enableFret12Pass: cal.enableFret12Pass,
      plucksPerString: cal.takesRequired,
      instrumentName: cal.instrumentName.trim() || "Electric Guitar"
    };
  }

  // Native configure() clears every measurement. Keep edits local until the player
  // starts a new capture. Unchanged 30 Hz snapshots must never undo a draft.
  function resetMeasurements() {
    const cal = state.calibration;
    stopPreviewTimers();
    cal.draft = true;
    cal.activeProfileId = "";
    cal.phase = "idle";
    cal.commandError = cal.rejectionReason = "";
    cal.noiseFloorDb = cal.mainsHumHz = cal.traceString = null;
    cal.captureProgress = cal.takesCaptured = 0;
    cal.strings = {};
    cal.midis.forEach((midi, i) => {
      const data = createEmptyStringData(i + 1, midi, cal.referenceA4Hz);
      if ((i + 1) in cal.manualHz) data.targetHz = cal.manualHz[i + 1];
      cal.strings[i + 1] = data;
    });
    cal.isCustom = Object.keys(cal.manualHz).length > 0 ||
      cal.midis.some((midi, i) => midi !== getPresetById(cal.presetId).midis[i]);
    setSaveFeedback("", "");
    renderAllCalibration();
  }

  function applyPresetChoice(presetId) {
    const preset = getPresetById(presetId);
    const cal = state.calibration;
    cal.presetId = preset.id;
    cal.stringCount = preset.strings;
    cal.midis = preset.midis.slice();
    cal.manualHz = {};
    cal.activeString = cal.inspectedString = preset.strings;
    resetMeasurements();
    announce("Tuning preset selected. " + preset.name);
  }

  function setStringCount(count) {
    if (state.calibration.stringCount !== count) applyPresetChoice(count === 7 ? "b-standard-7" : "e-standard");
  }

  function setStringTarget(n, midi, hz) {
    const cal = state.calibration;
    if (cal.midis[n - 1] === midi && cal.manualHz[n] === hz) return;
    cal.midis[n - 1] = midi;
    if (hz === undefined) delete cal.manualHz[n];
    else cal.manualHz[n] = hz;
    cal.activeString = cal.inspectedString = n;
    resetMeasurements();
    announce("String " + n + " target " + midiToNoteName(midi) + ", " + formatTarget(cal.strings[n]) + " Hz");
  }

  function setReferenceA4Hz(hz) {
    const next = clamp(roundToStep(Number(hz), 0.1), A4_MIN_HZ, A4_MAX_HZ);
    const cal = state.calibration;
    if (!Number.isFinite(next) || cal.referenceA4Hz === Number(next.toFixed(1))) return;
    const { low, high } = noteRange(next);
    const outside = cal.midis.findIndex((m, i) => !(i + 1 in cal.manualHz) && (m < low || m > high));
    if (outside >= 0) {
      cal.commandError = "That A4 puts string " + (outside + 1) + " outside 20–1400 Hz. Change its target first.";
      renderCalibrationTunerReadouts();
      return;
    }
    cal.referenceA4Hz = Number(next.toFixed(1));
    for (const [n, hz] of Object.entries(cal.manualHz)) {
      cal.midis[n - 1] = Math.round(69 + 12 * Math.log2(hz / cal.referenceA4Hz));
    }
    resetMeasurements();
  }

  async function runCalibrationCommand(command, failure) {
    const cal = state.calibration;
    if (cal.busy) return false;
    cal.busy = true;
    cal.commandError = "";
    const focus = document.activeElement;
    renderAllCalibration();
    try {
      const result = await command();
      if (!result || result.ok === false) throw new Error(result?.error || failure);
      const snapshot = result.calibration || result;
      if (!snapshot.profile || !snapshot.phase) throw new Error(failure);
      if (result.profileId) snapshot.activeProfileId = result.profileId;
      if (result.savedProfiles) snapshot.savedProfiles = result.savedProfiles;
      applyCalibrationPayload(snapshot, true);
      return true;
    } catch (error) {
      cal.commandError = error.message || failure;
      return false;
    } finally {
      cal.busy = false;
      renderAllCalibration();
      if (state.activeWorkspace === "calibrate" && document.activeElement === document.body) {
        const next = focus.disabled || focus.hidden ? (cal.isRunning ? dom.calCancelBtn : dom.calStartBtn) : focus;
        next.focus({ preventScroll: true });
      }
    }
  }

  function selectCalibrationStringFromUi(n) {
    const cal = state.calibration;
    if (cal.busy || cal.phase === "noise_floor") return;
    setSaveFeedback("", "");
    if (bridge.isAvailable()) {
      runCalibrationCommand(async () => {
        if (cal.draft) await bridge.configureCalibration(buildCalibrationConfigPayload());
        return bridge.selectCalibrationString(n);
      }, "Could not select the string.");
      return;
    }
    stopPreviewTimers();
    cal.activeString = cal.inspectedString = n;
    cal.isRunning = true;
    if (cal.phase !== "fret12") cal.phase = "open_string";
    cal.strings[n].calibrated = cal.phase === "fret12";
    cal.captureProgress = cal.takesCaptured = 0;
    cal.activeProfileId = "";
    renderAllCalibration();
  }

  function startCalibrationSession() {
    const cal = state.calibration;
    if (cal.isRunning || dom.calStartBtn.disabled) return;
    setSaveFeedback("", "");
    if (bridge.isAvailable()) {
      runCalibrationCommand(async () => {
        await bridge.configureCalibration(buildCalibrationConfigPayload());
        return bridge.startCalibration();
      }, "Could not start calibration. Check the audio input.");
      return;
    }

    // Browser examples advance only when the player triggers a simulation.
    cal.activeString = cal.inspectedString = cal.stringCount;
    resetMeasurements();
    cal.isRunning = true;
    cal.phase = "open_string";
    renderAllCalibration();
  }

  function cancelCalibrationSession() {
    if (bridge.isAvailable()) {
      runCalibrationCommand(() => bridge.cancelCalibration(), "Could not stop calibration.");
      return;
    }
    const cal = state.calibration;
    stopPreviewTimers();
    cal.isRunning = false;
    cal.phase = "idle";
    cal.captureProgress = 0;
    renderAllCalibration();
  }

  function skipNoiseFloorStep() {
    runCalibrationCommand(() => bridge.skipNoiseFloor(), "Could not skip noise measurement.");
  }

  function retryActiveCalibrationString() {
    if (bridge.isAvailable()) {
      runCalibrationCommand(() => bridge.retryCalibrationString(), "Could not restart this string.");
    } else {
      selectCalibrationStringFromUi(state.calibration.activeString);
    }
  }

  function setSaveFeedback(msg, tone) {
    if (!dom.calSaveFeedback) return;
    dom.calSaveFeedback.textContent = msg || "";
    dom.calSaveFeedback.classList.remove("is-good", "is-clip");
    if (tone === "good") dom.calSaveFeedback.classList.add("is-good");
    if (tone === "clip") dom.calSaveFeedback.classList.add("is-clip");
  }

  function saveGuitarProfile() {
    const cal = state.calibration;
    const profileName = dom.calInstrumentNameInput.value.trim();
    if (!profileName || !state.calibrated || cal.busy) return;
    cal.instrumentName = profileName;
    if (bridge.isAvailable()) {
      runCalibrationCommand(() => bridge.saveCalibrationProfile(profileName), "Could not save this profile.")
        .then((ok) => setSaveFeedback(ok ? "Profile saved" : cal.commandError, ok ? "good" : "clip"));
      return;
    }

    // New examples need independent IDs even when name, tuning and pickup match.
    const id = canReplaceProfile(cal) ? cal.activeProfileId :
      (window.crypto.randomUUID?.() || window.crypto.getRandomValues(new Uint32Array(4)).join("-"));
    const snapshot = {
      id: id,
      name: profileName,
      stringCount: cal.stringCount,
      presetId: cal.presetId,
      isCustom: cal.isCustom,
      midis: cal.midis.slice(),
      manualHz: { ...cal.manualHz },
      referenceA4Hz: cal.referenceA4Hz,
      scaleLengthMm: cal.scaleLengthMm,
      pickupLabel: cal.pickupLabel,
      enableFret12Pass: cal.enableFret12Pass,
      noiseFloorDb: cal.noiseFloorDb,
      mainsHumHz: cal.mainsHumHz,
      strings: JSON.parse(JSON.stringify(cal.strings))
    };

    const existingIdx = cal.savedProfiles.findIndex((p) => p.id === id);
    if (existingIdx >= 0) {
      cal.savedProfiles[existingIdx] = snapshot;
    } else {
      cal.savedProfiles.unshift(snapshot);
    }
    cal.activeProfileId = id;
    const saved = persistPreviewProfiles();
    renderCalibrationRailAndFooter();
    setSaveFeedback(saved ? "Example saved in this browser." :
      "Storage unavailable. This example lasts until you reload.", saved ? "good" : "clip");
  }

  function loadGuitarProfile(profileId) {
    if (!profileId) return;
    const cal = state.calibration;
    setSaveFeedback("", "");

    if (bridge.isAvailable()) {
      runCalibrationCommand(() => bridge.loadCalibrationProfile(profileId), "Could not open this profile.")
        .then((ok) => setSaveFeedback(ok ? "Profile loaded" : cal.commandError, ok ? "good" : "clip"));
      return;
    }

    stopPreviewTimers();
    const found = cal.savedProfiles.find((p) => p.id === profileId);
    if (!found) return;
    cal.activeProfileId = found.id;
    cal.draft = false;
    cal.commandError = cal.rejectionReason = "";
    cal.instrumentName = found.name;
    cal.stringCount = found.stringCount || 6;
    cal.presetId = found.presetId || "e-standard";
    cal.isCustom = Boolean(found.isCustom);
    cal.manualHz = { ...found.manualHz };
    cal.traceString = null;
    cal.midis = Array.isArray(found.midis) ? found.midis.slice() : getPresetById(cal.presetId).midis.slice();
    cal.referenceA4Hz = found.referenceA4Hz || A4_DEFAULT_HZ;
    cal.scaleLengthMm = found.scaleLengthMm || 635.0;
    cal.pickupLabel = found.pickupLabel || "Neck";
    cal.enableFret12Pass = Boolean(found.enableFret12Pass);
    cal.noiseFloorDb = found.noiseFloorDb ?? null;
    cal.mainsHumHz = found.mainsHumHz ?? null;
    cal.strings = found.strings
      ? JSON.parse(JSON.stringify(found.strings))
      : buildInitialStringMap(getPresetById(cal.presetId), cal.referenceA4Hz);
    cal.isRunning = false;
    cal.phase = "idle";
    cal.inspectedString = cal.stringCount;
    cal.activeString = cal.stringCount;

    renderAllCalibration();
    setSaveFeedback("Example loaded · " + found.name, "good");
  }

  function updateSavedProfiles(profiles) {
    if (!Array.isArray(profiles)) return;
    const cal = state.calibration;
    cal.savedProfiles = profiles.filter((p) => p.profileId).map((p) => ({
      id: p.profileId, name: p.name, stringCount: p.stringCount, pickupLabel: p.pickupPositionLabel,
      presetId: p.tuningPresetId
    }));
    renderCalibrationRailAndFooter();
  }

  function refreshCalibrationProfilesList() {
    if (!bridge.isAvailable()) return;
    bridge.listCalibrationProfiles().then(updateSavedProfiles)
      .catch(() => setSaveFeedback("Could not list profiles.", "clip"));
  }

  function loadPreviewProfilesFromStorage() {
    try {
      const raw = window.localStorage.getItem(PREVIEW_PROFILES_KEY);
      if (!raw) return;
      const parsed = JSON.parse(raw);
      if (Array.isArray(parsed)) {
        state.calibration.savedProfiles = parsed;
      }
    } catch (_) {
      /* ignore storage errors */
    }
  }

  function persistPreviewProfiles() {
    try {
      window.localStorage.setItem(PREVIEW_PROFILES_KEY, JSON.stringify(state.calibration.savedProfiles));
      return true;
    } catch (_) {
      return false;
    }
  }

  /* ------------------------------------------------------------------------
     JUCE CALIBRATION SNAPSHOTS (standalone and DAW insert)
     ------------------------------------------------------------------------ */
  const phases = { idle: "idle", noise_floor: "noise_floor", open_pluck: "open_string",
    fret12_pluck: "fret12", completed: "complete" };
  let previousSnapshotKey = "";
  let previousPartialsKey = "";

  function readPartials(partials) {
    return (partials || []).filter((p) => p.n > 0 && Number.isFinite(p.amplitudeRelDb)).map((p) => ({
      n: p.n, amplitudeDb: p.amplitudeRelDb, stretchCents: p.centsStretch
    }));
  }

  function readProfile(profile) {
    const cal = state.calibration;
    const count = profile.stringCount;
    if ((count !== 6 && count !== 7) || !Array.isArray(profile.strings)) return false;
    const byNumber = new Map(profile.strings.map((s) => [s.stringIndex ?? s.stringNumber, s]));
    const strings = {};
    const midis = [];
    const manualHz = {};
    const a4 = profile.referenceA4Hz || A4_DEFAULT_HZ;
    for (let n = 1; n <= count; ++n) {
      const src = byNumber.get(n);
      if (!src || !Number.isInteger(src.midiNote)) return false;
      const data = createEmptyStringData(n, src.midiNote, a4);
      midis.push(src.midiNote);
      if (src.targetHz > 0 && Math.abs(1200 * Math.log2(src.targetHz / data.targetHz)) > 0.01) {
        data.targetHz = manualHz[n] = src.targetHz;
      }
      if (src.calibrated && src.f0Hz > 0) {
        data.calibrated = true;
        data.f0Hz = src.f0Hz;
        data.fletcherB = src.fletcherB0;
        data.fretScalingGamma = src.fretScalingGamma;
        data.spectralTiltDbPerOct = src.spectralTiltDbPerOct;
        data.pickupRatio = profile.estimatedPickupRatioXpL0;
        data.partials = readPartials(src.partials);
      }
      strings[n] = data;
    }
    const preset = TUNING_PRESETS.find((p) => p.strings === count && p.id === profile.tuningPresetId)
      || getPresetById(count === 7 ? "b-standard-7" : "e-standard");
    cal.stringCount = count;
    cal.presetId = preset.id;
    cal.strings = strings;
    cal.midis = midis;
    cal.manualHz = manualHz;
    cal.isCustom = Object.keys(manualHz).length > 0 || midis.some((m, i) => m !== preset.midis[i]);
    cal.referenceA4Hz = a4;
    cal.scaleLengthMm = profile.scaleLengthMm || 635;
    cal.pickupLabel = profile.pickupPositionLabel || "Bridge";
    if (!cal.nameEdited) cal.instrumentName = profile.instrumentName || "Electric Guitar";
    return true;
  }

  // A mic gate can alternate between room noise and silence many times a
  // second. Debounce just the idle readout, never notes or capture guidance.
  function updatePitchStatus(cal, liveTuner) {
    if (!liveTuner || !hasInput() || cal.isRunning || cal.pitchValid || cal.captureHint) {
      cal.unclearPitch = false;
      cal.pitchStatusSince = null;
      return;
    }
    const noisy = hasSignal(liveTuner.rmsDb);
    if (noisy === cal.unclearPitch) {
      cal.pitchStatusSince = null;
      return;
    }
    const now = performance.now();
    cal.pitchStatusSince ??= now;
    if (now - cal.pitchStatusSince >= (noisy ? 750 : 1500)) {
      cal.unclearPitch = noisy;
      cal.pitchStatusSince = null;
    }
  }

  function applyCalibrationPayload(snapshot, command = false) {
    if (!snapshot || typeof snapshot !== "object") return;
    const cal = state.calibration;
    const { profile, liveTuner, lastPartials, lastRejectionReason } = snapshot;
    const phase = phases[snapshot.phase];
    const key = JSON.stringify([profile, phase, snapshot.active, snapshot.activeStringNumber,
      snapshot.plucksCompletedForString, snapshot.plucksRequiredForString, lastRejectionReason,
      snapshot.enableFret12Pass ?? snapshot.includeFret12Pass, snapshot.plucksPerString, snapshot.activeProfileId,
      snapshot.lastPartialsStringNumber, lastPartials, snapshot.noiseFloorProgress === 1, snapshot.statusMessage]);
    // Tuner readings, capture hints and progress can change without a profile update.
    const changed = phase && profile && (key !== previousSnapshotKey || command);
    if (Array.isArray(snapshot.savedProfiles)) updateSavedProfiles(snapshot.savedProfiles);
    const refreshProfile = changed && (command || (!cal.busy && (!cal.draft || snapshot.active)));
    if (refreshProfile) {
      const previousString = cal.activeString;
      const previousPhase = cal.phase;
      const previousData = cal.strings[previousString];
      const wasRunning = cal.isRunning;
      const profileChanged = !wasRunning && !snapshot.active && key !== previousSnapshotKey;
      if (profileChanged || (command && !snapshot.active)) cal.nameEdited = false;
      if (!readProfile(profile)) return;
      previousSnapshotKey = key;
      cal.draft = false;
      cal.phase = phase;
      cal.isRunning = Boolean(snapshot.active);
      cal.activeString = cal.inspectedString = clamp(snapshot.activeStringNumber || cal.stringCount, 1, cal.stringCount);
      cal.takesCaptured = snapshot.plucksCompletedForString || 0;
      cal.takesRequired = snapshot.plucksRequiredForString || snapshot.plucksPerString || 2;
      const fret12 = snapshot.enableFret12Pass ?? snapshot.includeFret12Pass;
      if (typeof fret12 === "boolean") cal.enableFret12Pass = fret12;
      if (phase === "fret12") cal.enableFret12Pass = true;
      const measured = snapshot.noiseFloorProgress === 1;
      cal.noiseFloorDb = measured ? profile.noiseFloorDbfs : null;
      cal.mainsHumHz = measured ? profile.mainsHumHz : null;
      cal.rejectionIsClip = lastRejectionReason === "clipping";
      cal.rejectionReason = cal.isRunning && lastRejectionReason ?
        (snapshot.statusMessage || "Mute the other strings and try again.") : "";
      cal.activeProfileId = snapshot.activeProfileId ?? (profile.fullyCalibrated ? profile.profileId || "" : "");

      // The session advances activeStringNumber in the same frame that commits a
      // pluck. Keep the last trace labelled with the string that produced it.
      const partialsKey = JSON.stringify([snapshot.lastPartialsStringNumber, lastPartials]);
      if (profileChanged || phase === "noise_floor") {
        cal.traceString = null;
      }
      if (lastPartials?.length && (partialsKey !== previousPartialsKey || cal.takesCaptured > 0) &&
          (previousPhase === "open_string" || phase === "open_string")) {
        const n = snapshot.lastPartialsStringNumber || (wasRunning ? previousString : cal.activeString);
        const data = cal.strings[n];
        if (data) {
          if (!data.partials.length) data.partials = readPartials(lastPartials);
          cal.traceString = n;
        }
      }
      previousPartialsKey = partialsKey;
      if (phase === "fret12") cal.traceString = cal.activeString;
      if (wasRunning && !previousData?.calibrated && cal.strings[previousString]?.calibrated) {
        announce("String " + previousString + " " + midiToNoteName(cal.midis[previousString - 1]) + " locked.");
      }
    }
    const previousProgress = cal.captureProgress;
    const previousHint = cal.captureHint;
    const wasUnclear = cal.unclearPitch;
    const previousPitch = cal.detectedHz;
    const previousCents = cal.centsOffset;
    const wasValid = cal.pitchValid;
    if (!cal.draft && phase) {
      cal.captureProgress = phase === "noise_floor" ? snapshot.noiseFloorProgress :
        cal.isRunning ? snapshot.captureProgress : 0;
    }
    cal.captureHint = hasInput() && typeof snapshot.captureHint === "string"
      ? snapshot.captureHint.trim() : "";
    if (liveTuner) {
      const hz = liveTuner.frequencyHz;
      cal.pitchValid = Boolean(hasInput() && liveTuner.valid && Number.isFinite(hz) && hz > 0 && cal.phase !== "noise_floor");
      cal.detectedHz = cal.pitchValid ? hz : null;
      if (cal.pitchValid) {
        cal.lastPitchAt = performance.now();
        if (state.activeWorkspace === "calibrate") ensureTunerAnimationLoop();
        if (cal.isRunning) {
          const targetHz = getActiveTargetStringData().targetHz * (cal.phase === "fret12" ? 2 : 1);
          cal.centsOffset = Number.isFinite(liveTuner.centsOffset) ?
            liveTuner.centsOffset : 1200 * Math.log2(hz / targetHz);
        }
      }
    } else if (refreshProfile) {
      cal.pitchValid = false;
      cal.detectedHz = null;
    }
    takeStudio?.updatePitch();
    updatePitchStatus(cal, liveTuner);
    if (refreshProfile) {
      renderAllCalibration();
    } else if (cal.unclearPitch !== wasUnclear || cal.captureHint !== previousHint ||
        cal.captureProgress !== previousProgress || cal.detectedHz !== previousPitch ||
        cal.centsOffset !== previousCents || cal.pitchValid !== wasValid) {
      renderCalibrationTunerReadouts();
    }
  }

  /* ------------------------------------------------------------------------
     STANDALONE BROWSER PREVIEW PLUCK SIMULATOR (PREVIEW MODE ONLY)
     ------------------------------------------------------------------------ */
  function stopPreviewTimers() {
    previewSim.pluckActive = false;
    if (!state.nativeConnected) state.calibration.pitchValid = false;
  }

  function generatePreviewPartials(fletcherB, pickupRatio, tiltDbPerOct) {
    const partials = [];
    for (let n = 1; n <= 12; n++) {
      const stretchCents = 865.617 * fletcherB * n * n;
      // Pickup comb filter: |sin(n * pi * xp / L0)|
      const comb = Math.abs(Math.sin(n * Math.PI * pickupRatio));
      const combDb = 20 * Math.log10(Math.max(0.06, comb));
      const tiltDb = tiltDbPerOct * Math.log2(n);
      const isNotch = comb < 0.24 && n >= 2;
      const ampDb = clamp(tiltDb + combDb * 0.55 + (n === 1 ? 0 : 1.5), -44, 3);
      partials.push({
        n: n,
        amplitudeDb: Number(ampDb.toFixed(1)),
        stretchCents: Number(stretchCents.toFixed(2)),
        isNotch: isNotch
      });
    }
    return partials;
  }

  function triggerPreviewPluck() {
    if (state.nativeConnected || previewSim.pluckActive) return;
    const cal = state.calibration;
    if (cal.phase === "noise_floor") return;

    const strNum = cal.isRunning ? cal.activeString : cal.inspectedString || cal.activeString;
    cal.traceString = strNum;
    const target = cal.strings[strNum];
    if (!target) return;

    cal.rejectionReason = "";
    previewSim.pluckActive = true;
    previewSim.pluckStartMs = performance.now();
    previewSim.pluckDurationMs = 1280;
    previewSim.pluckStringNum = strNum;
    previewSim.pluckIsFret12 = cal.phase === "fret12";
    // Realistic pick transient starts slightly sharp/flat and settles into tight ±0.6c lock
    const initialDir = (strNum + cal.takesCaptured) % 2 === 0 ? 1 : -1;
    previewSim.pluckInitialCents = initialDir * (7.5 + ((strNum * 3) % 7));
    previewSim.pluckTargetCents = initialDir * (0.2 + ((strNum % 3) * 0.2));

    const pickupXp = PICKUP_XP_RATIOS[cal.pickupLabel] || 0.19;
    const scaleRatio = 635.0 / (cal.scaleLengthMm || 635.0);
    const baseB = (PREVIEW_STRING_BASE_B[strNum] || 9.0e-5) * scaleRatio * scaleRatio;
    const effectiveB = previewSim.pluckIsFret12 ? baseB * 4.02 : baseB;
    const tilt = PREVIEW_STRING_TILT[strNum] || -6.4;

    target.f0Hz = target.targetHz * Math.pow(2, previewSim.pluckTargetCents / 1200);
    target.fletcherB = baseB;
    target.spectralTiltDbPerOct = tilt;
    target.pickupRatio = pickupXp;
    target.partials = generatePreviewPartials(effectiveB, pickupXp, tilt);

    renderHarmonicTelemetryHeader();
    renderHarmonicCanvas();
    ensureTunerAnimationLoop();
  }

  function stepPreviewPluckSimulation(nowMs) {
    const cal = state.calibration;
    const elapsed = nowMs - previewSim.pluckStartMs;
    const t = clamp(elapsed / previewSim.pluckDurationMs, 0, 1);
    const target = cal.strings[previewSim.pluckStringNum];
    if (!target) {
      previewSim.pluckActive = false;
      return;
    }

    // Exponential transient pitch settling into lock
    const settle = Math.exp(-5.4 * t);
    const cents = previewSim.pluckTargetCents + (previewSim.pluckInitialCents - previewSim.pluckTargetCents) * settle;
    const expectedHz = previewSim.pluckIsFret12 ? target.targetHz * 2.0 : target.targetHz;

    cal.pitchValid = t < 0.96;
    cal.centsOffset = cents;
    cal.detectedHz = expectedHz * Math.pow(2, cents / 1200);

    if (t >= 1.0) {
      stopPreviewTimers();
      if (cal.isRunning) commitPreviewPluckTake();
    }
    renderCalibrationTunerReadouts();
  }

  function commitPreviewPluckTake() {
    const cal = state.calibration;
    const target = cal.strings[previewSim.pluckStringNum];
    if (!target) return;

    if (++cal.takesCaptured < cal.takesRequired) {
      renderAllCalibration();
      return;
    }
    cal.takesCaptured = 0;
    const fretted = cal.phase === "fret12";
    if (fretted) target.fret12Locked = true;
    else target.calibrated = true;
    const next = getLowToHighStringNumbers().find((n) =>
      fretted ? !cal.strings[n].fret12Locked : !cal.strings[n].calibrated);
    if (next) {
      cal.activeString = cal.inspectedString = next;
    } else if (!fretted && cal.enableFret12Pass) {
      cal.phase = "fret12";
      cal.activeString = cal.inspectedString = cal.stringCount;
    } else {
      cal.phase = "complete";
      cal.isRunning = false;
    }
    renderAllCalibration();
  }

  /* ------------------------------------------------------------------------
     STATE MUTATION, OPTIMISTIC TELEMETRY GUARD & NATIVE SYNCHRONIZATION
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
      bridge.setTheme(theme).catch(() => {});
    }
  }

  function flushInputTrimNative() {
    pendingTrimSendRaf = 0;
    if (bridge.isAvailable()) {
      optimisticUntil.inputTrimDb = performance.now() + OPTIMISTIC_HOLD_MS;
      bridge.setInputTrimDb(state.inputTrimDb).catch(() => {});
    }
  }

  function setInputTrimDb(db, pushToNative, immediate) {
    const next = clamp(roundToStep(Number(db), 0.1), TRIM_MIN_DB, TRIM_MAX_DB);
    const normalized = Math.abs(next) < 0.05 ? 0.0 : Number(next.toFixed(1));
    state.inputTrimDb = normalized;
    renderInputTrim();

    if (pushToNative) {
      optimisticUntil.inputTrimDb = performance.now() + OPTIMISTIC_HOLD_MS;
      if (bridge.isAvailable()) {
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
  }

  function setDcFilterEnabled(enabled, pushToNative) {
    state.dcFilterEnabled = Boolean(enabled);
    renderDcFilter();

    if (pushToNative) {
      optimisticUntil.dcFilterEnabled = performance.now() + OPTIMISTIC_HOLD_MS;
      if (bridge.isAvailable()) {
        bridge.setDcFilterEnabled(state.dcFilterEnabled).catch(() => {});
      }
    }
  }

  function setMonitorEnabled(enabled, pushToNative) {
    state.monitorEnabled = Boolean(enabled);
    renderHostAndRuntimeMode();
    renderTelemetry();

    if (pushToNative) {
      optimisticUntil.monitorEnabled = performance.now() + OPTIMISTIC_HOLD_MS;
      if (bridge.isAvailable()) {
        bridge.setMonitorEnabled(state.monitorEnabled).catch(() => {});
      }
    }
  }

  function clearClipLatch(pushToNative) {
    state.clipped = false;
    state.peakHoldDb = state.peakDb;
    renderTelemetry();

    if (pushToNative) {
      optimisticUntil.clipped = performance.now() + OPTIMISTIC_HOLD_MS;
      if (bridge.isAvailable()) {
        bridge.clearClip().catch(() => {});
      }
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
    const now = performance.now();

    if (VALID_THEMES.has(payload.theme)) {
      setTheme(payload.theme, false);
    }

    if (!isDraggingTrim && now >= optimisticUntil.inputTrimDb) {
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

    if (now >= optimisticUntil.dcFilterEnabled) {
      const dcCandidate =
        payload.dcFilterEnabled !== undefined
          ? payload.dcFilterEnabled
          : payload.dcHpfEnabled !== undefined
            ? payload.dcHpfEnabled
            : undefined;
      if (typeof dcCandidate === "boolean") {
        setDcFilterEnabled(dcCandidate, false);
      }
    }

    if (now >= optimisticUntil.monitorEnabled && typeof payload.monitorEnabled === "boolean") {
      state.monitorEnabled = payload.monitorEnabled;
    }

    if (typeof payload.deviceName === "string") state.deviceName = (payload.inputDeviceName || payload.deviceName).trim();
    if (typeof payload.deviceType === "string") state.deviceType = payload.deviceType.trim();
    if (typeof payload.deviceOpen === "boolean") state.deviceOpen = payload.deviceOpen;
    if (typeof payload.inputChannelActive === "boolean") state.inputChannelActive = payload.inputChannelActive;
    if (typeof payload.analysisWorkerRunning === "boolean") state.analysisWorkerRunning = payload.analysisWorkerRunning;
    if (typeof payload.audioError === "string") state.audioError = payload.audioError.trim();

    if (typeof payload.sampleRate === "number" && Number.isFinite(payload.sampleRate) && payload.sampleRate > 0) {
      state.sampleRate = payload.sampleRate;
    }
    if (typeof payload.bufferSize === "number" && Number.isFinite(payload.bufferSize) && payload.bufferSize > 0) {
      state.bufferSize = payload.bufferSize;
    }
    if (typeof payload.latencyMs === "number" && Number.isFinite(payload.latencyMs) && payload.latencyMs >= 0) {
      state.latencyMs = payload.latencyMs;
    } else if (payload.sampleRate !== undefined || payload.bufferSize !== undefined) {
      state.latencyMs = null;
    }

    // The standalone host's legacy channelLabel invents an impedance when
    // the driver supplies no name. Use its raw channel fields when available.
    if (!state.deviceOpen) {
      state.channelLabel = "";
    } else if (typeof payload.inputChannelName === "string" && Number.isInteger(payload.inputChannelIndex)) {
      state.channelLabel = ["CH " + (payload.inputChannelIndex + 1), payload.inputChannelName.trim()]
        .filter(Boolean).join(" · ");
    } else if (typeof payload.channelLabel === "string") {
      state.channelLabel = payload.channelLabel.trim();
    }

    if (!previousSnapshotKey && !state.calibration.draft && typeof payload.calibrated === "boolean") {
      state.calibrated = payload.calibrated;
      if (dom.calStatusDot) {
        dom.calStatusDot.classList.toggle("is-calibrated", state.calibrated);
      }
    }

    if (payload.calibration && typeof payload.calibration === "object") {
      applyCalibrationPayload(payload.calibration);
    }
    if (payload.take) takeStudio?.update(payload.take);

    const parsedMode = parseHostMode(payload);
    if (parsedMode) {
      state.hostMode = parsedMode;
    } else if (state.nativeConnected && state.hostMode === "preview") {
      state.hostMode = "standalone";
    }

    renderHostAndRuntimeMode();
    renderTelemetry();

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
    const now = performance.now();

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

    // Hold clip reset optimistically so in-flight 60 Hz packets never re-flash red
    if (now >= optimisticUntil.clipped) {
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

    // Reconcile control mirrors pushed in 60 Hz telemetry packets (guarded against snap-back)
    if (
      !isDraggingTrim &&
      now >= optimisticUntil.inputTrimDb &&
      typeof payload.inputTrimDb === "number" &&
      Number.isFinite(payload.inputTrimDb)
    ) {
      const incomingTrim = Number(clamp(payload.inputTrimDb, TRIM_MIN_DB, TRIM_MAX_DB).toFixed(1));
      if (Math.abs(incomingTrim - state.inputTrimDb) >= 0.05) {
        state.inputTrimDb = incomingTrim;
        renderInputTrim();
      }
    }

    if (
      now >= optimisticUntil.dcFilterEnabled &&
      typeof payload.dcFilterEnabled === "boolean" &&
      payload.dcFilterEnabled !== state.dcFilterEnabled
    ) {
      state.dcFilterEnabled = payload.dcFilterEnabled;
      renderDcFilter();
    }

    let ioChanged = false;
    for (const field of ["inputChannelActive", "analysisWorkerRunning"]) {
      if (typeof payload[field] === "boolean" && payload[field] !== state[field]) {
        state[field] = payload[field];
        ioChanged = true;
      }
    }
    if (
      now >= optimisticUntil.monitorEnabled &&
      typeof payload.monitorEnabled === "boolean" &&
      payload.monitorEnabled !== state.monitorEnabled
    ) {
      state.monitorEnabled = payload.monitorEnabled;
      ioChanged = true;
    }
    if (typeof payload.deviceOpen === "boolean" && payload.deviceOpen !== state.deviceOpen) {
      state.deviceOpen = payload.deviceOpen;
      if (!state.deviceOpen) state.channelLabel = "";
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
    if (ioChanged) renderHostAndRuntimeMode();

    renderTelemetry();
  }

  /* ------------------------------------------------------------------------
     STANDALONE DRY TAKE & TIMED TABLATURE
     ------------------------------------------------------------------------ */
  function takeTime(seconds) {
    const ticks = Math.round(Math.max(0, seconds) * 100);
    const two = n => String(n).padStart(2, "0");
    return two(Math.floor(ticks / 6000)) + ":" + two(Math.floor(ticks / 100) % 60) + "." + two(ticks % 100);
  }

  function createTakeStudio(initial, capabilities) {
    const byId = id => document.getElementById(id);
    const transport = byId("takeTransport");
    const stringSelect = byId("takeSingleString");
    const seek = byId("takeSeek");
    const scroll = byId("scoreScroll");
    const track = byId("scoreTrack");
    const staff = byId("scoreNotes");
    const alternatives = byId("tabAlternatives");
    const fretField = byId("tabFret");
    const durationField = byId("tabDuration");
    const durationMark = document.createElement("span");
    durationMark.className = "note-span";
    durationMark.setAttribute("aria-hidden", "true");
    const confirm = byId("takeConfirm");
    const textDialog = byId("tabTextDialog");
    const pdfDialog = byId("pdfDialog");
    const shortcutDialog = byId("shortcutDialog");
    const replay = byId("takeReplay");
    const noteButtons = new Map();
    const links = new Map();
    const nextOnString = new Map();
    let gaps = [];
    const sounding = new Set();
    const gutter = byId("timelineGutter");
    const ruler = byId("scoreRuler");
    const rangeBox = byId("clipRange");
    const maxSeconds = initial.maxDurationSec || 300;
    const envelope = byId("takeEnvelope");
    let liveBinCount = -1;
    // Show individual 50 ms attacks while tracking. Advance in overlapping
    // windows so a long take never compresses the first riff into a few pixels.
    const captureSpan = Math.min(50, maxSeconds);
    let captureStart = 0;
    const inset = 18; // Keep the first and last fret clear of the viewport edges.
    let timelineWidth = 0;
    let viewWidth = 0;
    let zoom = 1;
    let firstScoreView = true;
    let follow = true;
    let selection = null;
    let drag = null;
    let moving = false;
    let destination = 0;
    let scrollPosition = 0;
    let rulerStep = 0;
    let rulerWindow = "";
    const supportsClips = () => Array.isArray(take.splits);
    const secondsAt = clientX => clamp((clientX - track.getBoundingClientRect().left) /
      timelineWidth, 0, 1) * take.durationSec;
    const cursor = () => scrubbing ? Number(seek.value) : take.positionSec;
    let take = initial;
    let nextString = 0;
    let notes = [];
    let strings = [];
    let selected = null;
    let scrubbing = false;
    let fault = "";
    const requests = [];
    const playback = window.ChoralimPlayback?.({ command, cursor, takeTime, announce });
    const rendering = () => take.phase === "ready" && !!take.playback?.rendering;
    let renderPoll = 0;
    const layouts = window.ChoralimWorkspaces?.();
    const view = layouts && window.ChoralimPerformance(byId("performancePanel"), !!capabilities?.tracking);
    const invokeMedia = request => bridge.invoke("mediaCommand", request);
    const webCamera = capabilities?.webCamera && window.ChoralimWebCamera(invokeMedia);
    const media = view && capabilities && window.ChoralimMedia({
      invoke: webCamera ? webCamera.invoke : invokeMedia,
      update, announce, layouts, view, refresh, newCameraTake,
      capabilities: webCamera ? { ...capabilities, camera: !!(navigator.mediaDevices?.getUserMedia && window.MediaRecorder) } : capabilities
    });
    if (webCamera) window.addEventListener("pagehide", webCamera.dispose, { once: true });
    function updatePitch() {
      const cal = state.calibration;
      view?.update(take, cal.pitchValid ? cal.detectedHz : null, cal.referenceA4Hz);
    }
    if (view) {
      view.layout("hidden");
      window.addEventListener("choralim-layout", event => {
        view.layout(event.detail);
        updatePitch();
        window.requestAnimationFrame(() => layoutTimeline());
      });
    }
    const projectButtons = [byId("recordProject"), byId("tabProject")];
    const saveAllButtons = [byId("recordSaveAll"), byId("tabSaveAll")];
    const canSaveAll = () => ready() && take.canSaveAll === true && take.takes?.length > 1;
    const openButtons = [byId("recordOpenProject"), byId("tabOpenProject")];
    const closeButtons = [byId("takeClear"), byId("tabCloseProject")];
    let closeAfterSave = false;
    let projectAction = "";
    let projectError = "";
    let projectFocus = null;
    let exporting = false;
    let exportMessage = "";
    let scoreKey = "";
    let digitTimer = 0;
    let copyTimer = 0;
    const active = () => !!projectAction || take.phase === "recording" || take.playing || rendering();
    const ready = () => take.phase === "ready";
    const dead = note => note.technique === "x";
    const uncertain = note => !dead(note) && !note.edited && note.confidence < 0.85;
    const pitch = note => strings[note.stringNumber - 1].midiNote + note.fret;
    const tempo = () => take.bpm ?? 120;
    const meter = () => take.beatsPerBar ?? 4;
    const beat = () => 60 / tempo();
    const grid = () => Number(byId("tabGrid").value);
    const stepSeconds = () => beat() * 4 / (grid() || 16);
    const techniqueButtons = [...byId("techniques").querySelectorAll("button")];
    const techniqueName = n => n.technique === "b" && Number.isFinite(n.bendSemitones) && n.bendSemitones > 0
      ? "Bend up " + n.bendSemitones + (n.bendSemitones === 1 ? " semitone" : " semitones")
      : techniqueButtons.find(b => b.dataset.technique === n.technique)?.getAttribute("aria-label");
    const position = note => "String " + note.stringNumber + ", fret " + note.fret;
    const percent = seconds => clamp(seconds / (take.durationSec || 1), 0, 1) * 100 + "%";
    const label = note => (uncertain(note) ? "Uncertain voicing. " : "") +
      (dead(note) ? "Dead note, string " + note.stringNumber : midiToNoteName(pitch(note)) + ", " + position(note)) +
      " at " + takeTime(note.onsetSec) + (note.technique && !dead(note) ? ", " + techniqueName(note) : "") +
      (note.finger && !dead(note) ? ", " + ["", "index", "middle", "ring", "little"][note.finger] + " finger" : "");
    const neck = window.ChoralimFretboard(byId("tabFretboard"), {
      preview: previewPosition, commit: edit, pitchName: midiToNoteName
    });
    const map = window.ChoralimTabMap(byId("tabMap"), {
      seek: seekTo,
      saveSection: (bar, name) => command("section", { bar, name }),
      seekBar: seconds => {
        // A bar jump sets up the next edit at the destination. Keep the
        // playback cursor on the downbeat even if the first note is later.
        const note = notes.find(n => n.onsetSec >= seconds && n.onsetSec < seconds + beat() * meter());
        if (note && !selection) selectNote(note, true);
        seekTo(seconds);
      },
      frame: (seconds, span) => {
        layoutTimeline(take.durationSec / span);
        panTo(seconds / take.durationSec * timelineWidth);
        if (take.playing && follow && !inView(cursor())) setFollow(false);
      },
      pan: seconds => {
        if (take.playing) setFollow(false);
        panTo(seconds / take.durationSec * timelineWidth);
      }
    });

    function trackMap() {
      if (!ready() || !timelineWidth || byId("tabMap").hidden) return;
      map.track({ positionSec: cursor(), selectedId: selected?.id,
        startSec: take.durationSec * scrollPosition / timelineWidth,
        endSec: take.durationSec * (scrollPosition + viewWidth) / timelineWidth });
    }

    function drawMap() {
      if (!ready()) return;
      const preset = TUNING_PRESETS.find(p => p.strings === strings.length &&
        p.midis.every((m, i) => m === strings[i].midiNote));
      map.update({ notes, strings, sections: take.sections, durationSec: take.durationSec, bpm: tempo(),
        beatsPerBar: meter(), grid: grid(), tuning: preset?.name || "Custom tuning" });
      trackMap();
    }

    byId("takeInput").hidden = byId("takeSource").hidden = false;
    byId("recordUnavailable").hidden = true;
    byId("tabRecord").hidden = transport.hidden = false;
    byId("tabTitle").textContent = "Tablature";

    const takePickers = [byId("recordTakePicker"), byId("tabTakePicker")];
    let pickerKey = "";
    function refreshPickers(empty, busy) {
      const show = Array.isArray(take.takes) && take.takes.length > 0;
      const key = JSON.stringify([take.takes, take.takeId, take.canAddTake]);
      for (const picker of takePickers) {
        picker.hidden = !show;
        if (!show) continue;
        picker.disabled = busy || !!projectAction || exporting || (!ready() && !empty);
        if (key !== pickerKey) {
          const rows = [...take.takes].sort((a, b) => a.id - b.id);
          const options = rows.map(t => {
            const name = t.name ? t.name.replace(/\.choralim$/i, "") : "";
            const time = takeTime(t.durationSec).split(".")[0];
            return new Option((t.dirty ? "* " : "") + "Take " + t.id + (name ? " · " + name : "") + " · " + time, String(t.id));
          });
          const add = new Option(empty ? "New take" : take.canAddTake ? "+ New take" : "Close a take to add another", "0");
          add.disabled = !empty && !take.canAddTake;
          picker.replaceChildren(...options, add);
        }
        picker.value = String(take.takeId);
        picker.title = (picker.selectedOptions[0]?.textContent || "") + " · * Unsaved changes";
      }
      pickerKey = key;
      return show;
    }
    for (const picker of takePickers) {
      picker.addEventListener("change", () => {
        const takeId = Number(picker.value);
        picker.value = String(take.takeId);
        if (picker.disabled || takeId === take.takeId || drag || requests.some(r => r.action === "selectTake")) return;
        if (digitTimer && selected) edit({ stringNumber: selected.stringNumber, fret: Number(fretField.value) });
        command("selectTake", { takeId });
      });
    }

    async function newCameraTake() {
      if (!ready() || !take.canAddTake || take.playing || projectAction || exporting || drag || requests.length)
        return false;
      if (digitTimer && selected) {
        await edit({ stringNumber: selected.stringNumber, fret: Number(fretField.value) });
        if (fault || take.error || !ready() || !take.canAddTake) return false;
      }
      await command("selectTake", { takeId: 0 });
      return !fault && !take.error && take.phase === "empty" && take.takeId === 0;
    }

    function projectControls(empty, busy) {
      const showingTakes = refreshPickers(empty, busy);
      const visible = ready() || empty;
      const saving = projectAction === "save";
      const name = take.projectName || "Untitled";
      const dirty = take.projectDirty ?? !take.projectName;
      for (const button of openButtons) {
        button.hidden = !ready();
        button.disabled = !!projectAction || exporting || busy;
        button.title = "Open a project or session and keep this take (Ctrl / Cmd + O)";
        button.setAttribute("aria-keyshortcuts", "Control+O Meta+O");
        button.textContent = projectAction === "open" ? "Opening…" : "Open project";
      }
      for (const button of saveAllButtons) {
        button.hidden = !ready() || !showingTakes || take.takes.length < 2 || typeof take.canSaveAll !== "boolean";
        button.disabled = !canSaveAll() || !!projectAction || exporting;
        button.title = take.canSaveAll ? "Save all open takes together in a .choralimset file (Ctrl / Cmd + Shift + S)" :
          "These takes exceed the 512 MiB audio limit. Save each project separately.";
        button.textContent = projectAction === "saveAll" ? "Saving takes…" : "Save all takes";
      }
      for (const button of closeButtons) {
        button.hidden = !ready() && take.phase !== "error";
        button.disabled = !!projectAction || exporting;
        button.title = "Close only the current take";
      }
      for (const button of projectButtons) {
        button.hidden = !visible;
        button.disabled = !!projectAction || exporting || (empty && busy);
        const text = saving ? "Saving…" : !empty ? "Save project" : projectAction ? "Opening…" : "Open project";
        if (button.textContent !== text) button.textContent = text;
        const key = empty ? "O" : "S";
        const mac = /Mac|iPad|iPhone/.test(navigator.platform);
        button.setAttribute("aria-keyshortcuts", (mac ? "Meta+" : "Control+") + key);
        button.title = (empty ? "Open a .choralim project or .choralimset file" : "Save only this take’s audio and tab") +
          (mac ? " (Cmd+" : " (Ctrl+") + key + ")";
      }
      for (const label of [byId("recordProjectName"), byId("tabProjectName")]) {
        label.hidden = !ready() || showingTakes;
        if (label.textContent !== name) label.textContent = name;
        label.classList.toggle("unsaved", dirty);
        label.title = name + (dirty ? " · Unsaved changes" : " · Saved");
        label.setAttribute("aria-label", label.title);
      }
      byId("projectHint").textContent = empty && showingTakes ? "Select a take above to save it. An asterisk marks unsaved changes." :
        empty ? "Open a project or a set of takes to continue editing." :
        canSaveAll() ? "Save all takes together or save this project separately. An asterisk marks unsaved changes." :
        ready() && take.canSaveAll === false && take.takes?.length > 1 ? "Over 512 MiB of audio. Save each take separately." :
        ready() && take.takes?.length > 1 ? "Save each take separately. An asterisk marks unsaved changes." :
        ready() ? dirty ? "Save the edited audio and tab together. Undo history stays in this session." :
          "Project saved. Reopen the file to continue editing." :
        take.phase === "error" ? "Save the WAV before discarding this take." : "";
      byId("tabProjectError").hidden = !empty || !projectError;
      byId("tabProjectError").textContent = projectError;
      const clean = ready() && !dirty;
      const canSave = ready() && dirty;
      byId("saveAndClose").hidden = !canSave;
      byId("discardTitle").textContent = canSave ? "Save before closing?" : "Close project?";
      const title = take.projectName || (take.takeId ? "Take " + take.takeId : "This take");
      byId("discardText").textContent = title + " — " + (clean ? "Your saved file will stay on disk. Undo history will be cleared." :
        take.projectName ? "Changes since your last save will be lost. Your saved file will stay on disk." :
          "Closing without saving will discard the recording and tab edits.");
      byId("discardTake").textContent = clean ? "Close project" : "Discard changes";
    }

    function lockProject(action) {
      if (action) projectFocus = document.activeElement;
      else closeAfterSave = false;
      projectAction = action;
      for (const view of [dom.workspaceViews.record, dom.workspaceViews.tablature]) {
        view.inert = !!action;
        view.setAttribute("aria-busy", String(!!action));
      }
      refresh();
      renderCalibrationTunerReadouts();
      if (!action && projectFocus) {
        if (projectFocus.isConnected && !projectFocus.closest("[hidden]")) projectFocus.focus({ preventScroll: true });
        projectFocus = null;
      }
    }

    async function chooseProject() {
      const opening = projectAction === "open";
      const savingAll = projectAction === "saveAll";
      let closeSaved = false;
      try {
        if (opening ? !ready() && take.phase !== "empty" : !ready()) return;
        if (savingAll && !canSaveAll()) throw new Error("Save each take separately.");
        const previousId = take.takeId;
        const result = await bridge.invoke("projectFile", { action: projectAction });
        if (result?.cancelled) return;
        if (!result?.ok || ((opening || savingAll) && result.take?.phase !== "ready")) {
          throw new Error(result?.error || (opening ? "Could not open the project." : "Could not save the project."));
        }
        // A set's filename never replaces an individual take's name.
        if (savingAll || (opening && /\.choralimset$/i.test(result.name))) update(result.take, true);
        else update({ projectName: result.name, projectDirty: false, ...result.take }, true);
        closeSaved = !opening && closeAfterSave && previousId === take.takeId && !take.projectDirty;
        if (opening) {
          setWorkspace("tablature");
          projectFocus = staff.querySelector('[aria-pressed="true"]') || track;
        }
        announce((opening ? "Opened " : "Saved ") + result.name);
      } catch (error) {
        projectError = error.message;
        if (!["tablature", "record"].includes(state.activeWorkspace)) setWorkspace("record");
      } finally {
        lockProject("");
      }
      if (closeSaved) command("clear");
    }

    function requestProject(action, andClose = false) {
      if (projectAction || exporting || drag || projectButtons[0].disabled ||
          requests.some(r => r.action === "selectTake" || r.action === "clear")) return;
      if (action === "open") {
        if (take.phase !== "empty" && (!ready() || openButtons[0].disabled)) return;
        if (ready() && take.canAddTake === false) {
          projectError = "Save and close a take before opening another project.";
          refresh();
          return;
        }
      } else if (!ready() || (action === "saveAll" && !canSaveAll())) return;
      // Commit a pending fret or tempo before taking the snapshot.
      if (document.activeElement === fretField || document.activeElement === byId("takeBpm")) document.activeElement.blur();
      if (digitTimer && selected) edit({ stringNumber: selected.stringNumber, fret: Number(fretField.value) });
      projectError = "";
      closeAfterSave = andClose;
      lockProject(action);
      if (!requests.length) chooseProject();
    }
    for (const button of projectButtons) {
      button.addEventListener("click", () => requestProject(ready() ? "save" : "open"));
    }
    for (const button of openButtons) button.addEventListener("click", () => requestProject("open"));
    for (const button of saveAllButtons) button.addEventListener("click", () => requestProject("saveAll"));

    // Serialize fast key sequences. A seek issued by selecting a note must
    // not swallow the first fret edit while the host is answering.
    async function command(action, fields = {}, playAfterSeek = false) {
      if (projectAction) return;
      if (!["get", "seek", "play", "pause"].includes(action)) projectError = "";
      if (requests.some(r => r.action === "selectTake")) return;
      if (Number.isInteger(take.takeId) && action !== "get") fields = { ...fields, expectedTakeId: take.takeId };
      const request = { action, fields, playAfterSeek };
      if ((action === "seek" || action === "playback") && requests.length > 1 && requests.at(-1).action === action) {
        requests[requests.length - 1] = request;
        return;
      }
      requests.push(request);
      if (action === "tabPlugin") renderPlayback();
      if (requests.length > 1) return;
      while (requests.length) {
        try {
          const current = requests[0];
          const result = await bridge.invoke("takeCommand", { action: current.action, ...current.fields });
          if (!result?.phase) throw new Error("Missing take state");
          fault = "";
          const completed = requests[0].action;
          if (!result.error && ["cut", "trim", "deleteRange", "move", "paste", "undo", "redo"].includes(completed)) {
            selection = null;
            moving = false;
          }
          if (completed === "insert" && !result.error && result.insertedId) {
            // Select by ID even if the event stream published the insertion first.
            selected = { id: result.insertedId };
            scoreKey = "";
          }
          current.answered = true;
          update(result, true);
          if (completed === "selectTake" && !result.error && !result.takeId) setWorkspace("record");
          if (result.error && (completed === "edit" || completed === "duration")) inspectNote();
          if (completed === "insert" && !result.error && selected) {
            reveal(selected.onsetSec);
            noteButtons.get(notes.indexOf(selected))?.focus({ preventScroll: true });
            announce(label(selected) + ". Type a fret number to change it.");
          }
          requests.shift();
          if (projectAction && result.error) lockProject("");
          // Don't play from a stale position if the seek failed, the take
          // changed, or the player issued another transport command.
          if (current.playAfterSeek && !requests.length && !result.error && result.revision === take.revision &&
              ready() && !take.playing && !byId("takePlay").disabled) {
            requests.push({ action: "play" });
          }
        } catch {
          requests.length = 0;
          if (projectAction) lockProject("");
          fault = "No take response. Refresh to check the recording before continuing.";
          refresh();
        }
      }
      if (projectAction) chooseProject();
    }

    function renderPlayback() {
      const pending = requests.findLast(r => r.action === "playback" && !r.answered && r.fields.expectedTakeId === take.takeId);
      playback?.render(take, pending?.fields, requests.some(r => r.action === "tabPlugin" && !r.answered));
      // Some hosts only stream the playhead once audio starts. A render
      // can finish (or fail) without an intervening transport event.
      if (!rendering() || fault || take.error || projectAction) {
        clearTimeout(renderPoll);
        renderPoll = 0;
      } else if (!renderPoll) {
        renderPoll = setTimeout(() => {
          renderPoll = 0;
          if (!requests.length) command("get");
        }, 200);
      }
    }

    function update(delta, fromCommand = false) {
      if (!delta || delta.revision < take.revision) return;
      const previous = take;
      take = { ...take, ...delta };
      const switched = previous.takeId !== take.takeId;
      if (switched || previous.phase !== take.phase) take.livePeaks = delta.livePeaks;
      if (switched) {
        scoreKey = "";
        selected = null;
        cancelDigits();
        neck.cancel();
      }
      const changed = switched || previous.revision !== take.revision || previous.phase !== take.phase;
      if (previous.phase !== take.phase) projectError = "";
      if (switched || previous.phase !== take.phase || (ready() && previous.durationSec !== take.durationSec)) {
        selection = drag = null;
        moving = scrubbing = false;
        if (!ready() || switched) {
          map.resetInteraction();
          zoom = 1;
          firstScoreView = true;
          scrollPosition = 0;
          setFollow(true);
          byId("pdfForm").reset();
          byId("pdfBpm").value = tempo();
          byId("pdfBeats").value = meter();
          if (pdfDialog.open) pdfDialog.close();
          if (shortcutDialog.open) shortcutDialog.close();
        }
      }
      // Transport polling can publish the new revision before the full edit
      // reply arrives. The score key filters unchanged note snapshots.
      if (changed || (fromCommand && (delta.notes || delta.insertedId))) {
        if (previous.bpm !== take.bpm || previous.beatsPerBar !== take.beatsPerBar) {
          byId("pdfBpm").value = tempo();
          byId("pdfBeats").value = meter();
        }
        exportMessage = "";
        if (switched || previous.phase !== take.phase || delta.notes || delta.splits || delta.waveform || delta.sections ||
            delta.strings || previous.bpm !== take.bpm || previous.beatsPerBar !== take.beatsPerBar ||
            previous.durationSec !== take.durationSec) buildScore();
      }
      if (changed || fromCommand || previous.playing !== take.playing || previous.error !== take.error ||
          previous.playback?.rendering !== take.playback?.rendering ||
          previous.part !== take.part ||
          previous.canUndo !== take.canUndo || previous.canRedo !== take.canRedo ||
          previous.clipboardSeconds !== take.clipboardSeconds) {
        refresh();
        renderCalibrationTunerReadouts();
        if (state.audioIo.open) renderAudioIoPopover();
      } else if (!scrubbing) moveHeads();
      updatePitch();
    }

    // Completed bins are immutable and arrive on the recording clock.
    function drawCapture() {
      const peaks = take.livePeaks;
      const capacity = Math.round(captureSpan * 20);
      const first = captureStart * 20;
      const count = Array.isArray(peaks) ?
        Math.min(peaks.length, Math.floor(take.durationSec * 20 + 1e-6), first + capacity) : 0;
      if (count === liveBinCount) return;
      liveBinCount = count;
      let path = "";
      for (let i = first; i < count; i++) {
        const peak = peaks[i];
        if (!Number.isFinite(peak) || peak <= 0) continue;
        const y = Math.min(47, 47 * peak);
        const x = i - first;
        path += "M" + (1000 * x / capacity) + "," + (50 - y).toFixed(2) +
          "H" + (1000 * (x + 1) / capacity) + "V" + (50 + y).toFixed(2) + "H" + (1000 * x / capacity) + "z";
      }
      envelope.setAttribute("d", path);
    }

    function moveHeads() {
      const recording = take.phase === "recording";
      const seconds = scrubbing ? Number(seek.value) : recording ? take.durationSec : take.positionSec;
      const time = takeTime(seconds);
      byId("takePosition").textContent = time;
      if (!scrubbing) seek.value = seconds;
      seek.setAttribute("aria-valuetext", time);
      const start = recording ? clamp(30 * Math.floor((seconds - 15) / 30), 0, maxSeconds - captureSpan) : 0;
      if (start !== captureStart) {
        captureStart = start;
        liveBinCount = -1;
        drawTicks();
      }
      byId("takeHead").style.left = recording ? (seconds - captureStart) / captureSpan * 100 + "%" : percent(seconds);
      if (recording) drawCapture();
      if (!ready()) return;
      byId("scoreHead").style.left = percent(seconds);
      const barLength = beat() * meter();
      const barStart = Math.max(0, Math.floor(Math.min(seconds, take.durationSec - 1e-6) / barLength + 1e-9)) * barLength;
      track.style.setProperty("--bar-start", percent(barStart));
      track.style.setProperty("--active-width", percent(Math.min(barLength, take.durationSec - barStart)));
      trackMap();
      lightAttacks(seconds);
      if (!drag && (scrubbing || (take.playing && follow))) reveal(seconds);
    }

    // Follow attacks, including chords, without moving the edit cursor or
    // changing keyboard focus. Searching by onset also handles backward seeks.
    function lightAttacks(seconds) {
      const playing = take.playing && !scrubbing && state.activeWorkspace === "tablature";
      for (const i of sounding) {
        if (!playing || seconds < notes[i].onsetSec || seconds >= Math.min(notes[i].offsetSec, notes[i].onsetSec + 0.24)) {
          noteButtons.get(i)?.classList.remove("sounding");
          sounding.delete(i);
        }
      }
      if (!playing) return;
      let low = 0, high = notes.length;
      while (low < high) {
        const mid = Math.floor((low + high) / 2);
        if (notes[mid].onsetSec <= seconds) low = mid + 1;
        else high = mid;
      }
      for (let i = low - 1; i >= 0 && notes[i].onsetSec > seconds - 0.24; i--) {
        if (sounding.has(i) || notes[i].offsetSec <= seconds) continue;
        noteButtons.get(i)?.classList.add("sounding");
        sounding.add(i);
      }
    }

    // The DI, ruler and score occupy one physical track. All pointer, keyboard
    // and transport positions are in native take seconds, even after a pan.
    function panTo(x) {
      scrollPosition = clamp(x, 0, Math.max(0, timelineWidth - viewWidth));
      scroll.scrollLeft = scrollPosition;
      drawTicks();
      renderNotes();
      trackMap();
    }

    function inView(seconds) {
      if (!viewWidth || !take.durationSec || !scroll.clientWidth) return true;
      const x = seconds / take.durationSec * timelineWidth;
      return x >= scroll.scrollLeft - 1 && x <= scroll.scrollLeft + viewWidth + 1;
    }

    function reveal(seconds) {
      if (!viewWidth || !take.durationSec || !scroll.clientWidth) return;
      const x = seconds / take.durationSec * timelineWidth;
      // Browser rounding can place a barline half a pixel left of scrollLeft.
      if (!inView(seconds)) {
        const bars = take.durationSec * viewWidth / timelineWidth / (beat() * meter());
        const paged = [1, 2, 4, 8, 16].some(n => Math.abs(bars - n) < 0.001);
        panTo(paged ? Math.floor(x / viewWidth) * viewWidth : x - viewWidth * 0.18);
      }
    }

    function setFollow(enabled) {
      follow = enabled;
      byId("takeFollow").setAttribute("aria-pressed", String(follow));
    }

    function panBy(delta) {
      if (take.playing) setFollow(false);
      panTo(scroll.scrollLeft + delta);
    }

    function drawRuler(duration, width) {
      const pixelsPerSecond = width / duration;
      const barWidth = beat() * meter() * pixelsPerSecond;
      const unit = grid() ? stepSeconds() * pixelsPerSecond : 0;
      const stride = 2 ** Math.max(0, Math.ceil(Math.log2(48 / barWidth)));
      track.style.setProperty("--bar-width", barWidth + "px");
      track.style.setProperty("--beat-width", beat() * pixelsPerSecond + "px");
      track.style.setProperty("--grid-width", (unit >= 10 ? unit : barWidth) + "px");
      track.style.setProperty("--bar-interval", (barWidth * stride) + "px");
      track.classList.toggle("compressed", barWidth < 12);
      track.classList.toggle("show-beats", beat() * pixelsPerSecond >= 12);
      const bars = ready() && state.activeWorkspace === "tablature";
      rulerStep = bars ? -stride : [0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120]
        .find(s => s * pixelsPerSecond >= 80) || 120;
      track.style.setProperty("--tick", (bars ? barWidth : rulerStep * pixelsPerSecond) + "px");
      drawTicks();
    }

    function drawTicks() {
      if (!rulerStep) return;
      const duration = ready() ? take.durationSec : captureSpan;
      const bars = rulerStep < 0;
      const step = bars ? -rulerStep * beat() * meter() : rulerStep;
      const count = Math.ceil(duration / step - 1e-9);
      // A five-minute take at maximum zoom has 6,000 time markings.
      // Draw only the visible labels with two extra ticks on each side.
      const virtual = count > 80 && timelineWidth > viewWidth;
      const scale = timelineWidth * step / duration;
      const first = virtual ? Math.max(0, Math.floor(scrollPosition / scale) - 2) : 0;
      const end = virtual ? Math.min(count, Math.ceil((scrollPosition + viewWidth) / scale) + 2) : count;
      const key = [duration, rulerStep, step, first, end, captureStart].join(" ");
      if (key === rulerWindow && ruler.childElementCount) return;
      rulerWindow = key;
      ruler.replaceChildren();
      for (let i = first; i < end; i++) {
        const mark = document.createElement("span");
        mark.style.left = i * step / duration * 100 + "%";
        mark.textContent = bars ? 1 - i * rulerStep : takeTime(captureStart + i * step).slice(0, step >= 1 ? 5 : 8);
        if (bars) mark.title = "Bar " + mark.textContent + " · " + takeTime(i * step);
        ruler.append(mark);
      }
    }

    function layoutTimeline(factor, anchor) {
      if (!scroll.clientWidth) return;
      const width = Math.max(1, scroll.clientWidth - gutter.offsetWidth - 2 * inset);
      if (!ready() || !take.durationSec) {
        drawRuler(captureSpan, width);
        return;
      }
      // Start a dense score at a readable scale once. An explicit zoom or Fit
      // in either workspace always wins and persists across workspace changes.
      if (factor !== undefined) firstScoreView = false;
      const openingScore = firstScoreView && state.activeWorkspace === "tablature";
      if (openingScore) {
        firstScoreView = false;
        // Ignore near-simultaneous strings in a chord. A fast flourish alone
        // should not force the whole song to open at maximum magnification.
        const gaps = notes.slice(1).map((n, i) => n.onsetSec - notes[i].onsetSec)
          .filter(gap => gap > 0.05).sort((a, b) => a - b);
        const gap = gaps[Math.floor(gaps.length / 4)];
        const bars = take.durationSec / (beat() * meter());
        const spacing = notes.some(n => n.technique && !dead(n)) ? 36 : (bars > 8 ? 28 : 32);
        if (gap > 0) factor = Math.max(1, Math.min(380, spacing / gap) * take.durationSec / width);
        if (bars > 8) {
          const perView = [8, 4, 2, 1].find(n => n <= bars / (factor || 1)) || 1;
          factor = bars / perView;
        }
      }
      const focusX = cursor() / take.durationSec * timelineWidth - scrollPosition;
      const pivot = anchor ?? (focusX >= 0 && focusX <= viewWidth ? focusX : viewWidth / 2);
      const point = timelineWidth ? (scrollPosition + pivot) / timelineWidth : cursor() / take.durationSec;
      const maxZoom = Math.max(1, take.durationSec * 2400 / width);
      zoom = clamp(factor ?? zoom, 1, maxZoom);
      const next = Math.round(width * zoom);
      const nextPivot = viewWidth && !openingScore ? pivot * width / viewWidth : width * 0.18;
      viewWidth = width;
      if (timelineWidth !== next || !rulerStep || (rulerStep < 0) !== (state.activeWorkspace === "tablature")) {
        timelineWidth = next;
        track.style.width = next + "px";
        drawRuler(take.durationSec, next);
        byId("zoomLevel").textContent = Number(zoom.toFixed(1)) + "×";
        byId("zoomOut").disabled = zoom === 1;
        byId("zoomIn").disabled = zoom === maxZoom;
        const group = openingScore && take.durationSec > beat() * meter() * 8;
        panTo(group ? Math.floor(cursor() * zoom / take.durationSec) * viewWidth : point * timelineWidth - nextPivot);
      } else if (scroll.scrollLeft !== scrollPosition) panTo(scrollPosition);
    }

    function rangeBounds() {
      if (!selection) return null;
      const { anchor, end } = selection;
      return { startSec: Math.min(anchor, end), endSec: Math.max(anchor, end) };
    }

    function renderRange() {
      const bounds = rangeBounds();
      rangeBox.hidden = !bounds;
      if (bounds) {
        rangeBox.style.left = percent(bounds.startSec);
        rangeBox.style.width = percent(bounds.endSec - bounds.startSec);
      }
      byId("clipTools").hidden = !supportsClips();
      const locked = take.playing || rendering() || !ready() || !supportsClips();
      byId("tabUndo").disabled = !take.canUndo || rendering() || (supportsClips() && take.playing);
      byId("tabRedo").disabled = !take.canRedo || rendering() || (supportsClips() && take.playing);
      const hasRange = bounds && bounds.endSec > bounds.startSec;
      const whole = hasRange && bounds.startSec === 0 && bounds.endSec === take.durationSec;
      const inTab = state.activeWorkspace === "tablature";
      replay.hidden = !hasRange && !(inTab && selected);
      replay.disabled = moving || byId("takePlay").disabled;
      byId("replayLabel").textContent = hasRange ? "From range" : "From note";
      replay.title = hasRange ? "Play from the start of the range (Shift + Space)" :
        "Play the take from just before the selected note (Shift + Space)";
      byId("clipKeys").hidden = !supportsClips();
      byId("clipGuide").hidden = !supportsClips() || !!bounds;
      byId("clipPaste").hidden = !(take.clipboardSeconds > 0);
      for (const id of ["clipCut", "clipCopy", "clipTrim", "clipMove", "clipDelete"]) {
        byId(id).hidden = !hasRange;
      }
      byId("zoomRange").hidden = !hasRange || whole || moving;
      byId("clipSplit").disabled = locked || !cursor() || cursor() >= take.durationSec ||
        take.splits.some(s => Math.abs(s - cursor()) < 0.0001);
      byId("clipPaste").disabled = locked || !(take.clipboardSeconds > 0);
      byId("clipCopy").disabled = locked || !hasRange;
      for (const id of ["clipCut", "clipTrim", "clipMove", "clipDelete"]) {
        byId(id).disabled = locked || !hasRange || whole;
      }
      byId("clipMove").setAttribute("aria-pressed", String(moving));
      byId("moveTarget").hidden = !moving;
      byId("moveTarget").style.left = percent(destination);
      byId("rangeClear").hidden = !bounds;
      byId("rangeClear").textContent = moving ? "Cancel move" : "Clear selection";
      const hint = byId("rangeHint");
      hint.classList.toggle("mono", !!bounds && !moving);
      hint.textContent = moving ? "Click to place, or use arrows and Enter · " + takeTime(destination) :
        bounds ? takeTime(bounds.startSec) + " – " + takeTime(bounds.endSec) + "  ·  " +
          takeTime(bounds.endSec - bounds.startSec) :
          inTab ? "Click a string to add a note · Type a fret to edit" :
          supportsClips() ? "Double-click a clip to select it" : "Click to seek";
    }

    function setRange(anchor, end) {
      selection = anchor === end ? null : { anchor, end };
      moving = false;
      renderRange();
    }

    function clearRange() {
      if (moving) moving = false;
      else selection = null;
      renderRange();
    }

    function placeClip(seconds) {
      const { startSec, endSec } = rangeBounds();
      if (seconds >= startSec && seconds <= endSec) {
        announce("Choose a destination outside the selection.");
        return;
      }
      moving = false;
      renderRange();
      // Native move expects the drop time before the source has been removed.
      command("move", { startSec, endSec, seconds });
    }

    function seekTo(seconds) {
      seconds = clamp(seconds, 0, take.durationSec);
      reveal(seconds);
      command("seek", { seconds });
    }

    function playFromSelection() {
      if (replay.hidden || replay.disabled || !ready()) return;
      const seconds = rangeBounds()?.startSec ?? Math.max(0, selected.onsetSec - 0.1);
      reveal(seconds);
      command("seek", { seconds }, true);
    }

    function zoomToSelection() {
      if (byId("zoomRange").hidden || !viewWidth) return;
      const { startSec, endSec } = rangeBounds();
      // Keep the handles and a short lead-in in view at either edge.
      layoutTimeline(take.durationSec / ((endSec - startSec) * 1.2));
      panTo((startSec + endSec) / (2 * take.durationSec) * timelineWidth - viewWidth / 2);
      if (take.playing && follow && !inView(cursor())) setFollow(false);
    }

    function refreshStrings(empty, editing, pitches) {
      // Older hosts can record but cannot constrain transcription to a string.
      byId("takeStrings").hidden = editing || !Number.isInteger(take.singleString);
      if (!empty || nextString > pitches.length) nextString = 0;
      if (byId("takeStrings").hidden) return;
      const selectedString = empty ? nextString : take.singleString;
      const choices = pitches.map((pitch, i) => (i + 1) + " · " + pitch + " only");
      populateSelectOptions(stringSelect, ["All strings", ...choices], selectedString, true);
      stringSelect.disabled = !empty;
      const hint = byId("takeStringHint");
      hint.hidden = !empty;
      const text = selectedString ? "Play one note at a time on this string." :
        media?.partHint() || "Chords and single notes.";
      if (hint.textContent !== text) hint.textContent = text;
    }

    function refresh() {
      const empty = take.phase === "empty";
      const recording = take.phase === "recording";
      const failed = take.phase === "error";
      const editing = ready() && state.activeWorkspace === "tablature";
      const setup = state.calibration;
      const busy = setup.busy || setup.isRunning || state.audioIo.applying || rendering();
      const pitches = (!empty && strings.length ? strings.map(s => s.midiNote) : setup.midis).map(midiToNoteName);
      const tuning = [...pitches].reverse().join(" ");
      const parent = editing ? dom.workspaceViews.tablature : dom.workspaceViews.record;
      if (transport.parentElement !== parent) parent.insertBefore(transport, parent.querySelector(".readiness-stage"));
      renderPlayback();
      layouts?.update(state.activeWorkspace, take);
      refreshStrings(empty, editing, pitches);
      media?.render(webCamera ? webCamera.update(take) : take,
        !!(busy || projectAction || exporting || setup.draft || take.playing), nextString);
      updatePitch();
      byId("tabMap").hidden = !ready();
      byId("gridTools").hidden = !editing;
      byId("rulerUnit").textContent = editing ? "BAR" : "TIME";
      byId("takeClick").setAttribute("aria-pressed", String(!!take.metronome));
      if (document.activeElement !== byId("takeBpm")) byId("takeBpm").value = tempo();
      byId("takeMeter").value = meter();
      if (!editing) neck.cancel();
      dom.tabTuningChip.textContent = tuning;
      byId("takeSource").textContent = [empty || recording ? (hasInput() ? state.channelLabel || "Input" : "No input") :
        take.wetPlayback ? "Recorded tone" : "Take tuning", tuning].join(" · ");
      byId("tabPreview").hidden = ready();
      byId("tabTools").hidden = byId("tabEditor").hidden = !ready();
      const part = capabilities?.guitarIsolation === true && take.phase === "transcribing" && !take.singleString && take.part;
      const progress = part === "lead" ? "Isolating the lead guitar and transcribing one note at a time…" :
        part === "guitar" ? "Isolating guitar and transcribing notes and chords…" : "";
      byId("tabCaption").textContent = empty ? "Record a dry take to create tablature." :
        recording ? "Recording. Stop the take to transcribe it." :
        failed ? "Open Record to check the take." : progress || "Transcribing the recording…";
      transport.dataset.phase = take.phase;
      byId("takeLive").hidden = !recording;
      const phaseLabel = empty ? "No take" : recording ? "Recording" : failed ? "Take error" :
        !ready() ? "Transcribing" : rendering() ? "Rendering playback" : take.playing ? "Playing" :
          notes.length + (notes.length === 1 ? " note" : " notes");
      if (byId("takePhase").textContent !== phaseLabel) byId("takePhase").textContent = phaseLabel;
      byId("takePrompt").hidden = ready();
      byId("takeTitle").textContent = empty ? "Record a dry take" : recording ? "Recording dry input" :
        failed ? "Take interrupted" : "Transcribing your take";
      byId("takeHint").textContent = empty ?
        (!hasInput() ? "Check your input in Signal or open Audio I/O." :
          busy ? "Finish calibration and audio setup before recording." :
          setup.draft ? "Start calibration or discard the draft setup in Calibrate first." :
          "Play up to five minutes. Transcription starts when you stop.") :
        recording ? "Stops automatically at five minutes." :
        failed ? "" : progress || "You can keep this view open or switch to Tablature.";
      byId("takeSetup").hidden = !empty || !(setup.draft || setup.isRunning);
      byId("takeRecord").hidden = !empty && !recording;
      byId("takeRecord").disabled = empty && (busy || setup.draft || !hasInput() || !!media?.blocked());
      byId("takeRecordText").textContent = recording ? "Stop & transcribe" : "Record";
      byId("takeRetry").hidden = !failed || !take.durationSec;
      byId("takeStart").hidden = byId("takePlay").hidden = !ready();
      byId("takePlay").disabled = rendering() || (!take.playing && (busy || !state.deviceOpen || !take.durationSec));
      const playLabel = rendering() ? "Rendering…" : take.playing ? "Pause" : !state.deviceOpen && ready() ? "Offline" : "Play";
      if (byId("takePlayText").textContent !== playLabel) byId("takePlayText").textContent = playLabel;
      byId("takePlay").title = rendering() ? "Preparing playback" : state.deviceOpen ? "Play or pause (Space)" : "Open Audio I/O to enable playback.";
      byId("takePlayIcon").setAttribute("d", take.playing ? "M2 1h3v10H2zM7 1h3v10H7z" : "M2 1v10l9-5z");
      byId("takeOpen").hidden = !ready() || editing;
      byId("takeLimit").textContent = "/ " + takeTime(empty || recording ? maxSeconds : take.durationSec);
      byId("takeHead").hidden = !ready() && !recording;
      seek.disabled = !ready() || !take.durationSec;
      seek.max = empty || recording ? maxSeconds : take.durationSec;
      byId("tabCopy").disabled = !take.ascii;
      byId("takeWav").hidden = !(ready() || failed) || !take.durationSec;
      byId("takeWav").disabled = exporting;
      byId("takeWav").title = take.wetPlayback ? "Export dry audio without recorded effects" : "Export take audio";
      byId("takeWav").textContent = take.wetPlayback ? "Save dry WAV" : "Save WAV";
      byId("tabPdf").disabled = byId("tabMidi").disabled = exporting || !notes.length;
      byId("timelineTools").hidden = byId("timelineHint").hidden = !ready();
      layoutTimeline();
      if (ready()) {
        if (take.playing) moving = false;
        renderRange();
      }
      projectControls(empty, busy);
      const message = projectError || fault || take.error || (ready() && !editing && !state.deviceOpen ? "Open Audio I/O to enable playback." : "");
      byId("takeNotice").hidden = !message && !exportMessage;
      const errorText = [message, exportMessage].filter(Boolean).join(" ");
      if (byId("takeError").textContent !== errorText) byId("takeError").textContent = errorText;
      byId("takeRefresh").hidden = !fault;
      if (!scrubbing) moveHeads();
    }

    function buildScore() {
      // Play, pause and seek also advance the native revision.
      const key = JSON.stringify([take.phase, tempo(), meter(), take.strings, take.notes, take.waveform,
        take.splits, take.sections, ready() && take.durationSec]);
      if (key === scoreKey) return;
      scoreKey = key;
      neck.cancel();
      cancelDigits();
      const focusNote = staff.contains(document.activeElement) || alternatives.contains(document.activeElement);
      const index = notes.indexOf(selected);
      strings = [...take.strings].sort((a, b) => a.stringNumber - b.stringNumber);
      notes = ready() ? [...take.notes].sort((a, b) => a.onsetSec - b.onsetSec) : [];
      selected = notes.find(n => n.id === selected?.id) || notes[clamp(index, 0, notes.length - 1)] || null;
      liveBinCount = -1;
      envelope.setAttribute("d", take.waveform.map((peak, i, peaks) => {
        const x = i * 1000 / peaks.length;
        const y = 47 * clamp(peak, 0, 1);
        return "M" + x + "," + (50 - y) + "h" + (1000 / peaks.length) + "v" + (2 * y) + "H" + x + "z";
      }).join(""));
      byId("takeOnsets").setAttribute("d", notes.map(n => "M" + (1000 * n.onsetSec / take.durationSec) + ",94v6").join(""));
      staff.replaceChildren();
      nextOnString.clear();
      links.clear();
      sounding.clear();
      noteButtons.clear();
      byId("scoreLabels").replaceChildren();
      byId("clipMarkers").replaceChildren();
      if (!ready()) {
        neck.update(null, [], voicings);
        ruler.replaceChildren();
        rulerStep = timelineWidth = viewWidth = 0;
        track.style.removeProperty("width");
        track.style.removeProperty("--tick");
        rangeBox.hidden = byId("moveTarget").hidden = true;
        return;
      }

      for (const second of take.splits || []) {
        const marker = document.createElement("i");
        marker.style.left = percent(second);
        byId("clipMarkers").append(marker);
      }
      rulerStep = 0;
      drawMap();
      for (const string of strings) {
        const row = document.createElement("div");
        row.textContent = midiToNoteName(string.midiNote);
        byId("scoreLabels").append(row);
        staff.append(document.createElement("div"));
      }
      const last = new Map();
      gaps = new Float64Array(notes.length).fill(Infinity);
      notes.forEach((note, i) => {
        const previous = last.get(note.stringNumber);
        if (previous !== undefined) {
          nextOnString.set(notes[previous], note);
          gaps[i] = note.onsetSec - notes[previous].onsetSec;
          gaps[previous] = Math.min(gaps[previous], gaps[i]);
        }
        last.set(note.stringNumber, i);
      });
      renderNotes();
      const count = notes.filter(uncertain).length;
      byId("tabReview").hidden = !count;
      byId("tabReview").textContent = "Review " + count + (count === 1 ? " note" : " notes");
      byId("scoreEmpty").hidden = !!notes.length;
      inspectNote();
      if (focusNote) (staff.querySelector('[aria-pressed="true"]') || byId("tabUndo")).focus({ preventScroll: true });
    }

    function mountNote(i) {
      if (noteButtons.has(i)) return noteButtons.get(i);
      const note = notes[i];
      const button = document.createElement("button");
      button.type = "button";
      button.textContent = dead(note) ? "x" : note.fret;
      if (note.technique) button.dataset.technique = note.technique;
      button.title = label(note);
      button.classList.toggle("uncertain", uncertain(note));
      button.classList.toggle("sounding", sounding.has(i));
      button.setAttribute("aria-label", button.title);
      button.setAttribute("aria-pressed", String(note === selected));
      button.tabIndex = note === selected ? 0 : -1;
      button.style.left = percent(note.onsetSec);
      button.style.top = (note.stringNumber - 0.5) / strings.length * 100 + "%";
      button.addEventListener("click", () => {
        if (moving) placeClip(note.onsetSec);
        else selectNote(note);
      });
      noteButtons.set(i, button);
      staff.append(button);
      mountTechnique(i, button);
      return button;
    }

    // Anchor both ends to the same timeline as the frets. Keep a standalone
    // technique mark if the next attack can't be its destination.
    function mountTechnique(i, button) {
      const source = notes[i];
      const kind = source.technique;
      if (!["h", "p", "/", "\\", "PM"].includes(kind)) return;
      const target = nextOnString.get(source);
      if (!target || dead(target) || target.onsetSec - source.offsetSec > beat() / 2) return;
      if (kind === "PM" && target.technique !== "PM") return;
      if ((kind === "h" || kind === "/") && target.fret <= source.fret) return;
      if ((kind === "p" || kind === "\\") && target.fret >= source.fret) return;
      const link = document.createElement("span");
      link.className = "note-link";
      link.dataset.kind = kind;
      link.setAttribute("aria-hidden", "true");
      link.style.left = button.style.left;
      link.style.top = button.style.top;
      link.style.width = percent(target.onsetSec - source.onsetSec);
      if (kind === "/" || kind === "\\") {
        const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
        svg.setAttribute("viewBox", "0 0 100 12");
        svg.setAttribute("preserveAspectRatio", "none");
        const path = document.createElementNS(svg.namespaceURI, "path");
        path.setAttribute("d", kind === "/" ? "M0,11 L100,1" : "M0,1 L100,11");
        path.setAttribute("vector-effect", "non-scaling-stroke");
        svg.append(path);
        link.append(svg);
      }
      button.classList.add("linked");
      links.set(i, { link, target });
      staff.append(link);
    }

    // Keep the selected note mounted so panning never steals keyboard focus.
    // The complete sorted note list remains available for review and editing.
    function renderNotes() {
      if (!ready() || !notes.length) return;
      const scale = timelineWidth / take.durationSec;
      const large = notes.length > 256;
      const start = large ? (scrollPosition - 40) / scale : -Infinity;
      const end = large ? (scrollPosition + viewWidth + 40) / scale : Infinity;
      const visible = new Set();
      if (!large || (scale && state.activeWorkspace === "tablature")) {
        let low = 0, high = notes.length;
        while (low < high) {
          const mid = (low + high) >>> 1;
          if (notes[mid].onsetSec < start) low = mid + 1;
          else high = mid;
        }
        // At Fit, coincident marks share a hit target until zoomed in.
        const lastPixel = new Map();
        for (let i = low; i < notes.length && notes[i].onsetSec <= end; i++) {
          const note = notes[i], pixel = note.onsetSec * scale;
          if (large && pixel - lastPixel.get(note.stringNumber) < 5) continue;
          lastPixel.set(note.stringNumber, pixel);
          visible.add(i);
        }
      }
      if (selected) visible.add(notes.indexOf(selected));
      for (const [i, button] of noteButtons) {
        if (visible.has(i)) continue;
        button.remove();
        noteButtons.delete(i);
        links.get(i)?.link.remove();
        links.delete(i);
      }
      for (const i of visible) {
        const button = mountNote(i);
        const space = gaps[i] * scale;
        button.classList.toggle("dense", scale > 0 && space < 22);
        button.classList.toggle("compact-mark", scale > 0 && space < 35);
      }
      // Restart the PM indication at the first visible note of a long run.
      const continuation = new Set();
      for (const [i, { link, target }] of links) {
        const gap = (target.onsetSec - notes[i].onsetSec) * scale;
        link.hidden = gap < 35;
        noteButtons.get(i).classList.toggle("linked", !link.hidden);
        if (!link.hidden && notes[i].technique === "PM" && notes[i].onsetSec * scale >= scrollPosition)
          continuation.add(target);
      }
      for (const [i, button] of noteButtons) {
        if (notes[i].technique !== "PM") continue;
        button.classList.toggle("pm-continued", continuation.has(notes[i]));
      }
    }

    function occupiedStrings() {
      return new Set(notes.filter(n => n !== selected && (
        n.chord != null && selected.chord != null ? n.chord === selected.chord :
          Math.abs(n.onsetSec - selected.onsetSec) <= 0.05)).map(n => n.stringNumber));
    }

    function voicings(candidate = selected) {
      if (dead(selected)) return [];
      const midi = pitch(candidate);
      const options = [];
      const occupied = occupiedStrings();
      occupied.add(candidate.stringNumber);
      const ranked = (selected.alternatives || []).filter(p => pitch(p) === midi);
      for (const { stringNumber } of [...ranked, ...strings]) {
        if (occupied.has(stringNumber)) continue;
        const fret = midi - strings[stringNumber - 1].midiNote;
        if (fret < 0 || fret > 24) continue;
        occupied.add(stringNumber);
        options.push({ stringNumber, fret });
      }
      return options;
    }

    function showDuration() {
      const length = selected.offsetSec - selected.onsetSec;
      const ms = Math.round(length * 1000) + " ms";
      const next = nextOnString.get(selected);
      const available = (next?.onsetSec ?? take.durationSec) - selected.onsetSec;
      durationField.options[0].textContent = ms;
      durationField.value = "";
      for (const option of durationField.options) {
        if (!option.value) continue;
        const seconds = Number(option.value) * beat();
        option.disabled = seconds > available + 1e-6;
        if (Math.abs(seconds - length) < 1e-6) durationField.value = option.value;
      }
      durationField.title = "Note length · " + ms + " at " + tempo() + " BPM";
      if (available < beat() / 4 - 1e-6) {
        durationField.title += next ? ". Less than a sixteenth before the next note on this string." :
          ". Less than a sixteenth before the end of the take.";
      }
      const count = Number(durationField.value);
      const dotted = [3, 1.5, 0.75].includes(count);
      durationField.parentElement.dataset.length = count ? String((dotted ? 6 : 4) / count) : "";
      durationField.parentElement.classList.toggle("dotted", dotted);
      durationMark.style.left = percent(selected.onsetSec);
      durationMark.style.top = (selected.stringNumber - 0.5) / strings.length * 100 + "%";
      durationMark.style.width = percent(length);
      staff.append(durationMark);
    }

    function inspectNote() {
      byId("tabInspector").hidden = !selected;
      trackMap();
      if (!selected) {
        neck.update(null, [], voicings);
        return;
      }
      const index = notes.indexOf(selected);
      byId("noteIndex").textContent = (index + 1) + " / " + notes.length;
      byId("prevNote").disabled = index <= 0;
      byId("nextNote").disabled = index === notes.length - 1;
      byId("tabTime").textContent = takeTime(selected.onsetSec) + " – " + takeTime(selected.offsetSec);
      showDuration();
      for (const b of techniqueButtons) b.setAttribute("aria-pressed", String(b.dataset.technique === selected.technique));
      byId("tabFretboard").toggleAttribute("inert", dead(selected));
      byId("neckGuide").hidden = fretField.disabled = dead(selected);
      neck.update(selected, strings, voicings, occupiedStrings());
      previewPosition(null);
    }

    function previewPosition(pos, keepField = false) {
      if (!selected) return;
      const note = pos || selected;
      const button = noteButtons.get(notes.indexOf(selected));
      if (!button) return;
      button.style.top = (note.stringNumber - 0.5) / strings.length * 100 + "%";
      button.textContent = dead(selected) ? "x" : note.fret;
      byId("tabPitch").textContent = dead(selected) ? "Dead" : midiToNoteName(pitch(note));
      byId("tabString").textContent = "String " + note.stringNumber + " · Fret";
      if (!keepField) fretField.value = dead(selected) ? "x" : note.fret;
      alternatives.replaceChildren();
      const options = voicings(note);
      byId("tabMove").textContent = dead(selected) ? "Press X to restore the fret." : options.length ? "Move to" : "Only position";
      for (const option of options) {
        const button = document.createElement("button");
        button.className = "btn-hairline mono";
        button.type = "button";
        button.textContent = position(option);
        button.setAttribute("aria-label", "Move to " + position(option));
        button.addEventListener("click", () => edit(option));
        alternatives.append(button);
      }
    }

    function selectNote(note, fromBar = false) {
      if (!note) return;
      if (selection) setRange(0, 0);
      if (digitTimer) edit({ stringNumber: selected.stringNumber, fret: Number(fretField.value) });
      const previous = staff.querySelector('[aria-pressed="true"]');
      if (previous) {
        previous.setAttribute("aria-pressed", "false");
        previous.tabIndex = -1;
      }
      selected = note;
      const index = notes.indexOf(note);
      const button = mountNote(index);
      button.setAttribute("aria-pressed", "true");
      button.tabIndex = 0;
      if (fromBar) {
        inspectNote();
        return;
      }
      button.focus({ preventScroll: true });
      if (viewWidth && timelineWidth * gaps[index] / take.durationSec < 28) {
        layoutTimeline(Math.max(zoom, 32 / Math.max(0.001, gaps[index]) * take.durationSec / viewWidth));
      }
      reveal(note.onsetSec);
      inspectNote();
      announce(label(note));
      if (!take.playing) command("seek", { seconds: note.onsetSec });
    }

    function review(direction) {
      const start = notes.indexOf(selected);
      for (let i = 1; i <= notes.length; i++) {
        const next = notes[(start + direction * i + notes.length) % notes.length];
        if (uncertain(next)) return selectNote(next);
      }
      announce("No underlined notes.");
    }

    function previewFret(fret) {
      const note = { ...selected, fret };
      neck.update(note, strings, voicings, occupiedStrings());
      previewPosition(note, true);
    }

    function cancelDigits() {
      clearTimeout(digitTimer);
      digitTimer = 0;
      if (selected) fretField.value = dead(selected) ? "x" : selected.fret;
    }

    function edit({ stringNumber, fret }) {
      cancelDigits();
      if (!selected) return;
      if (!Number.isInteger(fret) || fret < 0 || fret > 24) {
        inspectNote();
        announce("Enter a fret from 0 to 24.");
        return;
      }
      return command("edit", { id: selected.id, stringNumber, fret });
    }

    function typeDigit(key) {
      const value = digitTimer ? fretField.value + key : key;
      cancelDigits();
      fretField.value = value;
      const commit = () => edit({ stringNumber: selected.stringNumber, fret: Number(value) });
      if (value === "1" || value === "2") digitTimer = setTimeout(commit, 350);
      else commit();
    }

    async function saveTake(format, options = {}) {
      if (exporting) return;
      exporting = true;
      exportMessage = "";
      refresh();
      try {
        const result = await bridge.invoke("exportTake", { format, ...options });
        if (result?.cancelled) return;
        if (!result?.ok) throw new Error(result?.error);
        announce(format.toUpperCase() + " saved.");
      } catch (error) {
        exportMessage = error.message || "Could not save " + format.toUpperCase() + ".";
      } finally {
        exporting = false;
        refresh();
      }
    }

    async function copyTab() {
      const text = take.ascii;
      try {
        await navigator.clipboard.writeText(text);
      } catch {
        // WKWebView custom URL schemes may not expose the Clipboard API.
        byId("tabText").value = text;
        textDialog.showModal();
        byId("tabText").select();
        try {
          if (!document.execCommand?.("copy")) return;
          textDialog.close();
        } catch {
          return; // Leave the text selected for a manual copy.
        }
      }
      clearTimeout(copyTimer);
      byId("tabCopy").textContent = "Tab copied";
      announce("ASCII tab copied.");
      copyTimer = setTimeout(() => { byId("tabCopy").textContent = "Copy ASCII tab"; }, 1800);
    }

    const zoomBy = factor => layoutTimeline(zoom * factor);
    byId("zoomIn").addEventListener("click", () => zoomBy(1.5));
    byId("zoomOut").addEventListener("click", () => zoomBy(1 / 1.5));
    byId("zoomFit").addEventListener("click", () => layoutTimeline(1));
    byId("takeFollow").addEventListener("click", () => {
      setFollow(!follow);
      if (follow) reveal(cursor());
    });
    if (window.ResizeObserver) new ResizeObserver(() => layoutTimeline()).observe(scroll);
    scroll.addEventListener("scroll", () => {
      if (!scroll.clientWidth || Math.abs(scrollPosition - scroll.scrollLeft) < 1) return;
      // Native scrollbar drag, including accessibility scrolling.
      scrollPosition = scroll.scrollLeft;
      drawTicks();
      renderNotes();
      trackMap();
      if (take.playing) setFollow(false);
    });
    scroll.addEventListener("wheel", event => {
      if (!ready() || !viewWidth || drag) return;
      event.preventDefault();
      const unit = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? viewWidth : 1;
      if (event.shiftKey || Math.abs(event.deltaX) > Math.abs(event.deltaY)) {
        panBy((event.deltaX || event.deltaY) * unit);
      } else {
        const anchor = clamp(event.clientX - scroll.getBoundingClientRect().left - gutter.offsetWidth - inset, 0, viewWidth);
        layoutTimeline(zoom * Math.exp(clamp(-event.deltaY * unit * 0.003, -1, 1)), anchor);
        if (take.playing && follow && !inView(cursor())) setFollow(false);
      }
    }, { passive: false });

    const ghost = byId("insertPreview");
    function staffString(event) {
      if (state.activeWorkspace !== "tablature" || !staff.contains(event.target) ||
          event.target.closest("button") || !strings.length || event.altKey || event.shiftKey || moving) return 0;
      const rect = staff.getBoundingClientRect();
      if (!rect.height) return [...staff.children].indexOf(event.target) + 1;
      return clamp(1 + Math.floor((event.clientY - rect.top) / rect.height * strings.length), 1, strings.length);
    }

    function snap(time) {
      const step = stepSeconds();
      const end = Math.max(0, take.durationSec - 0.001);
      if (!grid()) return clamp(time, 0, end);
      return clamp(Math.round(time / step), 0, Math.floor(end / step)) * step;
    }

    function insertAt(time, stringNumber) {
      const onsetSec = snap(time);
      const existing = notes.find(n => n.stringNumber === stringNumber && Math.abs(n.onsetSec - onsetSec) <= 0.05);
      if (existing) return selectNote(existing);
      command("insert", { onsetSec, offsetSec: Math.min(take.durationSec, onsetSec + stepSeconds()), stringNumber, fret: 0 });
    }

    track.addEventListener("pointerleave", () => { ghost.hidden = true; });
    track.addEventListener("pointerdown", event => {
      ghost.hidden = true;
      const pan = event.button === 1 || (event.button === 0 && event.altKey);
      if (!ready() || !timelineWidth || drag || (!pan && (event.button !== 0 || event.target.closest("button")))) return;
      event.preventDefault();
      track.setPointerCapture?.(event.pointerId);
      track.focus({ preventScroll: true });
      const at = secondsAt(event.clientX);
      const edge = event.target.dataset.edge;
      const scrub = !pan && !moving && !event.shiftKey && ruler.contains(event.target);
      const anchor = edge ? rangeBounds()[edge === "start" ? "endSec" : "startSec"] :
        event.shiftKey ? selection?.anchor ?? cursor() : at;
      drag = { id: event.pointerId, x: event.clientX, pan, scrub, anchor, before: selection, stringNumber: staffString(event),
        selecting: !moving && supportsClips() && (edge || event.shiftKey) };
      if (pan) track.classList.add("panning");
      if (scrub) {
        scrubbing = true;
        seek.value = at;
        moveHeads();
      }
    });

    track.addEventListener("pointermove", event => {
      const row = !drag && ready() && staffString(event);
      ghost.hidden = !row;
      if (row) {
        ghost.style.left = percent(snap(secondsAt(event.clientX)));
        ghost.style.top = staff.offsetTop + (row - 0.5) / strings.length * staff.offsetHeight + "px";
      }
      if (moving && !drag?.pan) {
        destination = secondsAt(event.clientX);
        renderRange();
      }
      if (!drag || drag.id !== event.pointerId) return;
      if (drag.scrub) {
        seek.value = secondsAt(event.clientX);
        moveHeads();
      } else if (drag.pan) {
        panBy(drag.x - event.clientX);
        drag.x = event.clientX;
      } else if (!moving && supportsClips() && (drag.selecting || Math.abs(drag.x - event.clientX) >= 3)) {
        drag.selecting = true;
        const rect = scroll.getBoundingClientRect();
        if (event.clientX < rect.left + gutter.offsetWidth) panBy(-16);
        else if (event.clientX > rect.right) panBy(16);
        setRange(drag.anchor, secondsAt(event.clientX));
      }
    });

    track.addEventListener("pointerup", event => {
      if (!drag || drag.id !== event.pointerId) return;
      const { pan, scrub, selecting, anchor, x, stringNumber } = drag;
      drag = null;
      track.classList.remove("panning");
      if (pan) return;
      const at = secondsAt(event.clientX);
      if (moving) return placeClip(at);
      if (scrub) {
        scrubbing = false;
        seekTo(at);
        return;
      }
      if (selecting || (supportsClips() && Math.abs(x - event.clientX) >= 3)) {
        setRange(anchor, at);
        announce(byId("rangeHint").textContent);
      } else {
        setRange(0, 0);
        if (stringNumber) insertAt(at, stringNumber);
        else seekTo(at);
      }
    });
    track.addEventListener("lostpointercapture", () => {
      if (!drag) return;
      selection = drag.before;
      if (drag.scrub) {
        scrubbing = false;
        moveHeads();
      }
      drag = null;
      track.classList.remove("panning");
      renderRange();
    });
    track.addEventListener("dblclick", event => {
      if (!ready() || !supportsClips() || !timelineWidth || event.target.closest("button") || ruler.contains(event.target) || staff.contains(event.target)) return;
      const at = secondsAt(event.clientX);
      const boundaries = [0, ...take.splits, take.durationSec];
      const end = boundaries.findIndex(s => s > at);
      if (end > 0) setRange(boundaries[end - 1], boundaries[end]);
    });
    byId("rangeClear").addEventListener("click", clearRange);
    byId("zoomRange").addEventListener("click", zoomToSelection);
    replay.addEventListener("click", playFromSelection);
    byId("prevNote").addEventListener("click", () => selectNote(notes[notes.indexOf(selected) - 1]));
    byId("nextNote").addEventListener("click", () => selectNote(notes[notes.indexOf(selected) + 1]));
    if (/Mac|iPad|iPhone/.test(navigator.platform)) {
      for (const key of shortcutDialog.querySelectorAll("dd")) {
        key.textContent = key.textContent.replaceAll("Ctrl", "Cmd").replaceAll("Alt", "Option");
      }
    }
    byId("showKeys").addEventListener("click", () => shortcutDialog.showModal());
    byId("closeKeys").addEventListener("click", () => shortcutDialog.close());
    byId("clipMove").addEventListener("click", () => {
      moving = !moving;
      destination = cursor();
      renderRange();
      if (moving) {
        track.focus({ preventScroll: true });
        announce(byId("rangeHint").textContent);
      }
    });
    for (const [id, action] of Object.entries({ clipCut: "cut", clipCopy: "copy", clipTrim: "trim", clipDelete: "deleteRange" })) {
      byId(id).addEventListener("click", () => command(action, rangeBounds()));
    }
    byId("clipSplit").addEventListener("click", () => command("split", { seconds: cursor() }));
    byId("clipPaste").addEventListener("click", () => command("paste", { seconds: cursor() }));

    function shortcuts(event) {
      if (event.defaultPrevented || event.isComposing || state.audioIo.open || document.querySelector("dialog[open]")) return;
      const fileKey = event.key.toLowerCase();
      if ((event.ctrlKey || event.metaKey) && !event.altKey && (fileKey === "s" || (fileKey === "o" && !event.shiftKey))) {
        event.preventDefault();
        if (!event.repeat) requestProject(fileKey === "o" ? "open" : event.shiftKey ? "saveAll" : "save");
        return;
      }
      if (projectAction) return;
      const editing = event.target.closest?.("input, select, textarea, [contenteditable], [role=spinbutton]");
      if (editing && !(event.target === seek && event.key === " ")) return;
      const tab = state.activeWorkspace === "tablature";
      if (!tab && state.activeWorkspace !== "record") return;
      const key = event.key;
      const modifier = event.metaKey || event.ctrlKey;
      const plain = !modifier && !event.shiftKey && !event.altKey;
      const onButton = event.target.closest?.("button:not([role=tab])") && !staff.contains(event.target) &&
        event.target.matches(":focus-visible");
      const direction = key === "ArrowLeft" ? -1 : key === "ArrowRight" ? 1 : 0;
      const step = direction * (event.altKey ? 0.01 : 0.1);
      const letter = key.toLowerCase();
      if (playback?.shortcut(event)) return;
      let run;
      if (plain && letter === "m") run = () => byId("takeClick").click();
      else if (plain && letter === "r" && (!tab || take.phase === "recording") && !byId("takeRecord").hidden) {
        run = () => byId("takeRecord").click();
      } else if (!ready()) return;
      else if (key === "?" && !modifier && !event.altKey) run = () => shortcutDialog.showModal();
      else if (plain && key === " " && !onButton) run = () => byId("takePlay").click();
      else if (event.shiftKey && !modifier && !event.altKey && key === " " && !replay.hidden) run = playFromSelection;
      else if (plain && letter === "z" && selection) run = zoomToSelection;
      else if (!modifier && !event.altKey && ["+", "=", "-"].includes(key)) run = () => zoomBy(key === "-" ? 1 / 1.5 : 1.5);
      else if (plain && letter === "f") run = () => layoutTimeline(1);
      else if (plain && key === "Escape" && selection) run = clearRange;
      else if (moving && plain && key === "Enter") run = () => placeClip(destination);
      else if (moving && !modifier && (direction || key === "Home" || key === "End")) {
        run = () => {
          destination = direction ? clamp(destination + step, 0, take.durationSec) : key === "Home" ? 0 : take.durationSec;
          reveal(destination);
          renderRange();
          announce(byId("rangeHint").textContent);
        };
      } else if (plain && key === "Home") run = () => byId("takeStart").click();
      else if (plain && key === "End") run = () => seekTo(take.durationSec);
      else if (plain && letter === "g") run = () => map.focusBar();
      else if (plain && (key === "PageUp" || key === "PageDown")) run = () => map.page(key === "PageUp" ? -1 : 1);
      else if (modifier && !event.altKey && letter === "z") {
        run = () => byId(event.shiftKey ? "tabRedo" : "tabUndo").click();
      } else if (modifier && !event.altKey && letter === "y") run = () => byId("tabRedo").click();
      else if (supportsClips() && !modifier && event.shiftKey && direction) {
        run = () => {
          const end = clamp((selection?.end ?? cursor()) + step, 0, take.durationSec);
          setRange(selection?.anchor ?? cursor(), end);
          reveal(end);
          announce(byId("rangeHint").textContent);
        };
      } else if (supportsClips() && plain && letter === "s") run = () => byId("clipSplit").click();
      else if (supportsClips() && modifier && !event.altKey && !event.shiftKey && ["c", "x", "v", "a"].includes(letter)) {
        run = () => {
          if (letter === "a") setRange(0, take.durationSec);
          else byId({ c: "clipCopy", x: "clipCut", v: "clipPaste" }[letter]).click();
        };
      } else if (selection && plain && (key === "Delete" || key === "Backspace")) run = () => byId("clipDelete").click();
      else if (direction && !event.shiftKey && !modifier && (!tab || !selected || event.altKey || event.target === track)) {
        run = () => seekTo(cursor() + step);
      } else if (!tab) return;
      else if (selection && !direction && !["[", "]"].includes(key)) return;
      else if (plain && letter === "i") run = () => insertAt(cursor(), selected?.stringNumber || 1);
      else if (!selected) return;
      else if (event.shiftKey && !modifier && !event.altKey && letter === "m") {
        run = () => techniqueButtons.find(b => b.dataset.technique === "PM").click();
      }
      else if (plain && ["h", "p", "b", "/", "\\", "v", "x"].includes(letter)) {
        run = () => techniqueButtons.find(b => b.dataset.technique === (letter === "v" ? "~" : letter)).click();
      }
      else if (plain && (key === "[" || key === "]")) run = () => review(key === "]" ? 1 : -1);
      else if (plain && (key === "ArrowLeft" || key === "ArrowRight")) {
        run = () => {
          const visible = n => inView(n.onsetSec);
          const edge = !visible(selected) && (direction > 0 ? notes.find(visible) : notes.findLast(visible));
          selectNote(edge || notes[notes.indexOf(selected) + direction]);
        };
      } else if (plain && /^\d$/.test(key) && !dead(selected)) run = () => typeDigit(key);
      else if (plain && (key === "Delete" || key === "Backspace")) run = () => byId("tabDelete").click();
      else if (plain && key === "Escape" && digitTimer) run = cancelDigits;
      else if (event.shiftKey && !event.altKey && !modifier && !dead(selected) && (key === "ArrowUp" || key === "ArrowDown")) {
        run = () => edit({ stringNumber: selected.stringNumber, fret: selected.fret + (key === "ArrowUp" ? 1 : -1) });
      }
      else if (event.altKey && !modifier && !event.shiftKey && (key === "ArrowUp" || key === "ArrowDown")) {
        run = () => {
          const direction = key === "ArrowUp" ? -1 : 1;
          const option = voicings().filter(p => (p.stringNumber - selected.stringNumber) * direction > 0)
            .sort((a, b) => (a.stringNumber - b.stringNumber) * direction)[0];
          if (option) edit(option);
          else announce("No available string in that direction.");
        };
      }
      if (!run) return;
      event.preventDefault();
      if (!event.repeat || key === "ArrowLeft" || key === "ArrowRight") run();
    }

    durationField.addEventListener("change", () => {
      if (!selected || !durationField.value) return;
      const bpm = requests.findLast(request => request.action === "rhythm")?.fields.bpm ?? tempo();
      command("duration", { id: selected.id, durationSec: Number(durationField.value) * 60 / bpm });
    });

    for (const b of techniqueButtons) {
      b.addEventListener("click", () => {
        if (!selected) return;
        const pending = requests.findLast(r => r.action === "technique" && r.fields.id === selected.id);
        const current = pending?.fields.technique ?? selected.technique;
        const technique = b.dataset.technique === current ? "" : b.dataset.technique;
        command("technique", { id: selected.id, technique });
      });
    }

    function rhythm(change) {
      // A blur on the tempo field may have queued a change immediately before a click.
      const pending = requests.findLast(request => request.action === "rhythm")?.fields;
      command("rhythm", { bpm: tempo(), beatsPerBar: meter(), enabled: !!take.metronome, ...pending, ...change });
    }
    const bpmField = byId("takeBpm");
    bpmField.addEventListener("keydown", e => {
      if (e.key === "Escape") bpmField.value = tempo();
      if (e.key === "Enter" || e.key === "Escape") bpmField.blur();
    });
    bpmField.addEventListener("change", () => {
      const bpm = bpmField.value ? clamp(Math.round(Number(bpmField.value)), 30, 300) : tempo();
      bpmField.value = bpm;
      if (bpm !== tempo()) rhythm({ bpm });
    });
    byId("takeMeter").addEventListener("change", e => rhythm({ beatsPerBar: Number(e.target.value) }));
    byId("takeClick").addEventListener("click", () => {
      const enabled = !(requests.findLast(request => request.action === "rhythm")?.fields.enabled ?? take.metronome);
      rhythm({ enabled });
      announce(enabled ? "Metronome on during recording and playback." : "Metronome off.");
    });
    let taps = [];
    byId("takeTap").addEventListener("click", () => {
      const now = performance.now();
      if (now - taps.at(-1) > 2050) taps = [];
      if (now - taps.at(-1) < 180) return;
      taps = [...taps.slice(-4), now];
      if (taps.length === 1) return announce("Tap again to set the tempo.");
      const intervals = taps.slice(1).map((t, i) => t - taps[i]).sort((a, b) => a - b);
      const ms = (intervals[Math.floor(intervals.length / 2)] + intervals[Math.floor((intervals.length - 1) / 2)]) / 2;
      const bpm = clamp(Math.round(60000 / ms), 30, 300);
      rhythm({ bpm });
      announce(bpm + " beats per minute.");
    });
    byId("tabGrid").addEventListener("change", () => {
      if (!ready()) return;
      ghost.hidden = true;
      drawRuler(take.durationSec, timelineWidth);
      drawMap();
    });

    byId("takeInput").addEventListener("click", () => dom.checkInputBtn.click());
    byId("takeSetup").addEventListener("click", () => setWorkspace("calibrate"));
    stringSelect.addEventListener("change", () => {
      nextString = Number(stringSelect.value);
      refresh();
    });
    byId("takeRecord").addEventListener("click", () => {
      if (take.phase === "empty") {
        // Leave focus on the transport button as it changes to Stop.
        if (requests.some(request => request.action === "record")) return;
        stringSelect.disabled = true;
        const fields = media?.recordFields() || {};
        command("record", { ...(nextString ? { singleString: nextString } : {}),
          ...(webCamera ? webCamera.recordFields(fields) : fields) });
      } else if (take.phase === "recording") command("stop");
    });
    byId("takePlay").addEventListener("click", () => command(take.playing ? "pause" : "play"));
    byId("takeStart").addEventListener("click", () => seekTo(0));
    byId("takeRefresh").addEventListener("click", () => command("get"));
    byId("takeRetry").addEventListener("click", () => command("retry"));
    for (const button of closeButtons) button.addEventListener("click", () => {
      if (projectAction || exporting || requests.some(r => r.action === "selectTake" || r.action === "clear")) return;
      if (take.playing) command("pause");
      confirm.showModal();
    });
    byId("keepTake").addEventListener("click", () => confirm.close());
    byId("saveAndClose").addEventListener("click", () => {
      confirm.close();
      requestProject("save", true);
    });
    byId("discardTake").addEventListener("click", () => {
      confirm.close();
      command("clear");
    });
    byId("takeWav").addEventListener("click", () => saveTake("wav"));
    byId("tabMidi").addEventListener("click", () => saveTake("midi"));
    byId("tabPdf").addEventListener("click", () => pdfDialog.showModal());
    byId("pdfCancel").addEventListener("click", () => pdfDialog.close());
    byId("pdfForm").addEventListener("submit", event => {
      event.preventDefault();
      if (!event.currentTarget.reportValidity() || byId("tabPdf").disabled) return;
      pdfDialog.close();
      saveTake("pdf", {
        title: byId("pdfTitle").value.trim() || "Untitled",
        artist: byId("pdfArtist").value.trim(),
        bpm: Number(byId("pdfBpm").value),
        beatsPerBar: Number(byId("pdfBeats").value),
        showStaff: byId("pdfStaff").checked,
        keepLeadIn: byId("pdfLeadIn").checked
      });
    });
    byId("tabCopy").addEventListener("click", copyTab);
    byId("tabTextClose").addEventListener("click", () => textDialog.close());
    byId("tabRecord").addEventListener("click", () => setWorkspace("record"));
    byId("takeOpen").addEventListener("click", () => {
      setWorkspace("tablature");
      const focus = selected && inView(selected.onsetSec) && !selection
        ? staff.querySelector('[aria-pressed="true"]') : track;
      (focus || track).focus({ preventScroll: true });
    });
    seek.addEventListener("input", () => {
      scrubbing = true;
      moveHeads();
    });
    seek.addEventListener("change", () => {
      scrubbing = false;
      command("seek", { seconds: Number(seek.value) });
    });
    seek.addEventListener("pointercancel", () => {
      scrubbing = false;
      moveHeads();
    });
    byId("tabReview").addEventListener("click", () => review(1));
    byId("tabUndo").addEventListener("click", () => command("undo"));
    byId("tabRedo").addEventListener("click", () => command("redo"));
    byId("tabDelete").addEventListener("click", () => command("delete", { id: selected.id }));
    fretField.addEventListener("focus", () => {
      cancelDigits();
      fretField.select();
    });
    fretField.addEventListener("input", () => {
      if (!selected) return;
      const valid = /^\d{1,2}$/.test(fretField.value) && Number(fretField.value) <= 24;
      previewFret(valid ? Number(fretField.value) : selected.fret);
    });
    fretField.addEventListener("change", () => {
      if (selected) edit({ stringNumber: selected.stringNumber, fret: /^\d{1,2}$/.test(fretField.value) ? Number(fretField.value) : NaN });
    });
    fretField.addEventListener("keydown", event => {
      if (event.key === "Escape") {
        cancelDigits();
        inspectNote();
      }
      if (event.key === "Enter" || event.key === "Escape") staff.querySelector('[aria-pressed="true"]')?.focus();
    });
    window.addEventListener("keydown", shortcuts);
    // JUCE suppresses events while the WebView is hidden. The worker can
    // finish a transcription or reach the recording limit in that interval.
    document.addEventListener("visibilitychange", () => {
      if (!document.hidden) command("get");
    });
    byId("pdfBpm").value = tempo();
    byId("pdfBeats").value = meter();
    buildScore();
    return { update, refresh, active, updatePitch };
  }

  function bindWorkspaceControls() {
    dom.checkInputBtn.addEventListener("click", () => {
      setWorkspace("signal");
      document.getElementById("tab-signal").focus();
    });
    // Arrow keys follow the selected tab or radio, including dynamic audio choices.
    document.addEventListener("keydown", (event) => {
      const group = event.target.closest?.('[role="tablist"], [role="radiogroup"], .theme-switcher, .seg-toggle-group');
      if (!group || event.altKey || event.ctrlKey || event.metaKey) return;
      const items = Array.from(group.querySelectorAll("button:enabled"));
      const index = items.indexOf(event.target);
      if (index < 0) return;
      const next = { ArrowRight: index + 1, ArrowDown: index + 1, ArrowLeft: index - 1,
        ArrowUp: index - 1, Home: 0, End: items.length - 1 }[event.key];
      if (next === undefined) return;
      event.preventDefault();
      const item = items[(next + items.length) % items.length];
      item.click();
      item.focus();
    });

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

    window.addEventListener("keydown", (event) => {
      if (event.defaultPrevented || document.querySelector("dialog[open]")) return;
      if (event.key === "Escape" && state.audioIo.open) {
        event.preventDefault();
        setAudioPopoverOpen(false);
        if (dom.ioPopoverTrigger) dom.ioPopoverTrigger.focus();
        return;
      }
      if (state.activeWorkspace === "calibrate" && !state.audioIo.open && !dom.tunerFocus.hidden &&
          !event.altKey && !event.metaKey && !event.ctrlKey && !event.shiftKey && !event.repeat && !event.isComposing &&
          !event.target.closest?.("input, select, textarea, [contenteditable], [role=spinbutton]")) {
        const large = dom.workspaceViews.calibrate.classList.contains("tuner-only");
        if (event.key.toLowerCase() === "t" || (large && event.key === "Escape")) {
          event.preventDefault();
          setTunerFocus(!large);
          return;
        }
      }

      if (!(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) return;
      if (event.key === "Enter" && !event.repeat && state.activeWorkspace === "calibrate" &&
          !state.audioIo.open && !dom.calStartBtn.disabled && !dom.calStartBtn.hidden &&
          !event.target.closest?.("input, select, textarea, [contenteditable], [role=spinbutton]")) {
        event.preventDefault();
        startCalibrationSession();
        return;
      }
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

  function bindAudioIoPopover() {
    if (dom.ioPopoverTrigger) {
      dom.ioPopoverTrigger.addEventListener("click", (event) => {
        event.stopPropagation();
        setAudioPopoverOpen(!state.audioIo.open);
      });
    }

    if (dom.ioPopoverCloseBtn) {
      dom.ioPopoverCloseBtn.addEventListener("click", () => {
        setAudioPopoverOpen(false);
        if (dom.ioPopoverTrigger) dom.ioPopoverTrigger.focus();
      });
    }

    document.addEventListener("pointerdown", (event) => {
      if (!state.audioIo.open) return;
      const target = event.target;
      if (
        (dom.audioIoPopover && dom.audioIoPopover.contains(target)) ||
        (dom.ioPopoverTrigger && dom.ioPopoverTrigger.contains(target))
      ) {
        return;
      }
      setAudioPopoverOpen(false);
    });

    dom.ioDriverSelect.addEventListener("change", () => refreshAudioDevicesFromHost(dom.ioDriverSelect.value));
    for (const [select, field] of [[dom.ioInputDeviceSelect, "selectedInputDevice"],
      [dom.ioOutputDeviceSelect, "selectedOutputDevice"]]) {
      select.addEventListener("change", () => {
        state.audioIo[field] = select.value;
        state.audioIo.error = "";
        renderAudioIoPopover();
      });
    }
    for (const select of [dom.ioInputChannelSelect, dom.ioDawChannelSelect]) {
      select.addEventListener("change", () => { state.audioIo.selectedInputChannel = Number(select.value); });
    }
    dom.ioDawApplyBtn.addEventListener("click", submitAudioConfig);
    dom.ioLowLatencyBtn.addEventListener("click", () => {
      const size = lowLatencyBuffer(state.audioIo);
      const choice = dom.ioBufferSizeGroup.querySelector('[value="' + size + '"]');
      if (!choice || choice.disabled) return;
      choice.click();
      choice.focus();
      announce(size + " samples selected. Apply Audio I/O to use this buffer.");
    });
    dom.audioIoPopover.addEventListener("focusout", (event) => {
      if (event.relatedTarget && !dom.audioIoPopover.parentElement.contains(event.relatedTarget)) {
        setAudioPopoverOpen(false);
      }
    });

    if (dom.ioRefreshBtn) {
      dom.ioRefreshBtn.addEventListener("click", () => {
        refreshAudioDevicesFromHost();
      });
    }

    if (dom.ioApplyBtn) {
      dom.ioApplyBtn.addEventListener("click", () => {
        submitAudioConfig();
      });
    }
  }

  function bindCalibrationControls() {
    dom.calTraceSelect.addEventListener("change", () => {
      state.calibration.traceString = state.calibration.stringCount - Number(dom.calTraceSelect.value);
      renderHarmonicTelemetryHeader();
      renderHarmonicCanvas();
    });
    // 6-STR / 7-STR Toggle
    dom.calStringCountBtns.forEach((btn) => {
      btn.addEventListener("click", () => {
        const count = Number(btn.getAttribute("data-string-count"));
        setStringCount(count);
      });
    });

    // Tuning Preset Dropdown
    if (dom.calPresetSelect) {
      dom.calPresetSelect.addEventListener("change", () => {
        const val = dom.calPresetSelect.value;
        if (val && val !== "custom") {
          applyPresetChoice(val);
        }
      });
    }

    if (dom.calResetTuningBtn) {
      dom.calResetTuningBtn.addEventListener("click", () => {
        applyPresetChoice(state.calibration.presetId);
      });
    }

    // Draggable / Editable A4 Reference Pitch Control
    if (dom.calA4Control && dom.calA4Input && dom.calA4Readout) {
      let a4PointerId = null;
      let a4LastY = 0;
      let a4StartVal = state.calibration.referenceA4Hz;

      function enterA4EditMode() {
        if (isEditingA4 || state.calibration.isRunning || state.calibration.busy) return;
        isEditingA4 = true;
        dom.calA4Control.hidden = true;
        dom.calA4Input.hidden = false;
        dom.calA4Input.value = state.calibration.referenceA4Hz.toFixed(1);
        dom.calA4Input.focus();
        dom.calA4Input.select();
      }

      function exitA4EditMode(commit) {
        if (!isEditingA4) return;
        isEditingA4 = false;
        if (commit) {
          const parsed = parseFloat(dom.calA4Input.value);
          if (Number.isFinite(parsed)) {
            setReferenceA4Hz(parsed);
          }
        }
        dom.calA4Input.hidden = true;
        dom.calA4Control.hidden = false;
      }

      dom.calA4Control.addEventListener("pointerdown", (event) => {
        if (isEditingA4 || state.calibration.isRunning || state.calibration.busy || event.button !== 0) return;
        event.preventDefault();
        dom.calA4Control.focus();

        if (event.altKey) {
          setReferenceA4Hz(A4_DEFAULT_HZ);
          announce("Reference pitch reset to 440.0 Hz");
          return;
        }

        isDraggingA4 = true;
        a4PointerId = event.pointerId;
        a4LastY = event.clientY;
        a4StartVal = state.calibration.referenceA4Hz;
        dom.calA4Control.classList.add("is-dragging");
        if (typeof dom.calA4Control.setPointerCapture === "function") {
          dom.calA4Control.setPointerCapture(event.pointerId);
        }
      });

      dom.calA4Control.addEventListener("pointermove", (event) => {
        if (!isDraggingA4 || event.pointerId !== a4PointerId) return;
        const deltaY = a4LastY - event.clientY;
        a4LastY = event.clientY;
        const stepPerPx = event.shiftKey ? 0.05 : 0.2;
        a4StartVal = clamp(a4StartVal + deltaY * stepPerPx, A4_MIN_HZ, A4_MAX_HZ);
        setReferenceA4Hz(a4StartVal);
      });

      function finishA4Drag(event) {
        if (!isDraggingA4 || event.pointerId !== a4PointerId) return;
        isDraggingA4 = false;
        a4PointerId = null;
        dom.calA4Control.classList.remove("is-dragging");
        if (typeof dom.calA4Control.releasePointerCapture === "function") {
          try {
            dom.calA4Control.releasePointerCapture(event.pointerId);
          } catch (_) {}
        }
      }

      dom.calA4Control.addEventListener("pointerup", finishA4Drag);
      dom.calA4Control.addEventListener("pointercancel", finishA4Drag);

      dom.calA4Control.addEventListener("dblclick", (event) => {
        event.preventDefault();
        enterA4EditMode();
      });

      dom.calA4Control.addEventListener(
        "wheel",
        (event) => {
          if (isEditingA4 || state.calibration.isRunning || state.calibration.busy) return;
          event.preventDefault();
          const step = event.shiftKey ? 0.1 : 0.5;
          const dir = event.deltaY < 0 ? 1 : -1;
          setReferenceA4Hz(state.calibration.referenceA4Hz + dir * step);
        },
        { passive: false }
      );

      dom.calA4Control.addEventListener("keydown", (event) => {
        if (isEditingA4 || state.calibration.isRunning || state.calibration.busy) return;
        const step = event.shiftKey ? 0.1 : 0.5;
        if (event.key === "ArrowUp" || event.key === "ArrowRight") {
          event.preventDefault();
          setReferenceA4Hz(state.calibration.referenceA4Hz + step);
        } else if (event.key === "ArrowDown" || event.key === "ArrowLeft") {
          event.preventDefault();
          setReferenceA4Hz(state.calibration.referenceA4Hz - step);
        } else if (event.key === "Enter" || event.key === "F2") {
          event.preventDefault();
          enterA4EditMode();
        } else if (event.key === "0" || event.key === "Backspace") {
          event.preventDefault();
          setReferenceA4Hz(A4_DEFAULT_HZ);
        }
      });

      dom.calA4Input.addEventListener("keydown", (event) => {
        if (event.key === "Enter") {
          event.preventDefault();
          exitA4EditMode(true);
          dom.calA4Control.focus();
        } else if (event.key === "Escape") {
          event.preventDefault();
          exitA4EditMode(false);
          dom.calA4Control.focus();
        }
      });

      dom.calA4Input.addEventListener("blur", () => {
        exitA4EditMode(true);
      });
    }

    // Scale length, pickup position and 12th-fret check
    if (dom.calScaleSelect) {
      dom.calScaleSelect.addEventListener("change", () => {
        const mm = parseFloat(dom.calScaleSelect.value);
        if (Number.isFinite(mm)) {
          state.calibration.scaleLengthMm = mm;
          resetMeasurements();
        }
      });
    }

    if (dom.calPickupSelect) {
      dom.calPickupSelect.addEventListener("change", () => {
        state.calibration.pickupLabel = dom.calPickupSelect.value;
        resetMeasurements();
      });
    }

    if (dom.calFret12Toggle) {
      dom.calFret12Toggle.addEventListener("click", () => {
        state.calibration.enableFret12Pass = !state.calibration.enableFret12Pass;
        resetMeasurements();
        announce("12th-fret check " + (state.calibration.enableFret12Pass ? "enabled" : "disabled"));
      });
    }

    dom.calDiscardBtn.addEventListener("click", () => {
      runCalibrationCommand(() => bridge.getCalibrationState(), "Could not restore the previous setup.");
    });

    // Session Action Buttons
    dom.tunerFocus.addEventListener("click", () => {
      setTunerFocus(!dom.workspaceViews.calibrate.classList.contains("tuner-only"));
    });
    if (dom.calStartBtn) {
      dom.calStartBtn.addEventListener("click", () => {
        startCalibrationSession();
      });
    }

    if (dom.calCancelBtn) {
      dom.calCancelBtn.addEventListener("click", () => {
        cancelCalibrationSession();
      });
    }

    if (dom.calSkipNoiseBtn) {
      dom.calSkipNoiseBtn.addEventListener("click", () => {
        skipNoiseFloorStep();
      });
    }

    if (dom.calRetryStringBtn) {
      dom.calRetryStringBtn.addEventListener("click", () => {
        retryActiveCalibrationString();
      });
    }

    if (dom.calPreviewPluckBtn) {
      dom.calPreviewPluckBtn.addEventListener("click", () => {
        triggerPreviewPluck();
      });
    }

    // Instrument Name & Saved Profiles Footer
    if (dom.calInstrumentNameInput) {
      dom.calInstrumentNameInput.addEventListener("input", () => {
        state.calibration.instrumentName = dom.calInstrumentNameInput.value;
        state.calibration.nameEdited = true;
        renderCalibrationRailAndFooter();
        setSaveFeedback("", "");
      });
    }

    if (dom.calSaveProfileBtn) {
      dom.calSaveProfileBtn.addEventListener("click", () => {
        saveGuitarProfile();
      });
    }

    if (dom.calSavedProfileSelect) {
      dom.calSavedProfileSelect.addEventListener("change", () => {
        const id = dom.calSavedProfileSelect.value;
        if (id) loadGuitarProfile(id);
      });
    }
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
        } catch (_) {}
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
        announce("Input monitor " + (next ? "enabled" : "muted"));
      });
    }
  }

  function bindResizeObservers() {
    const onResize = () => {
      if (state.activeWorkspace === "calibrate") {
        renderHarmonicCanvas();
        drawStrobeCanvas(0);
      }
    };

    window.addEventListener("resize", onResize);

    if (typeof window.ResizeObserver === "function" && dom.calHarmonicCanvas && dom.calHarmonicCanvas.parentElement) {
      const ro = new ResizeObserver(() => {
        onResize();
      });
      ro.observe(dom.calHarmonicCanvas.parentElement);
    }

    if (typeof window.matchMedia === "function") {
      const mq = window.matchMedia("(prefers-reduced-motion: reduce)");
      tunerAnim.reducedMotion = mq.matches;
      if (typeof mq.addEventListener === "function") {
        mq.addEventListener("change", (e) => {
          tunerAnim.reducedMotion = e.matches;
        });
      }
    }
  }

  /* ------------------------------------------------------------------------
     BOOTSTRAP & NATIVE HYDRATION
     ------------------------------------------------------------------------ */
  function hydrateFromNativeHost() {
    if (!bridge.isAvailable()) {
      state.nativeConnected = false;
      state.hostMode = "preview";
      loadPreviewProfilesFromStorage();
      renderHostAndRuntimeMode();
      renderTelemetry();
      renderAllCalibration();
      return;
    }

    state.nativeConnected = true;
    state.hostMode = "standalone";
    renderCalibrationStatusDot();

    bridge.on("telemetry", (payload) => {
      applyTelemetry(payload);
    });

    bridge.on("state", (payload) => {
      applyNativeState(payload);
    });

    bridge.on("calibration", (payload) => {
      applyCalibrationPayload(payload);
    });

    renderHostAndRuntimeMode();

    bridge
      .getInitialState()
      .then((initial) => {
        if (initial && typeof initial === "object") {
          applyNativeState(initial);
          if (initial.take && state.hostMode === "standalone") {
            takeStudio = createTakeStudio(initial.take, initial.media);
            document.getElementById("takeMonitor").addEventListener("click", () => dom.tapBMonitorBtn.click());
            renderHostAndRuntimeMode();
            bridge.on("take", takeStudio.update);
            takeStudio.refresh();
            renderCalibrationTunerReadouts();
          }
        } else {
          renderHostAndRuntimeMode();
          renderTelemetry();
        }
      })
      .catch(() => {
        renderHostAndRuntimeMode();
        renderTelemetry();
      });

    bridge
      .getCalibrationState()
      .then((calState) => {
        if (calState && typeof calState === "object") {
          applyCalibrationPayload(calState);
        }
      })
      .catch(() => {});

    refreshCalibrationProfilesList();
  }

  function init() {
    cacheDom();
    state.theme = readSavedTheme();
    refreshCanvasTokens();

    buildTopbarMeterSegments();
    buildTapAMeterSegments();
    buildTrimKnobTicks();
    buildCalNeedleTicks();

    bindWorkspaceControls();
    bindThemeSwitcher();
    bindAudioIoPopover();
    bindCalibrationControls();
    bindInputTrimKnob();
    bindHardwareSwitches();
    bindResizeObservers();

    renderTheme();
    renderWorkspaceTabs();
    renderInputTrim();
    renderDcFilter();
    renderAllCalibration();
    renderHostAndRuntimeMode();
    renderTelemetry();

    hydrateFromNativeHost();

    // Clean read/write hook for native diagnostics and automated UI inspection
    window.ChoralimUI = {
      getState: () => Object.assign({}, state),
      setTheme: (theme) => setTheme(theme, true),
      setWorkspace: (workspace) => setWorkspace(workspace),
      applyState: (payload) => applyNativeState(payload),
      applyTelemetry: (payload) => applyTelemetry(payload),
      applyCalibration: (payload) => applyCalibrationPayload(payload),
      openAudioIo: (open) => setAudioPopoverOpen(open !== false),
      triggerPreviewPluck: () => triggerPreviewPluck()
    };
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
