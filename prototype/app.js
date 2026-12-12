/* ==========================================================================
   CHORALIM STUDIO PROTOTYPE — Interactive Audio, Calibration, DSP & Tab Engine
   Zero build step · Pure Vanilla JS + Web Audio API + HTML5 Canvas
   ========================================================================== */

(() => {
  'use strict';

  /* -------------------- MUSIC THEORY & TUNING CONSTANTS -------------------- */
  const NOTE_NAMES = ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B'];

  function midiToNoteName(midi) {
    const note = NOTE_NAMES[((midi % 12) + 12) % 12];
    const octave = Math.floor(midi / 12) - 1;
    return `${note}${octave}`;
  }

  function midiToShortLabel(midi, isHighE = false) {
    const note = NOTE_NAMES[((midi % 12) + 12) % 12];
    if (isHighE && note === 'E') return 'e';
    return note;
  }

  function midiToFreq(midi) {
    return 440 * Math.pow(2, (midi - 69) / 12);
  }

  function freqToMidiFloat(freq) {
    return 69 + 12 * Math.log2(freq / 440);
  }

  // String index 0 = highest pitched string (String 1), index N-1 = lowest string
  const TUNING_PRESETS = {
    e_standard:   { name: 'E Standard',       strings: 6, midis: [64, 59, 55, 50, 45, 40] },
    drop_d:       { name: 'Drop D',           strings: 6, midis: [64, 59, 55, 50, 45, 38] },
    eb_standard:  { name: 'Eb Standard',      strings: 6, midis: [63, 58, 54, 49, 44, 39] },
    dadgad:       { name: 'DADGAD',           strings: 6, midis: [62, 57, 55, 50, 45, 38] },
    b_standard_7: { name: 'B Standard (7-Str)', strings: 7, midis: [64, 59, 55, 50, 45, 40, 35] },
    drop_a_7:     { name: 'Drop A (7-Str)',   strings: 7, midis: [64, 59, 55, 50, 45, 40, 33] }
  };

  const STRING_GAUGES = ['.010', '.013', '.017', '.026w', '.036w', '.046w', '.059w'];
  const STRING_BASE_B = [0.64e-4, 0.78e-4, 0.96e-4, 1.32e-4, 1.58e-4, 1.84e-4, 2.28e-4];

  const AUDIO_SOURCES = {
    scarlett: { label: 'Scarlett 2i2 · Inst 1', telemetry: '48 kHz · 64 smpl · 3.8 ms', isMic: false },
    apollo:   { label: 'Apollo Twin X · Hi-Z',  telemetry: '48 kHz · 32 smpl · 2.4 ms', isMic: false },
    sm57:     { label: 'Shure SM57 · Mic Pre',  telemetry: '48 kHz · 64 smpl · 4.1 ms', isMic: true  }
  };

  /* -------------------- DEMO TAKES (64 16th-note steps = 4 bars) -------------------- */
  // Each note: { id, step (0..63), stringIdx (0..N-1), fret, tech, conf }
  const DEMO_TAKES = {
    mayer: {
      title: 'Take 01 · Neo-Soul Clean (Mayer Style)',
      preset: 'e_standard',
      bpm: 88,
      notes: [
        // Bar 1 — E major / C#m9 expressive opening
        { step: 0,  stringIdx: 5, fret: 0,  tech: '',  conf: 99 },
        { step: 2,  stringIdx: 3, fret: 6,  tech: '/', conf: 98 },
        { step: 4,  stringIdx: 2, fret: 4,  tech: 'h', conf: 97 },
        { step: 6,  stringIdx: 2, fret: 6,  tech: '',  conf: 98 },
        { step: 8,  stringIdx: 1, fret: 5,  tech: '',  conf: 84 }, // Ambiguous alt-pos candidate! (E4: Str 2 F5 vs Str 3 F9 / Str 1 F0)
        { step: 10, stringIdx: 2, fret: 6,  tech: 'p', conf: 96 },
        { step: 12, stringIdx: 2, fret: 4,  tech: '~', conf: 99 },
        { step: 14, stringIdx: 3, fret: 6,  tech: '',  conf: 98 },
        // Bar 2 — Double-stop & bend
        { step: 16, stringIdx: 4, fret: 4,  tech: '',  conf: 99 },
        { step: 18, stringIdx: 2, fret: 4,  tech: '',  conf: 97 },
        { step: 18, stringIdx: 1, fret: 5,  tech: '',  conf: 96 },
        { step: 22, stringIdx: 2, fret: 6,  tech: 'b', conf: 95 },
        { step: 24, stringIdx: 1, fret: 7,  tech: '',  conf: 98 },
        { step: 26, stringIdx: 0, fret: 4,  tech: 'h', conf: 99 },
        { step: 28, stringIdx: 0, fret: 7,  tech: '~', conf: 98 },
        { step: 30, stringIdx: 1, fret: 5,  tech: '',  conf: 97 },
        // Bar 3 — Warm Aadd9 movement
        { step: 32, stringIdx: 4, fret: 0,  tech: '',  conf: 99 },
        { step: 34, stringIdx: 3, fret: 7,  tech: '',  conf: 97 },
        { step: 36, stringIdx: 2, fret: 6,  tech: '/', conf: 98 },
        { step: 38, stringIdx: 2, fret: 8,  tech: '',  conf: 87 }, // Ambiguous alt-pos candidate! (Eb4/D#4: Str 3 F8 vs Str 2 F4)
        { step: 40, stringIdx: 1, fret: 7,  tech: 'h', conf: 98 },
        { step: 42, stringIdx: 1, fret: 9,  tech: 'p', conf: 97 },
        { step: 44, stringIdx: 1, fret: 7,  tech: '',  conf: 99 },
        { step: 46, stringIdx: 2, fret: 6,  tech: '',  conf: 98 },
        // Bar 4 — Resolution to E major
        { step: 48, stringIdx: 5, fret: 0,  tech: '',  conf: 99 },
        { step: 48, stringIdx: 3, fret: 2,  tech: '',  conf: 98 },
        { step: 50, stringIdx: 2, fret: 1,  tech: 'h', conf: 99 },
        { step: 52, stringIdx: 2, fret: 4,  tech: '/', conf: 97 },
        { step: 56, stringIdx: 1, fret: 5,  tech: '~', conf: 99 },
        { step: 56, stringIdx: 0, fret: 4,  tech: '~', conf: 98 },
        { step: 60, stringIdx: 3, fret: 6,  tech: '',  conf: 99 }
      ]
    },
    blues: {
      title: 'Take 02 · Blues Double-Stops',
      preset: 'e_standard',
      bpm: 94,
      notes: [
        // Bar 1 — A blues pocket
        { step: 0,  stringIdx: 5, fret: 5,  tech: '',  conf: 99 },
        { step: 3,  stringIdx: 3, fret: 5,  tech: 'h', conf: 98 },
        { step: 4,  stringIdx: 3, fret: 7,  tech: '',  conf: 99 },
        { step: 6,  stringIdx: 2, fret: 5,  tech: '',  conf: 97 },
        { step: 6,  stringIdx: 1, fret: 5,  tech: '',  conf: 96 },
        { step: 10, stringIdx: 2, fret: 7,  tech: 'b', conf: 95 },
        { step: 12, stringIdx: 1, fret: 5,  tech: '~', conf: 99 },
        { step: 14, stringIdx: 2, fret: 5,  tech: '',  conf: 98 },
        // Bar 2 — Classic double-stop slide
        { step: 16, stringIdx: 3, fret: 7,  tech: '',  conf: 99 },
        { step: 18, stringIdx: 2, fret: 7,  tech: '/', conf: 97 },
        { step: 18, stringIdx: 1, fret: 8,  tech: '/', conf: 96 },
        { step: 22, stringIdx: 2, fret: 9,  tech: '',  conf: 85 }, // Alt pos candidate
        { step: 22, stringIdx: 1, fret: 10, tech: '',  conf: 97 },
        { step: 26, stringIdx: 0, fret: 8,  tech: 'b', conf: 98 },
        { step: 28, stringIdx: 1, fret: 8,  tech: 'p', conf: 98 },
        { step: 30, stringIdx: 1, fret: 5,  tech: '~', conf: 99 },
        // Bar 3 — D9 turnaround feel
        { step: 32, stringIdx: 4, fret: 5,  tech: '',  conf: 99 },
        { step: 34, stringIdx: 3, fret: 4,  tech: '',  conf: 98 },
        { step: 36, stringIdx: 2, fret: 5,  tech: '',  conf: 97 },
        { step: 36, stringIdx: 1, fret: 5,  tech: '',  conf: 97 },
        { step: 40, stringIdx: 2, fret: 7,  tech: 'b', conf: 96 },
        { step: 42, stringIdx: 1, fret: 8,  tech: '',  conf: 86 }, // Alt pos candidate
        { step: 44, stringIdx: 2, fret: 5,  tech: 'h', conf: 99 },
        { step: 46, stringIdx: 3, fret: 7,  tech: '',  conf: 99 },
        // Bar 4 — E7 -> A7 finish
        { step: 48, stringIdx: 5, fret: 0,  tech: '',  conf: 99 },
        { step: 50, stringIdx: 3, fret: 6,  tech: '/', conf: 98 },
        { step: 52, stringIdx: 2, fret: 7,  tech: '',  conf: 99 },
        { step: 54, stringIdx: 1, fret: 5,  tech: '',  conf: 98 },
        { step: 56, stringIdx: 5, fret: 5,  tech: '',  conf: 99 },
        { step: 56, stringIdx: 3, fret: 5,  tech: '',  conf: 98 },
        { step: 56, stringIdx: 2, fret: 6,  tech: '~', conf: 99 }
      ]
    },
    prog7: {
      title: 'Take 03 · 7-String Prog Riff',
      preset: 'b_standard_7',
      bpm: 118,
      notes: [
        // Bar 1 — Syncopated low B1 palm mutes + octave stab
        { step: 0,  stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 2,  stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 3,  stringIdx: 6, fret: 3,  tech: 'h',  conf: 98 },
        { step: 4,  stringIdx: 4, fret: 2,  tech: '',   conf: 97 },
        { step: 6,  stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 8,  stringIdx: 5, fret: 2,  tech: '/',  conf: 98 },
        { step: 10, stringIdx: 4, fret: 4,  tech: '',   conf: 83 }, // Alt pos candidate
        { step: 12, stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 14, stringIdx: 6, fret: 5,  tech: 'h',  conf: 98 },
        { step: 15, stringIdx: 6, fret: 7,  tech: '',   conf: 97 },
        // Bar 2 — Clean atmospheric arpeggio over 7 strings
        { step: 16, stringIdx: 6, fret: 3,  tech: '',   conf: 99 },
        { step: 18, stringIdx: 5, fret: 5,  tech: '',   conf: 98 },
        { step: 20, stringIdx: 4, fret: 4,  tech: '',   conf: 98 },
        { step: 22, stringIdx: 2, fret: 7,  tech: '',   conf: 96 },
        { step: 24, stringIdx: 1, fret: 7,  tech: 'h',  conf: 97 },
        { step: 26, stringIdx: 1, fret: 10, tech: 'p',  conf: 98 },
        { step: 28, stringIdx: 2, fret: 7,  tech: '~',  conf: 99 },
        { step: 30, stringIdx: 3, fret: 9,  tech: '',   conf: 86 }, // Alt pos candidate
        // Bar 3 — Tight djent/prog groove
        { step: 32, stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 34, stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 36, stringIdx: 6, fret: 7,  tech: '',   conf: 98 },
        { step: 38, stringIdx: 6, fret: 0,  tech: 'PM', conf: 99 },
        { step: 40, stringIdx: 5, fret: 5,  tech: 'h',  conf: 98 },
        { step: 42, stringIdx: 5, fret: 7,  tech: '/',  conf: 98 },
        { step: 44, stringIdx: 3, fret: 7,  tech: '',   conf: 97 },
        { step: 46, stringIdx: 2, fret: 9,  tech: '',   conf: 97 },
        // Bar 4 — Resolving chordal ring-out
        { step: 48, stringIdx: 6, fret: 0,  tech: '',   conf: 99 },
        { step: 48, stringIdx: 5, fret: 2,  tech: '',   conf: 99 },
        { step: 50, stringIdx: 4, fret: 4,  tech: '',   conf: 98 },
        { step: 52, stringIdx: 2, fret: 6,  tech: '/',  conf: 98 },
        { step: 56, stringIdx: 1, fret: 7,  tech: '~',  conf: 99 },
        { step: 60, stringIdx: 0, fret: 7,  tech: '~',  conf: 99 }
      ]
    }
  };

  /* -------------------- VST3 / AU PLUGIN CATALOG -------------------- */
  const PLUGIN_CATALOG = [
    {
      uid: 'plini',
      vendor: 'NEURAL DSP',
      name: 'Archetype: Plini X',
      category: 'Amp Suite · Boutique Clean & Lead',
      format: 'VST3',
      dspType: 'drive',
      knobs: [
        { key: 'drive', label: 'DRIVE', min: 0, max: 10, value: 4.5, def: 4.5 },
        { key: 'tone',  label: 'BRIGHT', min: 0, max: 10, value: 6.2, def: 6.2 }
      ]
    },
    {
      uid: 'gojira',
      vendor: 'NEURAL DSP',
      name: 'Archetype: Gojira X',
      category: 'Amp Suite · High-Gain Modern',
      format: 'VST3',
      dspType: 'highgain',
      knobs: [
        { key: 'drive', label: 'GAIN', min: 0, max: 10, value: 7.4, def: 7.4 },
        { key: 'tight', label: 'TIGHT', min: 0, max: 10, value: 6.8, def: 6.8 }
      ]
    },
    {
      uid: 'proq3',
      vendor: 'FABFILTER',
      name: 'Pro-Q 3',
      category: 'Dynamic Mastering EQ',
      format: 'VST3',
      dspType: 'eq',
      knobs: [
        { key: 'air',  label: 'AIR 8K', min: -6, max: 6, value: 2.2, def: 0 },
        { key: 'low',  label: 'HPF CUT', min: 0, max: 10, value: 3.5, def: 3.5 }
      ]
    },
    {
      uid: 'helix',
      vendor: 'LINE 6',
      name: 'Helix Native',
      category: 'Multi-FX & Amp Modeler',
      format: 'AU / VST3',
      dspType: 'drive',
      knobs: [
        { key: 'drive', label: 'COMP', min: 0, max: 10, value: 4.0, def: 4.0 },
        { key: 'tone',  label: 'PRES', min: 0, max: 10, value: 5.5, def: 5.5 }
      ]
    },
    {
      uid: 'valhalla',
      vendor: 'VALHALLA DSP',
      name: 'Valhalla VintageVerb',
      category: 'Algorithmic Concert Reverb',
      format: 'VST3',
      dspType: 'reverb',
      knobs: [
        { key: 'mix',   label: 'MIX', min: 0, max: 100, value: 28, def: 28 },
        { key: 'decay', label: 'DECAY', min: 0, max: 10, value: 4.6, def: 4.6 }
      ]
    }
  ];

  const MAYER_PRESETS = {
    slow_dancing: {
      label: 'Slow Dancing Clean',
      ampModel: 'smooth',
      gain: 3.6, bass: 5.8, mid: 6.4, treble: 5.4, presence: 5.8, master: 7.2,
      boost: 2.8, reverbMix: 34, reverbDecay: 4.8
    },
    gravity_edge: {
      label: 'Gravity Edge',
      ampModel: 'headroom',
      gain: 5.2, bass: 5.2, mid: 7.1, treble: 6.0, presence: 6.5, master: 7.6,
      boost: 5.4, reverbMix: 28, reverbDecay: 4.2
    },
    bold_as_drive: {
      label: 'Bold As Drive',
      ampModel: 'sig83',
      gain: 7.4, bass: 6.2, mid: 7.6, treble: 6.4, presence: 6.8, master: 7.0,
      boost: 7.2, reverbMix: 22, reverbDecay: 3.4
    }
  };

  /* -------------------- APPLICATION STATE -------------------- */
  let nextNoteId = 1;

  const state = {
    workspace: 'calibrate',
    audioSource: 'scarlett',
    inputGainDb: 6.0,
    liveInputActive: false,
    acousticMicMode: false,

    stringCount: 6,
    tuningPreset: 'e_standard',
    tuningMidis: [...TUNING_PRESETS.e_standard.midis],
    selectedCalString: 5, // Low E2 initially selected
    calibratedStrings: new Set([0, 1, 2, 3, 4, 5]), // Pre-calibrated baseline so app feels alive; Reset clears it
    measuredB: [...STRING_BASE_B],
    isAutoCalibrating: false,

    tuner: {
      noteName: 'E2',
      stringIdx: 5,
      measuredHz: 82.41,
      targetHz: 82.41,
      cents: -0.3,
      displayCents: -0.3,
      locked: true,
      lastPluckTime: 0,
      activeB: 1.84e-4
    },

    // Signal Chain State
    auditionPath: 'amp', // 'amp' | 'dry'
    mayerPreset: 'slow_dancing',
    plugins: [
      {
        id: 'slot_boost',
        type: 'pedal',
        slotTag: 'SLOT 01 · PRE-FX',
        vendor: 'CHORALIM PEDALBOARD',
        name: 'Justa Boost',
        bypassed: false,
        removable: false,
        params: { boost: 2.8, tone: 5.6 }
      },
      {
        id: 'slot_mayer',
        type: 'amp',
        slotTag: 'SLOT 02 · AMP SIM (VST3)',
        vendor: 'NEURAL DSP',
        name: 'Archetype: John Mayer X',
        bypassed: false,
        removable: false,
        ampModel: 'smooth', // 'smooth' | 'headroom' | 'sig83'
        params: { gain: 3.6, bass: 5.8, mid: 6.4, treble: 5.4, presence: 5.8, master: 7.2 }
      },
      {
        id: 'slot_plate',
        type: 'reverb',
        slotTag: 'SLOT 03 · POST-FX',
        vendor: 'CHORALIM STUDIO FX',
        name: 'Studio Plate Reverb',
        bypassed: false,
        removable: false,
        params: { mix: 34, decay: 4.8 }
      }
    ],

    // Record & Tab State
    currentTakeKey: 'mayer',
    bpm: 88,
    loop: true,
    metronome: false,
    isPlaying: false,
    isRecording: false,
    punchMode: false,
    punchBar: 2, // 0-indexed (Bar 3)
    playheadStep: 0,
    notes: [],
    selectedNoteId: null,
    digitBuffer: '',
    digitTimer: null,
    activeFretHighlights: [], // [{ stringIdx, fret, expireAt }]
    waveformPeaks: new Array(192).fill(0.08),
    exportFormat: 'ascii'
  };

  /* -------------------- WEB AUDIO GUITAR & DSP ENGINE -------------------- */
  class ChoralimAudioEngine {
    constructor() {
      this.ctx = null;
      this.initialized = false;
      this.diAnalyser = null;
      this.masterAnalyser = null;
      this.liveStream = null;
      this.liveSource = null;
      this.liveAnalyser = null;

      // DSP Nodes
      this.inputGain = null;
      this.dryTapGain = null;
      this.ampPathGain = null;
      this.boostGain = null;
      this.preDriveGain = null;
      this.tubeShaper = null;
      this.bassFilter = null;
      this.midFilter = null;
      this.trebleFilter = null;
      this.presenceFilter = null;
      this.ampMasterGain = null;
      this.reverbDry = null;
      this.reverbWet = null;
      this.reverbConvolver = null;
      this.masterOut = null;

      this.peakHold = 0;
      this.peakDisplay = 0;
      this.clipUntil = 0;
      this.lastDecaySetting = 4.8;
    }

    ensureContext() {
      if (this.initialized) {
        if (this.ctx.state === 'suspended') this.ctx.resume();
        return;
      }
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      this.ctx = new AudioCtx();

      this.inputGain = this.ctx.createGain();
      this.diAnalyser = this.ctx.createAnalyser();
      this.diAnalyser.fftSize = 2048;
      this.diAnalyser.smoothingTimeConstant = 0.78;

      this.dryTapGain = this.ctx.createGain();
      this.ampPathGain = this.ctx.createGain();

      // Path B DSP Chain
      this.boostGain = this.ctx.createGain();
      this.preDriveGain = this.ctx.createGain();
      this.tubeShaper = this.ctx.createWaveShaper();
      this.tubeShaper.oversample = '2x';

      this.bassFilter = this.ctx.createBiquadFilter();
      this.bassFilter.type = 'lowshelf';
      this.bassFilter.frequency.value = 120;

      this.midFilter = this.ctx.createBiquadFilter();
      this.midFilter.type = 'peaking';
      this.midFilter.frequency.value = 780;
      this.midFilter.Q.value = 1.1;

      this.trebleFilter = this.ctx.createBiquadFilter();
      this.trebleFilter.type = 'highshelf';
      this.trebleFilter.frequency.value = 3100;

      this.presenceFilter = this.ctx.createBiquadFilter();
      this.presenceFilter.type = 'peaking';
      this.presenceFilter.frequency.value = 5200;
      this.presenceFilter.Q.value = 1.3;

      this.cabLowpass = this.ctx.createBiquadFilter();
      this.cabLowpass.type = 'lowpass';
      this.cabLowpass.frequency.value = 5800;
      this.cabLowpass.Q.value = 0.7;

      this.ampMasterGain = this.ctx.createGain();

      this.reverbDry = this.ctx.createGain();
      this.reverbWet = this.ctx.createGain();
      this.reverbConvolver = this.ctx.createConvolver();
      this.reverbConvolver.buffer = this.createPlateIR(2.1);

      this.masterOut = this.ctx.createGain();
      this.masterOut.gain.value = 0.82;

      this.masterAnalyser = this.ctx.createAnalyser();
      this.masterAnalyser.fftSize = 2048;
      this.masterAnalyser.smoothingTimeConstant = 0.75;

      // Wire Dual-Path Graph
      // Input -> Path A DI Analyser
      this.inputGain.connect(this.diAnalyser);
      // Optional Dry Audition route
      this.inputGain.connect(this.dryTapGain);
      this.dryTapGain.connect(this.masterOut);

      // Path B Amp & FX Route
      this.inputGain.connect(this.ampPathGain);
      this.ampPathGain.connect(this.boostGain);
      this.boostGain.connect(this.preDriveGain);
      this.preDriveGain.connect(this.tubeShaper);
      this.tubeShaper.connect(this.bassFilter);
      this.bassFilter.connect(this.midFilter);
      this.midFilter.connect(this.trebleFilter);
      this.trebleFilter.connect(this.presenceFilter);
      this.presenceFilter.connect(this.cabLowpass);
      this.cabLowpass.connect(this.ampMasterGain);

      // Plate Reverb parallel wet/dry
      this.ampMasterGain.connect(this.reverbDry);
      this.ampMasterGain.connect(this.reverbConvolver);
      this.reverbConvolver.connect(this.reverbWet);
      this.reverbDry.connect(this.masterOut);
      this.reverbWet.connect(this.masterOut);

      this.masterOut.connect(this.masterAnalyser);
      this.masterAnalyser.connect(this.ctx.destination);

      this.initialized = true;
      this.syncDspParams();
    }

    createPlateIR(durationSec) {
      const sr = this.ctx.sampleRate;
      const len = Math.floor(sr * Math.max(0.4, Math.min(4.5, durationSec)));
      const buf = this.ctx.createBuffer(2, len, sr);
      for (let ch = 0; ch < 2; ch++) {
        const data = buf.getChannelData(ch);
        let lp = 0;
        for (let i = 0; i < len; i++) {
          const t = i / len;
          const env = Math.pow(1 - t, 2.7);
          const noise = (Math.random() * 2 - 1) * env;
          lp = lp * 0.52 + noise * 0.48;
          data[i] = lp * 0.45;
        }
      }
      return buf;
    }

    makeTubeCurve(amount) {
      const n = 1024;
      const curve = new Float32Array(n);
      const k = Math.max(0.5, amount);
      for (let i = 0; i < n; i++) {
        const x = (i * 2) / n - 1;
        // Asymmetric warm tube saturation
        const shifted = x + 0.06;
        curve[i] = Math.tanh(shifted * k) / Math.tanh(k) - Math.tanh(0.06 * k) / Math.tanh(k);
      }
      return curve;
    }

    syncDspParams() {
      if (!this.initialized) return;
      const now = this.ctx.currentTime;

      // Header input gain (-12 to +24 dB scaled musically)
      const linearIn = Math.pow(10, (state.inputGainDb - 6) / 20);
      this.inputGain.gain.setTargetAtTime(linearIn, now, 0.02);

      // Path A vs Path B audition switch
      const dryOn = state.auditionPath === 'dry';
      this.dryTapGain.gain.setTargetAtTime(dryOn ? 1.0 : 0.0, now, 0.02);
      this.ampPathGain.gain.setTargetAtTime(dryOn ? 0.0 : 1.0, now, 0.02);

      const boostSlot = state.plugins.find(p => p.id === 'slot_boost');
      const ampSlot = state.plugins.find(p => p.id === 'slot_mayer');
      const plateSlot = state.plugins.find(p => p.id === 'slot_plate');
      const extras = state.plugins.filter(p => p.type === 'extra' && !p.bypassed);

      // Extra plugin modifiers
      let extraDrive = 0;
      let extraAirDb = 0;
      let extraReverbMix = 0;
      extras.forEach(p => {
        if (p.dspType === 'drive') extraDrive += (p.params.drive || 4) * 0.35;
        if (p.dspType === 'highgain') extraDrive += (p.params.drive || 7) * 0.85;
        if (p.dspType === 'eq') extraAirDb += (p.params.air || 0);
        if (p.dspType === 'reverb') extraReverbMix += (p.params.mix || 25) * 0.5;
      });

      // Slot 1: Justa Boost
      const boostFactor = (!boostSlot || boostSlot.bypassed) ? 1.0 : (1.0 + boostSlot.params.boost * 0.16);
      this.boostGain.gain.setTargetAtTime(boostFactor, now, 0.02);

      // Slot 2: Archetype: John Mayer X
      if (!ampSlot || ampSlot.bypassed) {
        this.preDriveGain.gain.setTargetAtTime(1.0, now, 0.02);
        this.tubeShaper.curve = this.makeTubeCurve(0.8);
        this.bassFilter.gain.setTargetAtTime(0, now, 0.03);
        this.midFilter.gain.setTargetAtTime(0, now, 0.03);
        this.trebleFilter.gain.setTargetAtTime(extraAirDb, now, 0.03);
        this.presenceFilter.gain.setTargetAtTime(0, now, 0.03);
        this.ampMasterGain.gain.setTargetAtTime(0.85, now, 0.02);
      } else {
        const p = ampSlot.params;
        const modelDriveMult = ampSlot.ampModel === 'sig83' ? 1.55 : ampSlot.ampModel === 'headroom' ? 1.15 : 0.85;
        const modelMidBias = ampSlot.ampModel === 'sig83' ? 2.4 : ampSlot.ampModel === 'headroom' ? 0.6 : -0.6;
        const driveAmt = Math.max(0.8, (p.gain * 0.62 * modelDriveMult) + extraDrive);

        this.preDriveGain.gain.setTargetAtTime(0.8 + p.gain * 0.22, now, 0.02);
        this.tubeShaper.curve = this.makeTubeCurve(driveAmt);

        this.bassFilter.gain.setTargetAtTime((p.bass - 5) * 1.9, now, 0.03);
        this.midFilter.gain.setTargetAtTime((p.mid - 5) * 2.1 + modelMidBias, now, 0.03);
        this.trebleFilter.gain.setTargetAtTime((p.treble - 5) * 1.8 + extraAirDb, now, 0.03);
        this.presenceFilter.gain.setTargetAtTime((p.presence - 5) * 1.7, now, 0.03);
        this.ampMasterGain.gain.setTargetAtTime(0.25 + (p.master / 10) * 0.88, now, 0.02);
      }

      // Slot 3: Studio Plate Reverb
      const revActive = plateSlot && !plateSlot.bypassed;
      const wetPct = Math.min(85, (revActive ? plateSlot.params.mix : 0) + extraReverbMix);
      const wet = wetPct / 100;
      this.reverbDry.gain.setTargetAtTime(1 - wet * 0.35, now, 0.03);
      this.reverbWet.gain.setTargetAtTime(wet * 0.78, now, 0.03);

      if (plateSlot && Math.abs(plateSlot.params.decay - this.lastDecaySetting) > 0.6) {
        this.lastDecaySetting = plateSlot.params.decay;
        this.reverbConvolver.buffer = this.createPlateIR(0.6 + plateSlot.params.decay * 0.36);
      }
    }

    /**
     * Synthesize warm Karplus-Strong plucked electric guitar string
     */
    pluck(midi, options = {}) {
      this.ensureContext();
      const {
        duration = 1.65,
        velocity = 0.85,
        tech = '',
        delaySec = 0,
        stringIdx = 5
      } = options;

      const sr = this.ctx.sampleRate;
      const freq = midiToFreq(midi);
      const isPalmMute = tech === 'PM';
      const actualDur = isPalmMute ? 0.32 : duration;
      const totalSamples = Math.floor(sr * actualDur);
      const buffer = this.ctx.createBuffer(1, totalSamples, sr);
      const out = buffer.getChannelData(0);

      const period = Math.max(16, Math.round(sr / freq));
      const ring = new Float32Array(period);

      // Warm guitar pick excitation (filtered noise + subtle fundamental body)
      let prevNoise = 0;
      const pickPos = Math.max(3, Math.floor(period * 0.24)); // Neck pickup warmth
      for (let i = 0; i < period; i++) {
        const white = Math.random() * 2 - 1;
        prevNoise = prevNoise * 0.58 + white * 0.42;
        const fund = Math.sin((2 * Math.PI * i) / period) * 0.22;
        ring[i] = (prevNoise * 0.78 + fund) * velocity;
      }
      // Apply subtle pick-position comb filter
      for (let i = period - 1; i >= pickPos; i--) {
        ring[i] -= ring[i - pickPos] * 0.38;
      }

      // Karplus-Strong feedback loop with realistic string damping
      const baseDamp = isPalmMute ? 0.962 : (stringIdx >= 4 ? 0.9968 : 0.9945);
      const lpWeight = isPalmMute ? 0.68 : 0.46;
      let idx = 0;
      for (let i = 0; i < totalSamples; i++) {
        const nextIdx = (idx + 1) % period;
        const sample = ring[idx];
        out[i] = sample;
        ring[idx] = baseDamp * (sample * (1 - lpWeight) + ring[nextIdx] * lpWeight);
        idx = nextIdx;
      }

      // Smooth fade-out tail to eliminate clicks
      const fadeSamples = Math.min(800, Math.floor(totalSamples * 0.15));
      for (let i = 0; i < fadeSamples; i++) {
        out[totalSamples - 1 - i] *= i / fadeSamples;
      }

      const src = this.ctx.createBufferSource();
      src.buffer = buffer;

      const startTime = this.ctx.currentTime + delaySec;

      // Expressive guitar techniques via playbackRate modulation
      if (tech === 'b') {
        src.playbackRate.setValueAtTime(1.0, startTime);
        src.playbackRate.linearRampToValueAtTime(1.12246, startTime + 0.19); // Whole-step bend
      } else if (tech === '/') {
        src.playbackRate.setValueAtTime(0.8909, startTime);
        src.playbackRate.exponentialRampToValueAtTime(1.0, startTime + 0.11); // Slide into pitch
      } else if (tech === '~') {
        const lfo = this.ctx.createOscillator();
        const lfoGain = this.ctx.createGain();
        lfo.frequency.value = 5.4;
        lfoGain.gain.value = 0.013;
        lfo.connect(lfoGain);
        lfoGain.connect(src.playbackRate);
        lfo.start(startTime + 0.08);
        lfo.stop(startTime + actualDur);
      }

      const envGain = this.ctx.createGain();
      envGain.gain.setValueAtTime(0.001, startTime);
      envGain.gain.linearRampToValueAtTime(0.75, startTime + 0.005);
      envGain.gain.setValueAtTime(0.75, startTime + actualDur - 0.06);
      envGain.gain.linearRampToValueAtTime(0.0001, startTime + actualDur);

      src.connect(envGain);
      envGain.connect(this.inputGain);
      src.start(startTime);
      src.stop(startTime + actualDur + 0.02);
    }

    playMetronomeClick(accent = false) {
      this.ensureContext();
      const now = this.ctx.currentTime;
      const osc = this.ctx.createOscillator();
      const gain = this.ctx.createGain();
      osc.type = 'triangle';
      osc.frequency.setValueAtTime(accent ? 1320 : 880, now);
      gain.gain.setValueAtTime(accent ? 0.16 : 0.1, now);
      gain.gain.exponentialRampToValueAtTime(0.0001, now + 0.045);
      osc.connect(gain);
      gain.connect(this.ctx.destination);
      osc.start(now);
      osc.stop(now + 0.05);
    }

    async enableLiveInput() {
      this.ensureContext();
      if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
        throw new Error('Browser mediaDevices API unavailable in this context');
      }
      const stream = await navigator.mediaDevices.getUserMedia({
        audio: {
          echoCancellation: false,
          noiseSuppression: false,
          autoGainControl: false
        }
      });
      this.liveStream = stream;
      this.liveSource = this.ctx.createMediaStreamSource(stream);
      this.liveAnalyser = this.ctx.createAnalyser();
      this.liveAnalyser.fftSize = 2048;

      this.liveSource.connect(this.liveAnalyser);
      this.liveSource.connect(this.diAnalyser);
      return true;
    }

    disableLiveInput() {
      if (this.liveSource) {
        try { this.liveSource.disconnect(); } catch (_) {}
        this.liveSource = null;
      }
      if (this.liveStream) {
        this.liveStream.getTracks().forEach(t => t.stop());
        this.liveStream = null;
      }
      this.liveAnalyser = null;
    }

    /**
     * Real-time autocorrelation pitch detection for Live Mic / Interface mode
     */
    detectLivePitch() {
      if (!this.liveAnalyser || !this.ctx) return null;
      const buf = new Float32Array(this.liveAnalyser.fftSize);
      this.liveAnalyser.getFloatTimeDomainData(buf);

      // Compute RMS gate
      let rms = 0;
      for (let i = 0; i < buf.length; i++) rms += buf[i] * buf[i];
      rms = Math.sqrt(rms / buf.length);
      if (rms < 0.015) return null;

      const sr = this.ctx.sampleRate;
      const minLag = Math.floor(sr / 1100); // ~1100 Hz max guitar fundamental
      const maxLag = Math.floor(sr / 55);   // ~55 Hz (A1 / low 7-string)

      let bestLag = -1;
      let bestCorr = 0;

      for (let lag = minLag; lag <= maxLag; lag++) {
        let corr = 0;
        let energy1 = 0;
        let energy2 = 0;
        for (let i = 0; i < buf.length - lag; i += 2) {
          const a = buf[i];
          const b = buf[i + lag];
          corr += a * b;
          energy1 += a * a;
          energy2 += b * b;
        }
        const norm = corr / (Math.sqrt(energy1 * energy2) + 1e-9);
        if (norm > bestCorr) {
          bestCorr = norm;
          bestLag = lag;
        }
      }

      if (bestCorr < 0.72 || bestLag <= 0) return null;
      return { freq: sr / bestLag, rms, confidence: bestCorr };
    }
  }

  const audio = new ChoralimAudioEngine();

  /* -------------------- HELPERS -------------------- */
  let toastTimeout = null;
  function showToast(msg) {
    const el = document.getElementById('studioToast');
    el.textContent = msg;
    el.classList.remove('hidden');
    clearTimeout(toastTimeout);
    toastTimeout = setTimeout(() => el.classList.add('hidden'), 3200);
  }

  function getAlternatePositions(midi, excludeStringIdx = -1) {
    const positions = [];
    for (let s = 0; s < state.stringCount; s++) {
      if (s === excludeStringIdx) continue;
      const fret = midi - state.tuningMidis[s];
      if (fret >= 0 && fret <= 24) {
        positions.push({ stringIdx: s, fret });
      }
    }
    // Sort by ergonomic comfort (frets 2..12 preferred)
    positions.sort((a, b) => Math.abs(a.fret - 6) - Math.abs(b.fret - 6));
    return positions;
  }

  function findBestPositionForMidi(midi) {
    const all = getAlternatePositions(midi, -1);
    return all.length ? all[0] : { stringIdx: 0, fret: Math.max(0, Math.min(24, midi - state.tuningMidis[0])) };
  }

  function generateWaveformForCurrentTake() {
    const peaks = new Array(192).fill(0.05);
    state.notes.forEach(n => {
      const center = Math.floor((n.step / 64) * 192);
      const decayLen = n.tech === 'PM' ? 4 : 11;
      for (let k = 0; k < decayLen; k++) {
        const idx = center + k;
        if (idx >= 0 && idx < 192) {
          const amp = (0.85 * Math.pow(0.76, k)) + (Math.random() * 0.08);
          peaks[idx] = Math.min(0.96, Math.max(peaks[idx], amp));
        }
      }
    });
    state.waveformPeaks = peaks;
  }

  /* -------------------- HARDWARE ROTARY KNOB CONTROLLER -------------------- */
  function buildKnobVisual(knobEl) {
    const min = parseFloat(knobEl.dataset.min ?? 0);
    const max = parseFloat(knobEl.dataset.max ?? 10);
    const val = parseFloat(knobEl.dataset.value ?? 5);
    const norm = Math.max(0, Math.min(1, (val - min) / (max - min)));
    const angle = -135 + norm * 270;

    // SVG arc geometry
    const r = 44;
    const cx = 50;
    const cy = 50;
    const startRad = (-225 * Math.PI) / 180;
    const endRad = (45 * Math.PI) / 180;
    const curRad = ((-225 + norm * 270) * Math.PI) / 180;

    const pt = rad => `${(cx + r * Math.cos(rad)).toFixed(2)} ${(cy + r * Math.sin(rad)).toFixed(2)}`;
    const bgPath = `M ${pt(startRad)} A ${r} ${r} 0 1 1 ${pt(endRad)}`;
    const largeArc = norm * 270 > 180 ? 1 : 0;
    const valPath = norm > 0.005
      ? `M ${pt(startRad)} A ${r} ${r} 0 ${largeArc} 1 ${pt(curRad)}`
      : '';

    if (!knobEl.querySelector('.knob-cap')) {
      knobEl.innerHTML = `
        <svg class="knob-arc-svg" viewBox="0 0 100 100" aria-hidden="true">
          <path class="knob-track" d="${bgPath}" fill="none" stroke="rgba(255,255,255,0.12)" stroke-width="5" stroke-linecap="round" />
          <path class="knob-fill" d="${valPath}" fill="none" stroke="#FF8F45" stroke-width="5.5" stroke-linecap="round" />
        </svg>
        <div class="knob-cap"><span class="knob-pointer"></span></div>
      `;
    } else {
      const fill = knobEl.querySelector('.knob-fill');
      if (fill) fill.setAttribute('d', valPath);
    }

    const cap = knobEl.querySelector('.knob-cap');
    if (cap) cap.style.transform = `rotate(${angle.toFixed(1)}deg)`;
    knobEl.setAttribute('aria-valuenow', val.toFixed(1));
  }

  function bindRotaryKnob(knobEl, onChange) {
    buildKnobVisual(knobEl);

    const applyVal = (raw) => {
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const clamped = Math.max(min, Math.min(max, raw));
      const rounded = Math.round(clamped * 10) / 10;
      knobEl.dataset.value = rounded;
      buildKnobVisual(knobEl);
      onChange(rounded);
    };

    knobEl.addEventListener('mousedown', (e) => {
      e.preventDefault();
      knobEl.classList.add('dragging');
      const startY = e.clientY;
      const startVal = parseFloat(knobEl.dataset.value ?? 5);
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const range = max - min;

      const onMove = (ev) => {
        const dy = startY - ev.clientY;
        const speed = ev.shiftKey ? 420 : 150;
        applyVal(startVal + (dy / speed) * range);
      };
      const onUp = () => {
        knobEl.classList.remove('dragging');
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
      };
      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    });

    knobEl.addEventListener('wheel', (e) => {
      e.preventDefault();
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const step = (max - min) / 40;
      const cur = parseFloat(knobEl.dataset.value ?? 5);
      applyVal(cur + (e.deltaY < 0 ? step : -step));
    }, { passive: false });

    knobEl.addEventListener('dblclick', () => {
      const def = parseFloat(knobEl.dataset.default ?? 5);
      applyVal(def);
    });

    knobEl.addEventListener('keydown', (e) => {
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const step = (max - min) / 25;
      const cur = parseFloat(knobEl.dataset.value ?? 5);
      if (e.key === 'ArrowUp' || e.key === 'ArrowRight') {
        e.preventDefault();
        applyVal(cur + step);
      } else if (e.key === 'ArrowDown' || e.key === 'ArrowLeft') {
        e.preventDefault();
        applyVal(cur - step);
      }
    });
  }

  /* -------------------- FRETBOARD RENDERER (6 OR 7 STRINGS) -------------------- */
  function renderFretboard(mountId, mode) {
    const mount = document.getElementById(mountId);
    if (!mount) return;

    const frets = 15;
    const inlayFrets = new Set([3, 5, 7, 9, 12, 15]);
    const now = performance.now();

    // Determine highlighted notes & alternate ghost positions for Record workspace
    const selectedNote = mode === 'record'
      ? state.notes.find(n => n.id === state.selectedNoteId)
      : null;

    const altGhosts = selectedNote
      ? getAlternatePositions(state.tuningMidis[selectedNote.stringIdx] + selectedNote.fret, selectedNote.stringIdx)
      : [];

    let html = `<div class="fretboard-neck"><div class="fretboard-grid">`;

    // Fret wires (nut + 15 frets)
    for (let f = 0; f <= frets; f++) {
      // Positioned cleanly across CSS grid: column 0 is 50px, remaining 15 are equal fr
      const leftExpr = f === 0
        ? '48px'
        : `calc(50px + (100% - 50px) * ${(f / frets).toFixed(4)})`;
      html += `<div class="fb-fret-wire ${f === 0 ? 'nut' : ''}" style="left:${leftExpr}"></div>`;

      if (inlayFrets.has(f)) {
        const midExpr = `calc(50px + (100% - 50px) * ${((f - 0.5) / frets).toFixed(4)})`;
        if (f === 12) {
          html += `<div class="fb-inlay double-top" style="left:${midExpr}"></div>`;
          html += `<div class="fb-inlay double-bot" style="left:${midExpr}"></div>`;
        } else {
          html += `<div class="fb-inlay" style="left:${midExpr}"></div>`;
        }
      }
    }

    // Strings (0 = highest string at top, stringCount-1 = lowest string at bottom)
    for (let s = 0; s < state.stringCount; s++) {
      const openMidi = state.tuningMidis[s];
      const openName = midiToNoteName(openMidi);
      const isWound = s >= 3;
      const thickness = (1.1 + s * 0.38).toFixed(1);

      html += `<div class="fb-string-row" data-fb-string="${s}">`;
      html += `<div class="fb-string-line ${isWound ? 'wound' : 'plain'}" id="${mountId}_str_${s}" style="height:${thickness}px"></div>`;

      for (let f = 0; f <= frets; f++) {
        let markerHtml = '';
        const isSelected = selectedNote && selectedNote.stringIdx === s && selectedNote.fret === f;
        const isActivePlay = state.activeFretHighlights.some(
          h => h.stringIdx === s && h.fret === f && h.expireAt > now
        );
        const isAltGhost = altGhosts.some(g => g.stringIdx === s && g.fret === f);

        if (isSelected) {
          markerHtml = `<span class="fb-marker selected-note">${f}</span>`;
        } else if (isActivePlay) {
          markerHtml = `<span class="fb-marker active-note">${f}</span>`;
        } else if (isAltGhost) {
          markerHtml = `<span class="fb-marker alt-ghost" data-move-str="${s}" data-move-fret="${f}" title="Click to move selected note to String ${s + 1} · Fret ${f}">${f}</span>`;
        } else if (f === 0) {
          markerHtml = `<span>${openName}</span>`;
        }

        html += `<div class="fb-cell ${f === 0 ? 'open-cell' : ''}" data-str="${s}" data-fret="${f}" title="String ${s + 1} · Fret ${f} (${midiToNoteName(openMidi + f)})">${markerHtml}</div>`;
      }
      html += `</div>`;
    }

    html += `</div><div class="fb-fret-numbers"><span>OPEN</span>`;
    for (let f = 1; f <= frets; f++) {
      html += `<span>${inlayFrets.has(f) ? f : ''}</span>`;
    }
    html += `</div></div>`;

    mount.innerHTML = html;

    // Bind clicks on fretboard cells & ghost alternate markers
    mount.querySelectorAll('.fb-cell').forEach(cell => {
      cell.addEventListener('click', (e) => {
        const ghost = e.target.closest('.alt-ghost');
        if (ghost && mode === 'record' && state.selectedNoteId !== null) {
          const targetStr = parseInt(ghost.dataset.moveStr, 10);
          const targetFret = parseInt(ghost.dataset.moveFret, 10);
          moveSelectedNoteToPosition(targetStr, targetFret);
          return;
        }
        const s = parseInt(cell.dataset.str, 10);
        const f = parseInt(cell.dataset.fret, 10);
        auditionFretPosition(s, f, mode);
      });
    });
  }

  function vibrateStringVisual(stringIdx) {
    ['calibrateFretboard', 'recordFretboard'].forEach(mountId => {
      const line = document.getElementById(`${mountId}_str_${stringIdx}`);
      if (!line) return;
      line.classList.remove('vibrating');
      void line.offsetWidth; // Force reflow
      line.classList.add('vibrating');
    });
  }

  function flashFretHighlight(stringIdx, fret, ms = 420) {
    const now = performance.now();
    state.activeFretHighlights = state.activeFretHighlights.filter(h => h.expireAt > now);
    state.activeFretHighlights.push({ stringIdx, fret, expireAt: now + ms });
    renderFretboard('calibrateFretboard', 'calibrate');
    renderFretboard('recordFretboard', 'record');
    vibrateStringVisual(stringIdx);
    setTimeout(() => {
      const t = performance.now();
      state.activeFretHighlights = state.activeFretHighlights.filter(h => h.expireAt > t);
      renderFretboard('calibrateFretboard', 'calibrate');
      renderFretboard('recordFretboard', 'record');
    }, ms + 30);
  }

  function auditionFretPosition(stringIdx, fret, mode) {
    const midi = state.tuningMidis[stringIdx] + fret;
    const freq = midiToFreq(midi);
    const noteName = midiToNoteName(midi);

    audio.pluck(midi, { stringIdx, duration: 1.5 });
    flashFretHighlight(stringIdx, fret, 460);

    if (mode === 'calibrate') {
      state.selectedCalString = stringIdx;
      const bCoeff = STRING_BASE_B[stringIdx] * (1 + fret * 0.045);
      updateTunerTarget(stringIdx, noteName, freq, freq, (Math.random() - 0.5) * 0.8, true, bCoeff);
      document.getElementById('calFretReadout').textContent =
        `Auditioning Str ${stringIdx + 1} · Fret ${fret} · ${noteName} (${freq.toFixed(2)} Hz)`;
      if (fret === 0) {
        lockCalibratedString(stringIdx);
      } else {
        renderCalibrationMatrix();
      }
    } else {
      document.getElementById('recordFretReadout').textContent =
        `Auditioning Str ${stringIdx + 1} · Fret ${fret} · ${noteName} (${freq.toFixed(2)} Hz)`;
    }
  }

  /* -------------------- WORKSPACE 01: CALIBRATE LOGIC -------------------- */
  function buildNoteOptionsHtml(selectedMidi) {
    let html = '';
    for (let m = 31; m <= 76; m++) {
      html += `<option value="${m}" ${m === selectedMidi ? 'selected' : ''}>${midiToNoteName(m)}</option>`;
    }
    return html;
  }

  function renderCalibrationMatrix() {
    const container = document.getElementById('calibrationStringList');
    if (!container) return;

    let html = '';
    for (let s = 0; s < state.stringCount; s++) {
      const midi = state.tuningMidis[s];
      const hz = midiToFreq(midi);
      const isLocked = state.calibratedStrings.has(s);
      const isSelected = state.selectedCalString === s;
      const bFormatted = `${(state.measuredB[s] * 1e4).toFixed(2)}e-4`;

      html += `
        <div class="string-row ${isSelected ? 'selected' : ''}" data-cal-row="${s}">
          <span class="str-index mono">${s + 1}</span>
          <span class="str-gauge mono">${STRING_GAUGES[s]}</span>
          <select class="str-note-select" data-str-tuning="${s}" aria-label="String ${s + 1} Tuning">
            ${buildNoteOptionsHtml(midi)}
          </select>
          <span class="str-freq mono">${hz.toFixed(2)} Hz</span>
          <span class="str-bval mono">B=${bFormatted}</span>
          <span class="str-status ${isLocked ? 'locked' : ''}">
            <i class="dot"></i>${isLocked ? 'LOCKED' : 'READY'}
          </span>
          <button type="button" class="str-pluck-btn" data-pluck-str="${s}">Pluck</button>
        </div>
      `;
    }
    container.innerHTML = html;

    // Bind row selection, manual per-string tuning change, and pluck button
    container.querySelectorAll('.string-row').forEach(row => {
      row.addEventListener('click', (e) => {
        if (e.target.closest('select') || e.target.closest('button')) return;
        const s = parseInt(row.dataset.calRow, 10);
        state.selectedCalString = s;
        const midi = state.tuningMidis[s];
        const hz = midiToFreq(midi);
        updateTunerTarget(s, midiToNoteName(midi), hz, hz, 0, state.calibratedStrings.has(s), state.measuredB[s]);
        renderCalibrationMatrix();
      });
    });

    container.querySelectorAll('.str-note-select').forEach(sel => {
      sel.addEventListener('change', () => {
        const s = parseInt(sel.dataset.strTuning, 10);
        state.tuningMidis[s] = parseInt(sel.value, 10);
        state.tuningPreset = 'custom';
        document.getElementById('tuningPresetSelect').value = 'custom';
        state.calibratedStrings.delete(s);
        syncTuningAcrossApp();
        pluckOpenStringForCalibration(s);
      });
    });

    container.querySelectorAll('.str-pluck-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        const s = parseInt(btn.dataset.pluckStr, 10);
        pluckOpenStringForCalibration(s);
      });
    });

    updateCalibrationSummary();
  }

  function updateCalibrationSummary() {
    const lockedCount = [...state.calibratedStrings].filter(s => s < state.stringCount).length;
    document.getElementById('calProgressBadge').textContent = `${lockedCount} / ${state.stringCount} LOCKED`;

    const tabDot = document.getElementById('tabCalDot');
    tabDot.classList.toggle('locked', lockedCount === state.stringCount);

    const score = lockedCount === 0
      ? 72.0
      : Math.min(99.2, 82.4 + (lockedCount / state.stringCount) * 16.2);
    document.getElementById('inharmScoreVal').textContent = `${score.toFixed(1)}%`;

    const fit = lockedCount === 0 ? '0.880' : (0.945 + (lockedCount / state.stringCount) * 0.049).toFixed(3);
    document.getElementById('fletcherFitVal').textContent = `R² ${fit}`;

    // Tuning summary (low to high standard guitar notation)
    const tuningLetters = [...state.tuningMidis]
      .slice(0, state.stringCount)
      .reverse()
      .map(m => NOTE_NAMES[m % 12])
      .join(' ');
    document.getElementById('profileTuningSummary').textContent = tuningLetters;
    document.getElementById('profileScaleNote').textContent =
      `${state.stringCount === 7 ? '26.5"' : '25.5"'} Scale · ${state.stringCount}-String`;

    const presetName = state.tuningPreset === 'custom'
      ? 'CUSTOM'
      : TUNING_PRESETS[state.tuningPreset].name.toUpperCase();
    document.getElementById('footerStringTuning').textContent = `${state.stringCount}-STRING · ${presetName}`;
    document.getElementById('takeTuningReadout').textContent =
      `${state.tuningPreset === 'custom' ? 'Custom (' + tuningLetters + ')' : TUNING_PRESETS[state.tuningPreset].name} · 4/4 · 16th Grid`;
  }

  function updateTunerTarget(stringIdx, noteName, measuredHz, targetHz, cents, locked, bVal) {
    state.tuner.stringIdx = stringIdx;
    state.tuner.noteName = noteName;
    state.tuner.measuredHz = measuredHz;
    state.tuner.targetHz = targetHz;
    state.tuner.cents = cents;
    state.tuner.locked = locked;
    state.tuner.lastPluckTime = performance.now();
    if (bVal) state.tuner.activeB = bVal;

    document.getElementById('tunerNoteName').textContent = noteName;
    document.getElementById('tunerStringTag').textContent = `STR ${stringIdx + 1}`;
    document.getElementById('tunerMeasuredHz').textContent = `${measuredHz.toFixed(2)} Hz`;
    document.getElementById('tunerTargetHz').textContent = `${targetHz.toFixed(2)} Hz`;

    const centsEl = document.getElementById('tunerCentsVal');
    const sign = cents >= 0 ? '+' : '';
    centsEl.textContent = `${sign}${cents.toFixed(1)}¢`;
    centsEl.className = `mono tuner-val ${Math.abs(cents) <= 3.0 ? 'green' : 'amber'}`;

    const pill = document.getElementById('tunerLockPill');
    pill.textContent = locked ? `LOCKED · ${measuredHz.toFixed(2)} Hz` : 'TRACKING...';
    pill.className = `mono status-badge ${locked ? 'locked' : 'amber'}`;

    const bMantissa = (state.tuner.activeB * 1e4).toFixed(2);
    document.getElementById('spectrumBVal').textContent = `${bMantissa}×10⁻⁴`;
    const h6StretchCents = 1200 * Math.log2(Math.sqrt(1 + state.tuner.activeB * 36));
    document.getElementById('spectrumH6Val').textContent = `+${h6StretchCents.toFixed(1)}¢`;
  }

  function lockCalibratedString(stringIdx) {
    const jitter = (Math.random() - 0.5) * 0.08e-4;
    state.measuredB[stringIdx] = Math.max(0.45e-4, STRING_BASE_B[stringIdx] + jitter);
    state.calibratedStrings.add(stringIdx);
    renderCalibrationMatrix();
  }

  function pluckOpenStringForCalibration(stringIdx) {
    state.selectedCalString = stringIdx;
    const midi = state.tuningMidis[stringIdx];
    const targetHz = midiToFreq(midi);
    const noteName = midiToNoteName(midi);

    audio.pluck(midi, { stringIdx, duration: 1.9, velocity: 0.9 });
    flashFretHighlight(stringIdx, 0, 620);

    // Realistic pitch transient: starts slightly sharp from pick attack, settles to locked
    const attackCents = 4.5 + Math.random() * 4.5;
    updateTunerTarget(stringIdx, noteName, targetHz * Math.pow(2, attackCents / 1200), targetHz, attackCents, false, state.measuredB[stringIdx]);
    renderCalibrationMatrix();

    setTimeout(() => {
      const settledCents = (Math.random() - 0.5) * 0.9;
      const settledHz = targetHz * Math.pow(2, settledCents / 1200);
      lockCalibratedString(stringIdx);
      updateTunerTarget(stringIdx, noteName, settledHz, targetHz, settledCents, true, state.measuredB[stringIdx]);
    }, 340);
  }

  function runAutoCalibrateAll() {
    if (state.isAutoCalibrating) return;
    state.isAutoCalibrating = true;
    state.calibratedStrings.clear();
    renderCalibrationMatrix();

    const btn = document.getElementById('autoCalibrateBtn');
    btn.disabled = true;

    // Pluck from lowest string to highest string (authentic guitarist workflow)
    const order = [];
    for (let s = state.stringCount - 1; s >= 0; s--) order.push(s);

    order.forEach((s, idx) => {
      setTimeout(() => {
        pluckOpenStringForCalibration(s);
        if (idx === order.length - 1) {
          setTimeout(() => {
            state.isAutoCalibrating = false;
            btn.disabled = false;
            showToast(`All ${state.stringCount} strings calibrated · Fletcher Inharmonicity locked`);
          }, 500);
        }
      }, idx * 540);
    });
  }

  function applyStringCount(count, preservePreset = false) {
    state.stringCount = count;
    document.querySelectorAll('#stringCountControl .seg-btn').forEach(b => {
      b.classList.toggle('active', parseInt(b.dataset.strings, 10) === count);
    });

    if (!preservePreset) {
      if (count === 7 && state.tuningMidis.length < 7) {
        state.tuningPreset = 'b_standard_7';
        state.tuningMidis = [...TUNING_PRESETS.b_standard_7.midis];
        document.getElementById('tuningPresetSelect').value = 'b_standard_7';
      } else if (count === 6 && state.tuningMidis.length > 6) {
        state.tuningPreset = 'e_standard';
        state.tuningMidis = [...TUNING_PRESETS.e_standard.midis];
        document.getElementById('tuningPresetSelect').value = 'e_standard';
      }
    }

    // Clamp notes & selected string
    state.notes = state.notes.filter(n => n.stringIdx < state.stringCount);
    if (state.selectedCalString >= state.stringCount) {
      state.selectedCalString = state.stringCount - 1;
    }

    syncTuningAcrossApp();
  }

  function applyTuningPreset(presetKey, silent = false) {
    if (presetKey === 'custom') {
      state.tuningPreset = 'custom';
      updateCalibrationSummary();
      return;
    }
    const preset = TUNING_PRESETS[presetKey];
    if (!preset) return;
    state.tuningPreset = presetKey;
    state.tuningMidis = [...preset.midis];
    applyStringCount(preset.strings, true);
    document.getElementById('tuningPresetSelect').value = presetKey;

    const profInput = document.getElementById('profileNameInput');
    if (profInput.value.includes('Stratocaster') || profInput.value.includes('7-String')) {
      profInput.value = preset.strings === 7
        ? `Strandberg 7-String · Bridge Hum · ${preset.name}`
        : `Stratocaster · Neck Pickup · ${preset.name}`;
    }
    if (!silent) showToast(`Tuning set to ${preset.name}`);
  }

  function syncTuningAcrossApp() {
    renderCalibrationMatrix();
    renderFretboard('calibrateFretboard', 'calibrate');
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateCalibrationSummary();
  }

  /* -------------------- WORKSPACE 02: SIGNAL CHAIN & NEURAL DSP RACK -------------------- */
  function renderPluginRack() {
    const rack = document.getElementById('pluginRack');
    if (!rack) return;

    let html = '';
    state.plugins.forEach((slot, idx) => {
      if (idx > 0) {
        html += `<div class="rack-connector" aria-hidden="true">
          <svg width="16" height="16" viewBox="0 0 16 16" fill="none">
            <path d="M2 8H13M9.5 4.5L13 8L9.5 11.5" stroke="currentColor" stroke-width="1.3" stroke-linecap="square" />
          </svg>
        </div>`;
      }

      if (slot.type === 'pedal') {
        html += `
          <div class="plugin-module pedal-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${slot.slotTag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div>
                  <div class="module-vendor">${slot.vendor}</div>
                  <div class="module-name">${slot.name}</div>
                </div>
              </div>
              <div class="pedal-knobs-row">
                ${makeKnobUnitHtml(slot.id, 'boost', 'BOOST', 0, 10, slot.params.boost, 2.8, 'sm')}
                ${makeKnobUnitHtml(slot.id, 'tone', 'TONE', 0, 10, slot.params.tone, 5.6, 'sm')}
              </div>
            </div>
            <div class="module-footer mono">
              <span class="muted-copy">CLEAN FET PREAMP</span>
              <span class="muted-copy">+12 dB</span>
            </div>
          </div>
        `;
      } else if (slot.type === 'amp') {
        const presetOptions = Object.entries(MAYER_PRESETS)
          .map(([k, v]) => `<option value="${k}" ${state.mayerPreset === k ? 'selected' : ''}>${v.label}</option>`)
          .join('');
        html += `
          <div class="plugin-module amp-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${slot.slotTag}</span>
              <div class="module-top-actions">
                <select id="mayerPresetSelect" class="studio-select compact" aria-label="Amp Preset">${presetOptions}</select>
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div>
                  <div class="module-vendor">${slot.vendor}</div>
                  <div class="module-name">${slot.name}</div>
                </div>
                <div class="pilot-lamp-assembly" title="Tube Power Indicator">
                  <div class="pilot-jewel ${slot.bypassed ? 'off' : ''}" id="rackPilotJewel"></div>
                  <span class="micro-label">PILOT</span>
                </div>
              </div>

              <div class="amp-controls-strip">
                <span class="micro-label">AMP VOICING</span>
                <div class="segmented-control" id="ampVoicingSwitch">
                  <button type="button" class="seg-btn ${slot.ampModel === 'smooth' ? 'active' : ''}" data-amp="smooth">Smooth Operator</button>
                  <button type="button" class="seg-btn ${slot.ampModel === 'headroom' ? 'active' : ''}" data-amp="headroom">Headroom Hero</button>
                  <button type="button" class="seg-btn ${slot.ampModel === 'sig83' ? 'active' : ''}" data-amp="sig83">Signature 83</button>
                </div>
              </div>

              <div class="amp-knobs-grid">
                ${makeKnobUnitHtml(slot.id, 'gain',     'GAIN',     0, 10, slot.params.gain,     3.6)}
                ${makeKnobUnitHtml(slot.id, 'bass',     'BASS',     0, 10, slot.params.bass,     5.8)}
                ${makeKnobUnitHtml(slot.id, 'mid',      'MID',      0, 10, slot.params.mid,      6.4)}
                ${makeKnobUnitHtml(slot.id, 'treble',   'TREBLE',   0, 10, slot.params.treble,   5.4)}
                ${makeKnobUnitHtml(slot.id, 'presence', 'PRESENCE', 0, 10, slot.params.presence, 5.8)}
                ${makeKnobUnitHtml(slot.id, 'master',   'MASTER',   0, 10, slot.params.master,   7.2)}
              </div>
            </div>
            <div class="module-footer">
              <span class="mono muted-copy">CAB: 2×12 OPEN · SM57 + R121</span>
              <button type="button" class="btn-secondary compact" id="openNativeUiBtn">Open Native UI</button>
            </div>
          </div>
        `;
      } else if (slot.type === 'reverb') {
        html += `
          <div class="plugin-module reverb-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${slot.slotTag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div>
                  <div class="module-vendor">${slot.vendor}</div>
                  <div class="module-name">${slot.name}</div>
                </div>
              </div>
              <div class="pedal-knobs-row">
                ${makeKnobUnitHtml(slot.id, 'mix',   'MIX %', 0, 100, slot.params.mix,   34,  'sm')}
                ${makeKnobUnitHtml(slot.id, 'decay', 'DECAY', 0, 10,  slot.params.decay, 4.8, 'sm')}
              </div>
            </div>
            <div class="module-footer mono">
              <span class="muted-copy">EMT 140 PLATE IR</span>
              <span class="muted-copy">STEREO</span>
            </div>
          </div>
        `;
      } else {
        // Dynamically loaded extra VST3/AU plugin
        const knobsHtml = slot.knobDefs
          .map(k => makeKnobUnitHtml(slot.id, k.key, k.label, k.min, k.max, slot.params[k.key], k.def, 'sm'))
          .join('');
        html += `
          <div class="plugin-module extra-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${slot.slotTag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
                <button type="button" class="remove-slot-btn" data-remove="${slot.id}" title="Unload Plugin">×</button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div>
                  <div class="module-vendor">${slot.vendor}</div>
                  <div class="module-name">${slot.name}</div>
                </div>
              </div>
              <div class="pedal-knobs-row">${knobsHtml}</div>
            </div>
            <div class="module-footer mono">
              <span class="muted-copy">${slot.format} HOSTED</span>
              <span class="muted-copy">64-BIT</span>
            </div>
          </div>
        `;
      }
    });

    // + Load VST3 / AU Plugin Card
    html += `
      <div class="rack-connector" aria-hidden="true">
        <svg width="16" height="16" viewBox="0 0 16 16" fill="none">
          <path d="M2 8H13M9.5 4.5L13 8L9.5 11.5" stroke="currentColor" stroke-width="1.3" stroke-linecap="square" />
        </svg>
      </div>
      <button type="button" class="add-plugin-card" id="rackAddPluginBtn">
        <span class="add-plus-circle">+</span>
        <span style="font-weight:600; font-size:12.5px;">Load VST3 / AU</span>
        <span class="mono muted-copy">Add amp, EQ, or reverb slot</span>
      </button>
    `;

    rack.innerHTML = html;

    // Bind rack controls
    rack.querySelectorAll('.rotary-knob[data-slot]').forEach(knobEl => {
      const slotId = knobEl.dataset.slot;
      const paramKey = knobEl.dataset.param;
      const valSpan = knobEl.parentElement.querySelector('.knob-val');
      bindRotaryKnob(knobEl, (val) => {
        const slot = state.plugins.find(p => p.id === slotId);
        if (!slot) return;
        slot.params[paramKey] = val;
        if (valSpan) valSpan.textContent = paramKey === 'mix' ? `${Math.round(val)}%` : val.toFixed(1);
        audio.syncDspParams();
        syncNativeUiIfOpen();
      });
    });

    rack.querySelectorAll('[data-bypass]').forEach(btn => {
      btn.addEventListener('click', () => {
        const slot = state.plugins.find(p => p.id === btn.dataset.bypass);
        if (!slot) return;
        slot.bypassed = !slot.bypassed;
        audio.syncDspParams();
        renderPluginRack();
        syncNativeUiIfOpen();
      });
    });

    rack.querySelectorAll('[data-remove]').forEach(btn => {
      btn.addEventListener('click', () => {
        state.plugins = state.plugins.filter(p => p.id !== btn.dataset.remove);
        audio.syncDspParams();
        renderPluginRack();
        showToast('Plugin unloaded from Path B');
      });
    });

    const voicingSwitch = document.getElementById('ampVoicingSwitch');
    if (voicingSwitch) {
      voicingSwitch.querySelectorAll('.seg-btn').forEach(b => {
        b.addEventListener('click', () => {
          const amp = state.plugins.find(p => p.id === 'slot_mayer');
          if (!amp) return;
          amp.ampModel = b.dataset.amp;
          audio.syncDspParams();
          renderPluginRack();
          syncNativeUiIfOpen();
        });
      });
    }

    const presetSel = document.getElementById('mayerPresetSelect');
    if (presetSel) {
      presetSel.addEventListener('change', () => applyMayerPreset(presetSel.value));
    }

    const nativeBtn = document.getElementById('openNativeUiBtn');
    if (nativeBtn) {
      nativeBtn.addEventListener('click', openNativeUiModal);
    }

    const addBtn = document.getElementById('rackAddPluginBtn');
    if (addBtn) {
      addBtn.addEventListener('click', openPluginDrawerModal);
    }

    const activeCount = state.plugins.filter(p => !p.bypassed).length;
    const pdc = (activeCount * 0.4).toFixed(1);
    document.getElementById('monitorChainTelemetry').textContent =
      `${activeCount} Active Slot${activeCount === 1 ? '' : 's'} · ${pdc} ms Plugin PDC · Stereo Out`;
  }

  function makeKnobUnitHtml(slotId, paramKey, label, min, max, val, def, sizeClass = '') {
    const valStr = paramKey === 'mix' ? `${Math.round(val)}%` : Number(val).toFixed(1);
    return `
      <div class="knob-unit">
        <div class="rotary-knob ${sizeClass}" data-slot="${slotId}" data-param="${paramKey}" data-min="${min}" data-max="${max}" data-value="${val}" data-default="${def}" tabindex="0" role="slider" aria-label="${label}"></div>
        <span class="knob-label">${label}</span>
        <span class="knob-val">${valStr}</span>
      </div>
    `;
  }

  function applyMayerPreset(key) {
    const preset = MAYER_PRESETS[key];
    if (!preset) return;
    state.mayerPreset = key;
    const boost = state.plugins.find(p => p.id === 'slot_boost');
    const amp = state.plugins.find(p => p.id === 'slot_mayer');
    const plate = state.plugins.find(p => p.id === 'slot_plate');
    if (boost) boost.params.boost = preset.boost;
    if (amp) {
      amp.ampModel = preset.ampModel;
      amp.params = {
        gain: preset.gain, bass: preset.bass, mid: preset.mid,
        treble: preset.treble, presence: preset.presence, master: preset.master
      };
    }
    if (plate) {
      plate.params.mix = preset.reverbMix;
      plate.params.decay = preset.reverbDecay;
    }
    audio.syncDspParams();
    renderPluginRack();
    syncNativeUiIfOpen();
    showToast(`Preset loaded: ${preset.label}`);
  }

  function strumTestChord() {
    // Rich Emaj9 / Mayer-style chord voiced across open/fretted strings
    const chord = [
      { s: 5, m: 40 }, // E2
      { s: 4, m: 47 }, // B2
      { s: 3, m: 54 }, // F#3
      { s: 2, m: 56 }, // G#3
      { s: 1, m: 59 }, // B3
      { s: 0, m: 64 }  // E4
    ];
    chord.forEach((n, idx) => {
      audio.pluck(n.m, { stringIdx: Math.min(n.s, state.stringCount - 1), delaySec: idx * 0.036, duration: 2.3, velocity: 0.78 });
    });
  }

  function playSignalBluesLick() {
    const lick = [
      { m: 52, t: 0.00, tech: ''  },
      { m: 55, t: 0.16, tech: 'h' },
      { m: 57, t: 0.32, tech: '/' },
      { m: 60, t: 0.50, tech: 'b' },
      { m: 64, t: 0.76, tech: '~' },
      { m: 60, t: 1.08, tech: 'p' },
      { m: 57, t: 1.24, tech: '~' }
    ];
    lick.forEach(n => {
      audio.pluck(n.m, { delaySec: n.t, tech: n.tech, duration: 0.9, velocity: 0.85 });
    });
  }

  function openPluginDrawerModal() {
    const list = document.getElementById('pluginBrowserList');
    list.innerHTML = PLUGIN_CATALOG.map(item => `
      <div class="plugin-catalog-item">
        <div class="plugin-cat-info">
          <span class="module-vendor">${item.vendor} · ${item.format}</span>
          <span class="plugin-cat-name">${item.name}</span>
          <span class="plugin-cat-meta">${item.category}</span>
        </div>
        <button type="button" class="btn-amber compact" data-add-plugin="${item.uid}">+ Insert Slot</button>
      </div>
    `).join('');

    list.querySelectorAll('[data-add-plugin]').forEach(btn => {
      btn.addEventListener('click', () => {
        const spec = PLUGIN_CATALOG.find(c => c.uid === btn.dataset.addPlugin);
        if (!spec) return;
        const params = {};
        spec.knobs.forEach(k => { params[k.key] = k.value; });
        const slotNum = String(state.plugins.length + 1).padStart(2, '0');
        state.plugins.push({
          id: `extra_${spec.uid}_${Date.now()}`,
          type: 'extra',
          slotTag: `SLOT ${slotNum} · ${spec.format}`,
          vendor: spec.vendor,
          name: spec.name,
          format: spec.format,
          dspType: spec.dspType,
          bypassed: false,
          removable: true,
          knobDefs: spec.knobs,
          params
        });
        audio.syncDspParams();
        renderPluginRack();
        document.getElementById('pluginDrawerModal').classList.add('hidden');
        showToast(`Inserted ${spec.vendor} · ${spec.name} into Path B`);
      });
    });

    document.getElementById('pluginDrawerModal').classList.remove('hidden');
  }

  function openNativeUiModal() {
    syncNativeUiModalContent();
    document.getElementById('nativeUiModal').classList.remove('hidden');
  }

  function syncNativeUiIfOpen() {
    const modal = document.getElementById('nativeUiModal');
    if (modal && !modal.classList.contains('hidden')) {
      syncNativeUiModalContent();
    }
  }

  function syncNativeUiModalContent() {
    const amp = state.plugins.find(p => p.id === 'slot_mayer');
    if (!amp) return;

    const voicingMap = {
      smooth: 'SMOOTH OPERATOR · SILVERFACE CLEAN',
      headroom: 'HEADROOM HERO · DUMBLE STEEL STRING SINGER',
      sig83: 'SIGNATURE 83 · OVERDRIVE SPECIAL'
    };
    document.getElementById('nativeVoicingReadout').textContent = voicingMap[amp.ampModel] || '';
    document.getElementById('nativePilotJewel').classList.toggle('off', amp.bypassed);

    document.querySelectorAll('#nativeAmpSwitch .seg-btn').forEach(b => {
      b.classList.toggle('active', b.dataset.amp === amp.ampModel);
    });

    const row = document.getElementById('nativeKnobsRow');
    row.innerHTML = [
      ['gain', 'GAIN', 3.6],
      ['bass', 'BASS', 5.8],
      ['mid', 'MID', 6.4],
      ['treble', 'TREBLE', 5.4],
      ['presence', 'PRESENCE', 5.8],
      ['master', 'MASTER', 7.2]
    ].map(([key, label, def]) => makeKnobUnitHtml(amp.id, key, label, 0, 10, amp.params[key], def)).join('');

    row.querySelectorAll('.rotary-knob').forEach(knobEl => {
      const paramKey = knobEl.dataset.param;
      const valSpan = knobEl.parentElement.querySelector('.knob-val');
      bindRotaryKnob(knobEl, (val) => {
        amp.params[paramKey] = val;
        if (valSpan) valSpan.textContent = val.toFixed(1);
        audio.syncDspParams();
        renderPluginRack();
      });
    });
  }

  /* -------------------- WORKSPACE 03: RECORD, PLAYBACK & TAB EDITOR -------------------- */
  function loadDemoTake(takeKey, silent = false) {
    stopTransport();
    const take = DEMO_TAKES[takeKey];
    if (!take) return;
    state.currentTakeKey = takeKey;
    state.bpm = take.bpm;
    document.getElementById('bpmInput').value = take.bpm;
    document.getElementById('demoTakeSelect').value = takeKey;

    applyTuningPreset(take.preset, silent);

    state.notes = take.notes.map(n => ({
      id: nextNoteId++,
      step: n.step,
      stringIdx: n.stringIdx,
      fret: n.fret,
      tech: n.tech || '',
      conf: n.conf ?? 98
    }));

    // Pre-select the first ambiguous note so stakeholder immediately sees the Note Inspector & Alt-String workflow
    const firstAmbig = state.notes.find(n => n.conf < 92) || state.notes[0];
    state.selectedNoteId = firstAmbig ? firstAmbig.id : null;

    generateWaveformForCurrentTake();
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
  }

  function updateTakeStats() {
    if (!state.notes.length) {
      document.getElementById('takeAccuracyReadout').textContent = 'Empty Take · Click Record Take or click any grid cell';
      return;
    }
    const avg = state.notes.reduce((sum, n) => sum + n.conf, 0) / state.notes.length;
    const ambig = state.notes.filter(n => n.conf < 92).length;
    document.getElementById('takeAccuracyReadout').textContent =
      `Avg Confidence: ${avg.toFixed(1)}% · ${ambig === 0 ? 'All Positions Verified' : `${ambig} Ambiguous Position${ambig > 1 ? 's' : ''} Flagged`}`;
  }

  function renderTabStaff() {
    const container = document.getElementById('tabStaffContainer');
    if (!container) return;

    // Fast lookup: `${stringIdx}_${step}` -> note
    const noteMap = new Map();
    state.notes.forEach(n => {
      if (n.stringIdx < state.stringCount) {
        noteMap.set(`${n.stringIdx}_${n.step}`, n);
      }
    });

    let html = `<div class="tab-measure-header-row"><div></div>`;
    for (let bar = 0; bar < 4; bar++) {
      const isPunchTarget = state.punchBar === bar;
      html += `
        <div class="tab-measure-cell ${isPunchTarget ? 'punch-target' : ''}">
          <span>BAR ${bar + 1}</span>
          <div class="tab-beat-ticks"><span>1</span><span>2</span><span>3</span><span>4</span></div>
        </div>
      `;
    }
    html += `</div>`;

    for (let s = 0; s < state.stringCount; s++) {
      const label = midiToShortLabel(state.tuningMidis[s], s === 0);
      html += `<div class="tab-string-row">`;
      html += `<div class="tab-string-label">${label}</div>`;

      for (let step = 0; step < 64; step++) {
        const isBarStart = step % 16 === 0;
        const isBeatStart = step % 4 === 0;
        const isPlayhead = (state.isPlaying || state.isRecording) && state.playheadStep === step;
        const note = noteMap.get(`${s}_${step}`);

        let pillHtml = '';
        if (note) {
          const isSelected = note.id === state.selectedNoteId;
          const isLowConf = note.conf < 92;
          const techSup = note.tech ? `<span class="note-tech-sup">${note.tech === 'PM' ? 'x' : note.tech}</span>` : '';
          const titleTip = isLowConf
            ? `Fret ${note.fret} · ${note.conf}% confidence — click to inspect alternate string positions`
            : `Fret ${note.fret} · ${note.conf}% confidence`;
          pillHtml = `
            <span class="tab-note-pill ${isSelected ? 'selected' : ''} ${isLowConf ? 'low-conf' : ''} ${isPlayhead ? 'playing-now' : ''}" data-note-id="${note.id}" title="${titleTip}">
              ${note.fret}${techSup}
            </span>
          `;
        }

        html += `<div class="tab-step-cell ${isBarStart ? 'bar-start' : ''} ${isBeatStart ? 'beat-start' : ''} ${isPlayhead ? 'playhead-col' : ''}" data-cell-str="${s}" data-cell-step="${step}">${pillHtml}</div>`;
      }
      html += `</div>`;
    }

    container.innerHTML = html;

    // Bind clicks on cells & notes
    container.querySelectorAll('.tab-step-cell').forEach(cell => {
      cell.addEventListener('click', () => {
        const s = parseInt(cell.dataset.cellStr, 10);
        const step = parseInt(cell.dataset.cellStep, 10);
        const existing = state.notes.find(n => n.stringIdx === s && n.step === step);
        if (existing) {
          selectNote(existing.id, true);
        } else {
          // Create new note right on this beat/string
          const newNote = {
            id: nextNoteId++,
            step,
            stringIdx: s,
            fret: 5,
            tech: '',
            conf: 100
          };
          state.notes.push(newNote);
          generateWaveformForCurrentTake();
          selectNote(newNote.id, true);
          updateTakeStats();
        }
      });
    });
  }

  function selectNote(noteId, audition = false) {
    state.selectedNoteId = noteId;
    state.digitBuffer = '';
    const note = state.notes.find(n => n.id === noteId);
    if (note && audition) {
      const midi = state.tuningMidis[note.stringIdx] + note.fret;
      audio.pluck(midi, { stringIdx: note.stringIdx, tech: note.tech, duration: 1.2 });
      vibrateStringVisual(note.stringIdx);
    }
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
  }

  function renderNoteInspector() {
    const note = state.notes.find(n => n.id === state.selectedNoteId);
    const titleEl = document.getElementById('inspNoteTitle');
    const fretValEl = document.getElementById('inspFretVal');
    const decBtn = document.getElementById('inspFretDec');
    const incBtn = document.getElementById('inspFretInc');
    const moveBtn = document.getElementById('moveAltStringBtn');
    const altPillsEl = document.getElementById('altPosPills');
    const confirmBtn = document.getElementById('confirmNoteBtn');
    const delBtn = document.getElementById('deleteNoteBtn');
    const techBtns = document.querySelectorAll('#techBtnGroup .tech-btn');

    if (!note) {
      titleEl.textContent = 'Click any note on the tab staff to inspect';
      fretValEl.textContent = '—';
      decBtn.disabled = true;
      incBtn.disabled = true;
      moveBtn.disabled = true;
      confirmBtn.disabled = true;
      delBtn.disabled = true;
      altPillsEl.innerHTML = `<span class="muted-copy">Select a note to compute string options</span>`;
      techBtns.forEach(b => { b.disabled = true; b.classList.remove('active'); });
      return;
    }

    const bar = Math.floor(note.step / 16) + 1;
    const beat = ((note.step % 16) / 4 + 1).toFixed(2).replace(/\.00$/, '');
    const midi = state.tuningMidis[note.stringIdx] + note.fret;
    const pitchName = midiToNoteName(midi);
    const hz = midiToFreq(midi).toFixed(1);
    const confTag = note.conf < 92
      ? `<span class="amber">Conf ${note.conf}% (Alt pos available)</span>`
      : `<span class="green">Conf ${note.conf}%</span>`;

    titleEl.innerHTML = `Bar ${bar} · Beat ${beat} &nbsp;|&nbsp; <strong>${pitchName}</strong> (${hz} Hz) &nbsp;|&nbsp; Str ${note.stringIdx + 1} · Fret ${note.fret} &nbsp;|&nbsp; ${confTag}`;
    fretValEl.textContent = note.fret;

    decBtn.disabled = note.fret <= 0;
    incBtn.disabled = note.fret >= 24;
    confirmBtn.disabled = note.conf >= 100;
    delBtn.disabled = false;

    techBtns.forEach(b => {
      b.disabled = false;
      b.classList.toggle('active', b.dataset.tech === (note.tech || ''));
    });

    // Compute exact same-pitch alternate string positions
    const alts = getAlternatePositions(midi, note.stringIdx);
    moveBtn.disabled = alts.length === 0;
    if (alts.length === 0) {
      altPillsEl.innerHTML = `<span class="muted-copy">Unique position on neck</span>`;
    } else {
      altPillsEl.innerHTML = alts.map(pos => `
        <button type="button" class="alt-pill-btn" data-alt-str="${pos.stringIdx}" data-alt-fret="${pos.fret}">
          Str ${pos.stringIdx + 1} · F${pos.fret}
        </button>
      `).join('');
      altPillsEl.querySelectorAll('.alt-pill-btn').forEach(btn => {
        btn.addEventListener('click', () => {
          moveSelectedNoteToPosition(parseInt(btn.dataset.altStr, 10), parseInt(btn.dataset.altFret, 10));
        });
      });
    }
  }

  function moveSelectedNoteToPosition(targetStr, targetFret) {
    const note = state.notes.find(n => n.id === state.selectedNoteId);
    if (!note) return;

    // Remove any duplicate note colliding on the exact target string/step
    state.notes = state.notes.filter(n => !(n.id !== note.id && n.step === note.step && n.stringIdx === targetStr));
    note.stringIdx = targetStr;
    note.fret = targetFret;
    note.conf = 100;

    const midi = state.tuningMidis[targetStr] + targetFret;
    audio.pluck(midi, { stringIdx: targetStr, tech: note.tech, duration: 1.2 });
    vibrateStringVisual(targetStr);

    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
    showToast(`Moved ${midiToNoteName(midi)} to String ${targetStr + 1} · Fret ${targetFret} (Verified 100%)`);
  }

  function setSelectedNoteFret(newFret) {
    const note = state.notes.find(n => n.id === state.selectedNoteId);
    if (!note) return;
    note.fret = Math.max(0, Math.min(24, newFret));
    note.conf = 100;
    const midi = state.tuningMidis[note.stringIdx] + note.fret;
    audio.pluck(midi, { stringIdx: note.stringIdx, tech: note.tech, duration: 1.0 });
    vibrateStringVisual(note.stringIdx);
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
  }

  function deleteSelectedNote() {
    if (state.selectedNoteId === null) return;
    state.notes = state.notes.filter(n => n.id !== state.selectedNoteId);
    state.selectedNoteId = null;
    generateWaveformForCurrentTake();
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
  }

  /* -------------------- TRANSPORT: PLAYBACK, RECORD TAKE & PUNCH-IN -------------------- */
  let transportTimer = null;
  let recordingSourcePattern = [];
  let lastLiveRecStep = -1;

  function updateTransportPosDisplay() {
    const bar = Math.floor(state.playheadStep / 16) + 1;
    const beat = Math.floor((state.playheadStep % 16) / 4) + 1;
    const sub = (state.playheadStep % 4) + 1;
    document.getElementById('transportPosReadout').textContent =
      `${String(bar).padStart(2, '0')} : ${beat} : ${sub}`;
  }

  function stepDurationMs() {
    return (60 / state.bpm / 4) * 1000;
  }

  function startPlayback() {
    if (state.isRecording) stopTransport();
    state.isPlaying = true;
    document.getElementById('playPauseBtn').classList.add('playing');
    document.getElementById('playBtnLabel').textContent = 'Pause';
    document.getElementById('playIconSvg').innerHTML =
      `<rect x="4" y="3" width="3" height="10" fill="currentColor"/><rect x="9.5" y="3" width="3" height="10" fill="currentColor"/>`;

    scheduleTransportTick();
  }

  function pausePlayback() {
    state.isPlaying = false;
    clearTimeout(transportTimer);
    document.getElementById('playPauseBtn').classList.remove('playing');
    document.getElementById('playBtnLabel').textContent = 'Play';
    document.getElementById('playIconSvg').innerHTML =
      `<path d="M4.5 3L13 8L4.5 13V3Z" fill="currentColor" />`;
    renderTabStaff();
  }

  function stopTransport() {
    state.isPlaying = false;
    state.isRecording = false;
    state.punchMode = false;
    clearTimeout(transportTimer);
    state.playheadStep = 0;

    document.getElementById('playPauseBtn').classList.remove('playing');
    document.getElementById('playBtnLabel').textContent = 'Play';
    document.getElementById('playIconSvg').innerHTML =
      `<path d="M4.5 3L13 8L4.5 13V3Z" fill="currentColor" />`;

    const recBtn = document.getElementById('recordTakeBtn');
    recBtn.classList.remove('recording');
    document.getElementById('recordBtnLabel').textContent = 'Record Take';

    updateTransportPosDisplay();
    renderTabStaff();
  }

  function startRecording(isPunch = false) {
    stopTransport();
    audio.ensureContext();
    state.isRecording = true;
    state.punchMode = isPunch;
    lastLiveRecStep = -1;

    const recBtn = document.getElementById('recordTakeBtn');
    recBtn.classList.add('recording');
    document.getElementById('recordBtnLabel').textContent = isPunch ? `Punch Bar ${state.punchBar + 1}` : 'Recording...';

    const startStep = isPunch ? state.punchBar * 16 : 0;
    const endStep = isPunch ? startStep + 16 : 64;
    state.playheadStep = startStep;

    // Prepare source riff for Demo Mode live transcription pass
    const baseTemplate = DEMO_TAKES[state.currentTakeKey].notes;
    if (isPunch) {
      // Clear only the punch-in bar and create a fresh musical variation for that bar!
      state.notes = state.notes.filter(n => n.step < startStep || n.step >= endStep);
      recordingSourcePattern = [
        { step: startStep + 0,  stringIdx: Math.min(4, state.stringCount - 1), fret: 5, tech: '',  conf: 99 },
        { step: startStep + 2,  stringIdx: Math.min(3, state.stringCount - 1), fret: 7, tech: 'h', conf: 98 },
        { step: startStep + 4,  stringIdx: Math.min(2, state.stringCount - 1), fret: 7, tech: '/', conf: 97 },
        { step: startStep + 6,  stringIdx: Math.min(2, state.stringCount - 1), fret: 9, tech: '',  conf: 86 },
        { step: startStep + 8,  stringIdx: Math.min(1, state.stringCount - 1), fret: 8, tech: 'b', conf: 97 },
        { step: startStep + 12, stringIdx: Math.min(1, state.stringCount - 1), fret: 7, tech: '~', conf: 99 },
        { step: startStep + 14, stringIdx: Math.min(2, state.stringCount - 1), fret: 7, tech: '',  conf: 98 }
      ];
      showToast(`Punch-In Recording Bar ${state.punchBar + 1}...`);
    } else {
      state.notes = [];
      state.selectedNoteId = null;
      state.waveformPeaks = new Array(192).fill(0.04);
      recordingSourcePattern = baseTemplate.map(n => ({ ...n }));
      showToast(state.liveInputActive
        ? 'Live Recording Armed — Play your guitar across 4 bars!'
        : 'Recording 4-Bar Demo Take — Transcribing Dry DI live...');
    }

    renderTabStaff();
    renderNoteInspector();
    scheduleTransportTick();
  }

  function scheduleTransportTick() {
    if (!state.isPlaying && !state.isRecording) return;

    const step = state.playheadStep;
    updateTransportPosDisplay();

    // Metronome click on quarter notes
    if (state.metronome && step % 4 === 0) {
      audio.playMetronomeClick(step % 16 === 0);
    }

    if (state.isPlaying) {
      const stepNotes = state.notes.filter(n => n.step === step && n.stringIdx < state.stringCount);
      stepNotes.forEach(n => {
        const midi = state.tuningMidis[n.stringIdx] + n.fret;
        audio.pluck(midi, { stringIdx: n.stringIdx, tech: n.tech, duration: 0.95, velocity: 0.84 });
        flashFretHighlight(n.stringIdx, n.fret, Math.max(240, stepDurationMs() * 1.6));
      });
      renderTabStaff();
    } else if (state.isRecording) {
      const waveIdx = Math.floor((step / 64) * 192);

      if (!state.liveInputActive) {
        // Real-time simulated guitar capture + live AI transcription appearing note by note
        const incoming = recordingSourcePattern.filter(n => n.step === step && n.stringIdx < state.stringCount);
        incoming.forEach(srcNote => {
          const newNote = {
            id: nextNoteId++,
            step: srcNote.step,
            stringIdx: srcNote.stringIdx,
            fret: srcNote.fret,
            tech: srcNote.tech || '',
            conf: srcNote.conf ?? 98
          };
          state.notes.push(newNote);
          const midi = state.tuningMidis[newNote.stringIdx] + newNote.fret;
          audio.pluck(midi, { stringIdx: newNote.stringIdx, tech: newNote.tech, duration: 0.95, velocity: 0.86 });
          flashFretHighlight(newNote.stringIdx, newNote.fret, Math.max(260, stepDurationMs() * 1.7));

          for (let k = 0; k < 6 && waveIdx + k < 192; k++) {
            state.waveformPeaks[waveIdx + k] = Math.max(state.waveformPeaks[waveIdx + k], 0.86 * Math.pow(0.76, k));
          }
        });
      } else {
        // Live Mic / Interface recording capture
        const pitch = audio.detectLivePitch();
        if (pitch && step !== lastLiveRecStep) {
          const midi = Math.round(freqToMidiFloat(pitch.freq));
          const pos = findBestPositionForMidi(midi);
          state.notes.push({
            id: nextNoteId++,
            step,
            stringIdx: pos.stringIdx,
            fret: pos.fret,
            tech: '',
            conf: Math.round(86 + pitch.confidence * 13)
          });
          lastLiveRecStep = step;
          flashFretHighlight(pos.stringIdx, pos.fret, 320);
          state.waveformPeaks[waveIdx] = Math.min(0.95, pitch.rms * 6.5);
        }
      }

      renderTabStaff();
      updateTakeStats();
    }

    // Advance playhead
    const endStep = state.isRecording && state.punchMode ? (state.punchBar + 1) * 16 : 64;
    const nextStep = step + 1;

    if (nextStep >= endStep) {
      if (state.isRecording) {
        const wasPunch = state.punchMode;
        const pBar = state.punchBar + 1;
        stopTransport();
        generateWaveformForCurrentTake();
        const firstAmbig = state.notes.find(n => n.conf < 92) || state.notes[0];
        if (firstAmbig) state.selectedNoteId = firstAmbig.id;
        renderTabStaff();
        renderNoteInspector();
        renderFretboard('recordFretboard', 'record');
        updateTakeStats();
        showToast(wasPunch
          ? `Punch-In Bar ${pBar} merged cleanly into take`
          : `4-Bar Take Transcribed · ${state.notes.length} notes captured`);
        return;
      } else if (state.loop) {
        state.playheadStep = 0;
      } else {
        stopTransport();
        return;
      }
    } else {
      state.playheadStep = nextStep;
    }

    transportTimer = setTimeout(scheduleTransportTick, stepDurationMs());
  }

  /* -------------------- EXPORT GENERATORS (ASCII, GP8, MUSICXML, BINARY MIDI) -------------------- */
  function generateAsciiTab() {
    const presetName = state.tuningPreset === 'custom'
      ? 'Custom Tuning'
      : TUNING_PRESETS[state.tuningPreset].name;
    const header = [
      `CHORALIM STUDIO — ACOUSTIC-AWARE GUITAR TABLATURE`,
      `Take:   ${DEMO_TAKES[state.currentTakeKey]?.title || 'Custom Recording'}`,
      `Tuning: ${presetName} (${state.stringCount}-String) | Tempo: ${state.bpm} BPM | 4/4`,
      ``
    ];

    const lines = [];
    for (let s = 0; s < state.stringCount; s++) {
      const lbl = midiToShortLabel(state.tuningMidis[s], s === 0).padEnd(2, ' ');
      let row = `${lbl}|`;
      for (let step = 0; step < 64; step++) {
        if (step > 0 && step % 16 === 0) row += '|';
        const note = state.notes.find(n => n.stringIdx === s && n.step === step);
        if (note) {
          const txt = `${note.fret}${note.tech && note.tech !== 'PM' ? note.tech : ''}`;
          row += txt.padEnd(3, '-');
        } else {
          row += '---';
        }
      }
      row += '|';
      lines.push(row);
    }

    return [...header, ...lines].join('\n');
  }

  function generateGp8Spec() {
    const payload = {
      format: 'GuitarPro8-ChoralimPackage',
      version: '8.1.2',
      score: {
        title: DEMO_TAKES[state.currentTakeKey]?.title || 'Choralim Take',
        tempoBpm: state.bpm,
        timeSignature: '4/4',
        track: {
          name: document.getElementById('profileNameInput')?.value || 'Electric Guitar',
          strings: state.stringCount,
          tuningMidis: state.tuningMidis.slice(0, state.stringCount),
          tuningLabels: state.tuningMidis.slice(0, state.stringCount).map(midiToNoteName)
        },
        measures: [0, 1, 2, 3].map(bar => ({
          number: bar + 1,
          events: state.notes
            .filter(n => n.step >= bar * 16 && n.step < (bar + 1) * 16)
            .sort((a, b) => a.step - b.step)
            .map(n => ({
              sixteenthOffset: n.step - bar * 16,
              string: n.stringIdx + 1,
              fret: n.fret,
              pitch: midiToNoteName(state.tuningMidis[n.stringIdx] + n.fret),
              technique: n.tech || 'normal',
              confidence: n.conf
            }))
        }))
      }
    };
    return JSON.stringify(payload, null, 2);
  }

  function generateMusicXml() {
    const pitchStep = m => ['C', 'C', 'D', 'E', 'E', 'F', 'F', 'G', 'A', 'A', 'B', 'B'][m % 12];
    const pitchAlter = m => [0, 1, 0, -1, 0, 0, 1, 0, -1, 0, -1, 0][m % 12];

    const tuningXml = state.tuningMidis.slice(0, state.stringCount).map((m, idx) => {
      const lineNum = state.stringCount - idx;
      const alt = pitchAlter(m);
      return `          <staff-tuning line="${lineNum}">
            <tuning-step>${pitchStep(m)}</tuning-step>${alt !== 0 ? `\n            <tuning-alter>${alt}</tuning-alter>` : ''}
            <tuning-octave>${Math.floor(m / 12) - 1}</tuning-octave>
          </staff-tuning>`;
    }).join('\n');

    let measuresXml = '';
    for (let bar = 0; bar < 4; bar++) {
      const barNotes = state.notes
        .filter(n => n.step >= bar * 16 && n.step < (bar + 1) * 16)
        .sort((a, b) => a.step - b.step || a.stringIdx - b.stringIdx);

      const notesXml = barNotes.map((n, i) => {
        const midi = state.tuningMidis[n.stringIdx] + n.fret;
        const alt = pitchAlter(midi);
        const isChord = i > 0 && barNotes[i - 1].step === n.step;
        return `      <note>${isChord ? '\n        <chord/>' : ''}
        <pitch>
          <step>${pitchStep(midi)}</step>${alt !== 0 ? `\n          <alter>${alt}</alter>` : ''}
          <octave>${Math.floor(midi / 12) - 1}</octave>
        </pitch>
        <duration>1</duration>
        <type>16th</type>
        <notations>
          <technical>
            <string>${n.stringIdx + 1}</string>
            <fret>${n.fret}</fret>
          </technical>
        </notations>
      </note>`;
      }).join('\n');

      measuresXml += `    <measure number="${bar + 1}">
${bar === 0 ? `      <attributes>
        <divisions>4</divisions>
        <time><beats>4</beats><beat-type>4</beat-type></time>
        <clef><sign>TAB</sign><line>5</line></clef>
        <staff-details>
          <staff-lines>${state.stringCount}</staff-lines>
${tuningXml}
        </staff-details>
      </attributes>
      <direction placement="above">
        <sound tempo="${state.bpm}"/>
      </direction>\n` : ''}${notesXml || '      <note><rest/><duration>16</duration><type>whole</type></note>'}
    </measure>\n`;
    }

    return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE score-partwise PUBLIC "-//Recordare//DTD MusicXML 4.0 Partwise//EN" "http://www.musicxml.org/dtds/partwise.dtd">
<score-partwise version="4.0">
  <work><work-title>Choralim Studio Transcription</work-title></work>
  <part-list>
    <score-part id="P1"><part-name>Electric Guitar (${state.stringCount}-String)</part-name></score-part>
  </part-list>
  <part id="P1">
${measuresXml}  </part>
</score-partwise>`;
  }

  function buildMidiBinary() {
    // Generate real valid Standard MIDI File (Format 0, 480 TPQ)
    const tpq = 480;
    const stepTicks = tpq / 4; // 16th note = 120 ticks
    const events = [];

    // Tempo meta event
    const usPerBeat = Math.round(60000000 / state.bpm);
    events.push({
      tick: 0,
      bytes: [0xFF, 0x51, 0x03, (usPerBeat >> 16) & 0xFF, (usPerBeat >> 8) & 0xFF, usPerBeat & 0xFF]
    });

    // Program change: Clean Electric Guitar (GM 27)
    events.push({ tick: 0, bytes: [0xC0, 27] });

    state.notes.forEach(n => {
      if (n.stringIdx >= state.stringCount) return;
      const midi = state.tuningMidis[n.stringIdx] + n.fret;
      const start = n.step * stepTicks;
      const dur = n.tech === 'PM' ? stepTicks : stepTicks * 2;
      events.push({ tick: start, bytes: [0x90, midi, 96] });
      events.push({ tick: start + dur, bytes: [0x80, midi, 0] });
    });

    events.sort((a, b) => a.tick - b.tick);

    const writeVlq = (val, out) => {
      let buf = val & 0x7F;
      while ((val >>= 7) > 0) {
        buf <<= 8;
        buf |= (val & 0x7F) | 0x80;
      }
      while (true) {
        out.push(buf & 0xFF);
        if (buf & 0x80) buf >>= 8;
        else break;
      }
    };

    const track = [];
    let lastTick = 0;
    events.forEach(ev => {
      writeVlq(ev.tick - lastTick, track);
      lastTick = ev.tick;
      ev.bytes.forEach(b => track.push(b));
    });
    // End of track
    track.push(0x00, 0xFF, 0x2F, 0x00);

    const header = [
      0x4D, 0x54, 0x68, 0x64, 0x00, 0x00, 0x00, 0x06,
      0x00, 0x00, 0x00, 0x01, (tpq >> 8) & 0xFF, tpq & 0xFF
    ];
    const len = track.length;
    const trkHeader = [
      0x4D, 0x54, 0x72, 0x6B,
      (len >> 24) & 0xFF, (len >> 16) & 0xFF, (len >> 8) & 0xFF, len & 0xFF
    ];
    return new Uint8Array([...header, ...trkHeader, ...track]);
  }

  function renderExportPreview() {
    const codeEl = document.getElementById('exportPreviewCode');
    const subEl = document.getElementById('exportSubtitle');
    const metaEl = document.getElementById('exportMetaNote');
    const presetName = state.tuningPreset === 'custom' ? 'Custom' : TUNING_PRESETS[state.tuningPreset].name;
    subEl.textContent = `${state.stringCount}-String · ${presetName} · ${state.bpm} BPM · ${state.notes.length} Notes`;

    if (state.exportFormat === 'ascii') {
      codeEl.textContent = generateAsciiTab();
      metaEl.textContent = 'Aligned monospace ASCII Tab (.txt) · Ready to copy or download';
    } else if (state.exportFormat === 'gp') {
      codeEl.textContent = generateGp8Spec();
      metaEl.textContent = 'Guitar Pro 8 structured track & technique manifest (.gp.json)';
    } else if (state.exportFormat === 'musicxml') {
      codeEl.textContent = generateMusicXml();
      metaEl.textContent = 'Valid MusicXML 4.0 score-partwise with <string> & <fret> technical tags';
    } else {
      const midiBytes = buildMidiBinary();
      const hexPreview = Array.from(midiBytes.slice(0, 96))
        .map(b => b.toString(16).padStart(2, '0').toUpperCase())
        .join(' ');
      codeEl.textContent =
        `STANDARD MIDI FILE (FORMAT 0 · 480 TPQ · GM PROGRAM 27 ELECTRIC GUITAR)\n` +
        `Binary Size: ${midiBytes.length} bytes | Notes Encoded: ${state.notes.length} | Tempo: ${state.bpm} BPM\n\n` +
        `Header & Track Hex Dump:\n${hexPreview} ...`;
      metaEl.textContent = `Real playable binary .mid file (${midiBytes.length} bytes) ready for DAW import`;
    }
  }

  function downloadCurrentExport() {
    const baseName = `choralim-${state.currentTakeKey}-${state.bpm}bpm`;
    let blob;
    let filename;

    if (state.exportFormat === 'ascii') {
      blob = new Blob([generateAsciiTab()], { type: 'text/plain;charset=utf-8' });
      filename = `${baseName}.txt`;
    } else if (state.exportFormat === 'gp') {
      blob = new Blob([generateGp8Spec()], { type: 'application/json;charset=utf-8' });
      filename = `${baseName}.gp.json`;
    } else if (state.exportFormat === 'musicxml') {
      blob = new Blob([generateMusicXml()], { type: 'application/xml;charset=utf-8' });
      filename = `${baseName}.musicxml`;
    } else {
      blob = new Blob([buildMidiBinary()], { type: 'audio/midi' });
      filename = `${baseName}.mid`;
    }

    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    showToast(`Downloaded ${filename}`);
  }

  /* -------------------- REAL-TIME 60FPS CANVAS VISUALIZERS -------------------- */
  let liveLockStableFrames = 0;

  function renderFrame() {
    drawHeaderPeakMeter();

    if (state.liveInputActive) {
      pollLiveInputPitch();
    }

    if (state.workspace === 'calibrate') {
      drawStrobeTuner();
      drawHarmonicSpectrum();
    } else if (state.workspace === 'signal') {
      drawDryDiOscilloscope();
    } else if (state.workspace === 'record') {
      drawRecordWaveform();
    }

    requestAnimationFrame(renderFrame);
  }

  function pollLiveInputPitch() {
    const det = audio.detectLivePitch();
    if (!det) {
      liveLockStableFrames = 0;
      return;
    }
    const midiFloat = freqToMidiFloat(det.freq);
    const nearestMidi = Math.round(midiFloat);
    const cents = (midiFloat - nearestMidi) * 100;

    // Find closest string in current tuning
    let bestStr = state.selectedCalString;
    let bestDiff = 999;
    for (let s = 0; s < state.stringCount; s++) {
      const diff = Math.abs(state.tuningMidis[s] - nearestMidi);
      if (diff < bestDiff) {
        bestDiff = diff;
        bestStr = s;
      }
    }

    if (state.workspace === 'calibrate') {
      const targetHz = midiToFreq(nearestMidi);
      const isClose = bestDiff === 0 && Math.abs(cents) <= 6;
      if (isClose) liveLockStableFrames++;
      else liveLockStableFrames = 0;

      const locked = liveLockStableFrames > 14;
      updateTunerTarget(bestStr, midiToNoteName(nearestMidi), det.freq, targetHz, cents, locked, state.measuredB[bestStr]);
      if (locked && !state.calibratedStrings.has(bestStr)) {
        lockCalibratedString(bestStr);
        showToast(`Live Input Locked String ${bestStr + 1} (${midiToNoteName(nearestMidi)})`);
      }
    }
  }

  function drawHeaderPeakMeter() {
    const canvas = document.getElementById('headerPeakMeter');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;

    let rms = 0;
    const analyser = audio.liveAnalyser || audio.diAnalyser;
    if (analyser) {
      const td = new Float32Array(256);
      analyser.getFloatTimeDomainData(td);
      let sum = 0;
      for (let i = 0; i < td.length; i++) sum += td[i] * td[i];
      rms = Math.sqrt(sum / td.length);
    }

    // Subtle idle studio noise floor so meter feels alive
    const level = Math.min(1.05, rms * 4.4 + 0.03 + Math.random() * 0.012);
    if (level > audio.peakDisplay) audio.peakDisplay = level;
    else audio.peakDisplay *= 0.89;

    if (level > audio.peakHold) audio.peakHold = level;
    else audio.peakHold = Math.max(audio.peakDisplay, audio.peakHold - 0.006);

    const clipLed = document.getElementById('headerClipLed');
    if (level > 0.96) audio.clipUntil = performance.now() + 900;
    clipLed.classList.toggle('clipped', performance.now() < audio.clipUntil);

    ctx.clearRect(0, 0, w, h);

    // Draw 18 crisp segmented studio LEDs
    const segs = 18;
    const gap = 1.5;
    const segW = (w - (segs - 1) * gap) / segs;
    const activeSegs = Math.round(Math.min(1, audio.peakDisplay) * segs);
    const holdSeg = Math.min(segs - 1, Math.floor(Math.min(1, audio.peakHold) * segs));

    for (let i = 0; i < segs; i++) {
      const x = i * (segW + gap);
      let color = '#4FDC8B';
      if (i >= 15) color = '#FF5B4F';
      else if (i >= 11) color = '#FF8F45';

      const isLit = i < activeSegs || (i === holdSeg && audio.peakHold > 0.08);
      ctx.fillStyle = isLit ? color : 'rgba(255,255,255,0.07)';
      ctx.fillRect(x, 3, segW, h - 6);
    }
  }

  function drawStrobeTuner() {
    const canvas = document.getElementById('tunerStrobeCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;

    // Smooth needle spring damping
    state.tuner.displayCents += (state.tuner.cents - state.tuner.displayCents) * 0.18;
    const clamped = Math.max(-50, Math.min(50, state.tuner.displayCents));
    const norm = (clamped + 50) / 100; // 0..1

    ctx.clearRect(0, 0, w, h);

    // Center locked sweet-spot band (±3¢)
    const centerX = w / 2;
    const sweetHalf = w * 0.035;
    ctx.fillStyle = Math.abs(clamped) <= 3.0 ? 'rgba(79, 220, 139, 0.14)' : 'rgba(255, 255, 255, 0.03)';
    ctx.fillRect(centerX - sweetHalf, 4, sweetHalf * 2, h - 8);

    // Precision tick marks
    for (let c = -50; c <= 50; c += 2) {
      const x = ((c + 50) / 100) * w;
      const major = c % 10 === 0;
      const isZero = c === 0;
      ctx.strokeStyle = isZero
        ? '#4FDC8B'
        : major ? 'rgba(255,255,255,0.28)' : 'rgba(255,255,255,0.09)';
      ctx.lineWidth = isZero ? 1.8 : 1;
      ctx.beginPath();
      ctx.moveTo(x, major ? 8 : 16);
      ctx.lineTo(x, h - (major ? 8 : 16));
      ctx.stroke();
    }

    // Active strobe illumination bar from center to needle
    const needleX = norm * w;
    const inTune = Math.abs(clamped) <= 3.0;
    ctx.fillStyle = inTune ? 'rgba(79, 220, 139, 0.25)' : 'rgba(255, 143, 69, 0.22)';
    ctx.fillRect(Math.min(centerX, needleX), h / 2 - 4, Math.abs(needleX - centerX), 8);

    // Needle cursor
    ctx.strokeStyle = inTune ? '#4FDC8B' : '#FF8F45';
    ctx.lineWidth = 2.5;
    ctx.beginPath();
    ctx.moveTo(needleX, 4);
    ctx.lineTo(needleX, h - 4);
    ctx.stroke();

    // Specular head diamond
    ctx.fillStyle = inTune ? '#4FDC8B' : '#FFD9B8';
    ctx.beginPath();
    ctx.moveTo(needleX, 2);
    ctx.lineTo(needleX - 4, 8);
    ctx.lineTo(needleX + 4, 8);
    ctx.closePath();
    ctx.fill();
  }

  function drawHarmonicSpectrum() {
    const canvas = document.getElementById('harmonicSpectrumCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;
    const padL = 36;
    const padR = 16;
    const padT = 18;
    const padB = 26;
    const plotW = w - padL - padR;
    const plotH = h - padT - padB;

    ctx.clearRect(0, 0, w, h);

    // Subtle gridlines
    ctx.strokeStyle = 'rgba(255,255,255,0.055)';
    ctx.lineWidth = 1;
    for (let i = 0; i <= 4; i++) {
      const y = padT + (plotH * i) / 4;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(w - padR, y);
      ctx.stroke();
    }

    // Live FFT background trace if audio running
    const analyser = audio.liveAnalyser || audio.diAnalyser;
    let liveEnergy = 0;
    if (analyser) {
      const freqData = new Uint8Array(analyser.frequencyBinCount);
      analyser.getByteFrequencyData(freqData);
      ctx.beginPath();
      const binsToShow = 160;
      for (let i = 0; i < binsToShow; i++) {
        const val = freqData[i] / 255;
        liveEnergy += val;
        const x = padL + (i / (binsToShow - 1)) * plotW;
        const y = padT + plotH - val * plotH * 0.88;
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.strokeStyle = 'rgba(127, 181, 255, 0.34)';
      ctx.lineWidth = 1.2;
      ctx.stroke();
      liveEnergy /= binsToShow;
    }

    // Draw 8 Harmonic Partials H1..H8 with realistic decay envelope after pluck
    const elapsed = (performance.now() - state.tuner.lastPluckTime) / 1000;
    const pluckEnv = Math.max(0.28, Math.exp(-elapsed * 0.72) + liveEnergy * 1.4);
    const B = state.tuner.activeB || 1.84e-4;

    const partialAmps = [0.95, 0.78, 0.64, 0.48, 0.39, 0.29, 0.21, 0.14];
    ctx.font = '10px "JetBrains Mono", monospace';
    ctx.textAlign = 'center';

    for (let n = 1; n <= 8; n++) {
      const x = padL + ((n - 0.5) / 8) * plotW;
      const amp = Math.min(0.96, partialAmps[n - 1] * pluckEnv);
      const barH = amp * plotH;
      const barW = 14;

      const grad = ctx.createLinearGradient(0, padT + plotH - barH, 0, padT + plotH);
      grad.addColorStop(0, n === 1 ? '#FFD9B8' : '#FF8F45');
      grad.addColorStop(1, 'rgba(255, 143, 69, 0.08)');
      ctx.fillStyle = grad;
      ctx.fillRect(x - barW / 2, padT + plotH - barH, barW, barH);

      ctx.fillStyle = 'rgba(243, 241, 238, 0.65)';
      ctx.fillText(`H${n}`, x, h - 8);
    }

    // Overlay Fletcher Inharmonicity Stretch Curve: deltaCents(n) = 1200 * log2(sqrt(1 + B * n^2))
    ctx.beginPath();
    for (let i = 0; i <= 60; i++) {
      const n = 1 + (i / 60) * 7;
      const centsStretch = 1200 * Math.log2(Math.sqrt(1 + B * n * n));
      const x = padL + ((n - 0.5) / 8) * plotW;
      const y = padT + plotH - Math.min(0.92, centsStretch / 14) * plotH;
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.strokeStyle = '#4FDC8B';
    ctx.lineWidth = 2;
    ctx.stroke();

    // Curve data dots on integer harmonics
    for (let n = 1; n <= 8; n++) {
      const centsStretch = 1200 * Math.log2(Math.sqrt(1 + B * n * n));
      const x = padL + ((n - 0.5) / 8) * plotW;
      const y = padT + plotH - Math.min(0.92, centsStretch / 14) * plotH;
      ctx.fillStyle = '#4FDC8B';
      ctx.beginPath();
      ctx.arc(x, y, 2.7, 0, Math.PI * 2);
      ctx.fill();
    }

    // Axis label
    ctx.fillStyle = '#85817C';
    ctx.textAlign = 'left';
    ctx.fillText('dB', 8, padT + 8);
    ctx.fillStyle = '#4FDC8B';
    ctx.textAlign = 'right';
    ctx.fillText('Fletcher Curve (¢ stretch)', w - padR, padT + 8);
  }

  function drawDryDiOscilloscope() {
    const canvas = document.getElementById('dryDiWaveformCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Center hairline
    ctx.strokeStyle = 'rgba(127, 181, 255, 0.16)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(0, h / 2);
    ctx.lineTo(w, h / 2);
    ctx.stroke();

    const analyser = audio.liveAnalyser || audio.diAnalyser;
    let peak = 0;
    ctx.beginPath();
    if (analyser) {
      const td = new Float32Array(256);
      analyser.getFloatTimeDomainData(td);
      for (let i = 0; i < td.length; i++) {
        const v = td[i];
        if (Math.abs(v) > peak) peak = Math.abs(v);
        const x = (i / (td.length - 1)) * w;
        const y = h / 2 - v * (h * 0.44);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
    } else {
      const t = performance.now() * 0.002;
      for (let i = 0; i < 120; i++) {
        const x = (i / 119) * w;
        const y = h / 2 + Math.sin(i * 0.25 + t) * 2.2;
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
    }
    ctx.strokeStyle = '#7FB5FF';
    ctx.lineWidth = 1.4;
    ctx.stroke();

    const dbfs = peak > 0.002 ? Math.max(-54, Math.min(-0.5, 20 * Math.log10(peak))).toFixed(1) : '-48.2';
    document.getElementById('diTapTelemetry').textContent =
      `${dbfs} dBFS · Clean Harmonic Extraction · Active`;
  }

  function drawRecordWaveform() {
    const canvas = document.getElementById('recordWaveformCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Highlight Punch-In Bar region subtly
    const barW = w / 4;
    ctx.fillStyle = state.punchMode && state.isRecording
      ? 'rgba(255, 91, 79, 0.14)'
      : 'rgba(255, 143, 69, 0.045)';
    ctx.fillRect(state.punchBar * barW, 0, barW, h);

    // Bar vertical lines
    for (let b = 1; b < 4; b++) {
      ctx.strokeStyle = 'rgba(255,255,255,0.14)';
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(b * barW, 0);
      ctx.lineTo(b * barW, h);
      ctx.stroke();
    }

    // Center line
    ctx.strokeStyle = 'rgba(127, 181, 255, 0.14)';
    ctx.beginPath();
    ctx.moveTo(0, h / 2);
    ctx.lineTo(w, h / 2);
    ctx.stroke();

    // Waveform bars
    const peaks = state.waveformPeaks;
    const stepW = w / peaks.length;
    for (let i = 0; i < peaks.length; i++) {
      const amp = peaks[i];
      const bh = Math.max(2, amp * (h - 10));
      const x = i * stepW;
      const inPlayedZone = (i / peaks.length) <= (state.playheadStep / 64);
      ctx.fillStyle = state.isRecording && inPlayedZone
        ? 'rgba(255, 91, 79, 0.78)'
        : inPlayedZone && state.isPlaying
          ? 'rgba(255, 174, 120, 0.82)'
          : 'rgba(127, 181, 255, 0.56)';
      ctx.fillRect(x, (h - bh) / 2, Math.max(1.5, stepW - 1.5), bh);
    }

    // Playhead line
    const phX = (state.playheadStep / 64) * w;
    ctx.strokeStyle = state.isRecording ? '#FF5B4F' : '#FF8F45';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(phX, 0);
    ctx.lineTo(phX, h);
    ctx.stroke();
  }

  /* -------------------- EVENT WIRING & INITIALIZATION -------------------- */
  function bindGlobalEvents() {
    // Workspace Tab Switcher
    document.querySelectorAll('.ws-tab').forEach(tab => {
      tab.addEventListener('click', () => {
        const ws = tab.dataset.workspace;
        state.workspace = ws;
        document.querySelectorAll('.ws-tab').forEach(t => {
          const active = t.dataset.workspace === ws;
          t.classList.toggle('active', active);
          t.setAttribute('aria-selected', String(active));
        });
        document.querySelectorAll('.workspace-pane').forEach(p => {
          p.classList.toggle('active', p.id === `ws-${ws}`);
        });
      });
    });

    // Audio Source Selector
    document.getElementById('audioSourceSelect').addEventListener('change', (e) => {
      state.audioSource = e.target.value;
      const spec = AUDIO_SOURCES[state.audioSource];
      document.getElementById('engineTelemetry').textContent = spec.telemetry;
      document.getElementById('signalInputLabel').textContent = spec.label;

      state.acousticMicMode = spec.isMic;
      updateAcousticMicUi();
      showToast(`Audio Source: ${spec.label}`);
    });

    // Header Input Gain Rotary Knob
    const gainKnob = document.querySelector('[data-knob="inputGain"]');
    bindRotaryKnob(gainKnob, (val) => {
      state.inputGainDb = val;
      const sign = val >= 0 ? '+' : '';
      document.getElementById('inputGainReadout').textContent = `${sign}${val.toFixed(1)} dB`;
      audio.syncDspParams();
    });

    // Live Input Toggle (real getUserMedia + graceful fallback)
    const liveBtn = document.getElementById('liveInputToggle');
    liveBtn.addEventListener('click', async () => {
      if (state.liveInputActive) {
        audio.disableLiveInput();
        state.liveInputActive = false;
        liveBtn.classList.remove('active');
        liveBtn.setAttribute('aria-pressed', 'false');
        liveBtn.querySelector('.live-label').textContent = 'Use Live Input';
        document.getElementById('footerEngineDot').classList.remove('live');
        document.getElementById('footerStatusText').textContent =
          'Studio Demo Engine Ready · Karplus-Strong Synthesis + Web Audio DSP';
        document.getElementById('tunerSourceHint').textContent =
          'Studio Demo Engine · Click any string or enable Live Input';
        showToast('Switched back to Studio Demo Engine');
        return;
      }

      try {
        await audio.enableLiveInput();
        state.liveInputActive = true;
        liveBtn.classList.add('active');
        liveBtn.setAttribute('aria-pressed', 'true');
        liveBtn.querySelector('.live-label').textContent = 'Live Input Active';
        document.getElementById('footerEngineDot').classList.add('live');
        document.getElementById('footerStatusText').textContent =
          'Live Audio Interface / Mic Connected · Autocorrelation Pitch Tracking Active';
        document.getElementById('tunerSourceHint').textContent =
          'Live Mic / Interface Active · Play open strings to calibrate automatically';
        showToast('Live Audio Input enabled — play your guitar!');
      } catch (_) {
        showToast('Mic permission unavailable — continuing with Studio Demo Engine');
      }
    });

    // Workspace 01 Controls
    document.querySelectorAll('#stringCountControl .seg-btn').forEach(btn => {
      btn.addEventListener('click', () => applyStringCount(parseInt(btn.dataset.strings, 10)));
    });

    document.getElementById('tuningPresetSelect').addEventListener('change', (e) => {
      applyTuningPreset(e.target.value);
    });

    document.getElementById('acousticModeToggle').addEventListener('click', () => {
      state.acousticMicMode = !state.acousticMicMode;
      updateAcousticMicUi();
    });

    document.getElementById('measureNoiseBtn').addEventListener('click', () => {
      const floor = (-64.5 + Math.random() * 4.2).toFixed(1);
      const ready = (92.8 + Math.random() * 4.5).toFixed(1);
      document.getElementById('roomNoiseFloorVal').textContent = `${floor} dBFS`;
      document.getElementById('micReadinessVal').textContent = `${ready}% · Optimal`;
      showToast(`Room Noise Profile captured (${floor} dBFS)`);
    });

    document.getElementById('pluckSelectedBtn').addEventListener('click', () => {
      pluckOpenStringForCalibration(state.selectedCalString);
    });

    document.getElementById('autoCalibrateBtn').addEventListener('click', runAutoCalibrateAll);

    document.getElementById('resetCalibrationBtn').addEventListener('click', () => {
      state.calibratedStrings.clear();
      renderCalibrationMatrix();
      showToast('Calibration reset — pluck each string to re-lock');
    });

    document.getElementById('saveProfileBtn').addEventListener('click', () => {
      const name = document.getElementById('profileNameInput').value.trim() || 'Custom Guitar Profile';
      document.getElementById('profileSaveNote').textContent = `Saved "${name}" · Active in Engine`;
      showToast(`Acoustic profile saved: ${name}`);
    });

    // Workspace 02 Controls
    document.querySelectorAll('#monitorPathCompare .seg-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        state.auditionPath = btn.dataset.path;
        document.querySelectorAll('#monitorPathCompare .seg-btn').forEach(b => {
          b.classList.toggle('active', b.dataset.path === state.auditionPath);
        });
        audio.syncDspParams();
        strumTestChord();
        showToast(state.auditionPath === 'dry'
          ? 'Auditioning Path A: Raw Lossless Dry DI'
          : 'Auditioning Path B: Full VST3 / AU Amp Chain');
      });
    });

    document.getElementById('strumTestChordBtn').addEventListener('click', strumTestChord);
    document.getElementById('pluckRiffSignalBtn').addEventListener('click', playSignalBluesLick);
    document.getElementById('openPluginDrawerBtn').addEventListener('click', openPluginDrawerModal);
    document.getElementById('nativeStrumBtn').addEventListener('click', strumTestChord);

    document.querySelectorAll('#nativeAmpSwitch .seg-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        const amp = state.plugins.find(p => p.id === 'slot_mayer');
        if (!amp) return;
        amp.ampModel = btn.dataset.amp;
        audio.syncDspParams();
        renderPluginRack();
        syncNativeUiModalContent();
      });
    });

    // Workspace 03 Transport & Controls
    document.getElementById('recordTakeBtn').addEventListener('click', () => {
      if (state.isRecording) stopTransport();
      else startRecording(false);
    });

    document.getElementById('playPauseBtn').addEventListener('click', () => {
      if (state.isPlaying) pausePlayback();
      else startPlayback();
    });

    document.getElementById('stopTransportBtn').addEventListener('click', stopTransport);

    document.getElementById('bpmDecBtn').addEventListener('click', () => setBpm(state.bpm - 2));
    document.getElementById('bpmIncBtn').addEventListener('click', () => setBpm(state.bpm + 2));
    document.getElementById('bpmInput').addEventListener('change', (e) => setBpm(parseInt(e.target.value, 10) || 88));

    document.getElementById('loopToggleBtn').addEventListener('click', (e) => {
      state.loop = !state.loop;
      e.currentTarget.classList.toggle('active', state.loop);
      e.currentTarget.setAttribute('aria-pressed', String(state.loop));
    });

    document.getElementById('metroToggleBtn').addEventListener('click', (e) => {
      state.metronome = !state.metronome;
      e.currentTarget.classList.toggle('active', state.metronome);
      e.currentTarget.setAttribute('aria-pressed', String(state.metronome));
    });

    document.getElementById('punchBarSelect').addEventListener('change', (e) => {
      state.punchBar = parseInt(e.target.value, 10);
      renderTabStaff();
    });

    document.getElementById('punchInBtn').addEventListener('click', () => {
      startRecording(true);
    });

    document.getElementById('demoTakeSelect').addEventListener('change', (e) => {
      loadDemoTake(e.target.value);
    });

    // Clickable waveform scrub
    document.getElementById('recordWaveformWrap').addEventListener('click', (e) => {
      const rect = e.currentTarget.getBoundingClientRect();
      const ratio = Math.max(0, Math.min(0.99, (e.clientX - rect.left) / rect.width));
      state.playheadStep = Math.floor(ratio * 64);
      updateTransportPosDisplay();
      renderTabStaff();
    });

    // Note Inspector Controls
    document.getElementById('inspFretDec').addEventListener('click', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (note) setSelectedNoteFret(note.fret - 1);
    });
    document.getElementById('inspFretInc').addEventListener('click', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (note) setSelectedNoteFret(note.fret + 1);
    });
    document.getElementById('moveAltStringBtn').addEventListener('click', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (!note) return;
      const midi = state.tuningMidis[note.stringIdx] + note.fret;
      const alts = getAlternatePositions(midi, note.stringIdx);
      if (alts.length > 0) {
        moveSelectedNoteToPosition(alts[0].stringIdx, alts[0].fret);
      }
    });

    document.querySelectorAll('#techBtnGroup .tech-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        const note = state.notes.find(n => n.id === state.selectedNoteId);
        if (!note) return;
        note.tech = btn.dataset.tech;
        note.conf = 100;
        const midi = state.tuningMidis[note.stringIdx] + note.fret;
        audio.pluck(midi, { stringIdx: note.stringIdx, tech: note.tech, duration: 1.1 });
        renderTabStaff();
        renderNoteInspector();
        updateTakeStats();
      });
    });

    document.getElementById('confirmNoteBtn').addEventListener('click', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (!note) return;
      note.conf = 100;
      renderTabStaff();
      renderNoteInspector();
      updateTakeStats();
      showToast('Note position verified (100%)');
    });

    document.getElementById('deleteNoteBtn').addEventListener('click', deleteSelectedNote);

    // Export Modal
    document.getElementById('openExportBtn').addEventListener('click', () => {
      renderExportPreview();
      document.getElementById('exportModal').classList.remove('hidden');
    });

    document.querySelectorAll('#exportFormatTabs .export-tab').forEach(tab => {
      tab.addEventListener('click', () => {
        state.exportFormat = tab.dataset.format;
        document.querySelectorAll('#exportFormatTabs .export-tab').forEach(t => {
          t.classList.toggle('active', t.dataset.format === state.exportFormat);
        });
        renderExportPreview();
      });
    });

    document.getElementById('copyExportBtn').addEventListener('click', async () => {
      const text = document.getElementById('exportPreviewCode').textContent;
      try {
        await navigator.clipboard.writeText(text);
        showToast('Copied export to clipboard');
      } catch (_) {
        showToast('Select text to copy (clipboard restricted in file://)');
      }
    });

    document.getElementById('downloadExportBtn').addEventListener('click', downloadCurrentExport);

    // Modal close buttons & backdrop click
    document.querySelectorAll('[data-close-modal]').forEach(btn => {
      btn.addEventListener('click', () => {
        document.getElementById(btn.dataset.closeModal).classList.add('hidden');
      });
    });

    document.querySelectorAll('.modal-backdrop').forEach(backdrop => {
      backdrop.addEventListener('click', (e) => {
        if (e.target === backdrop) backdrop.classList.add('hidden');
      });
    });

    // Global Keyboard Shortcuts (Spacebar Play/Pause, 0-24 Fret Editing, Delete, Escape)
    window.addEventListener('keydown', (e) => {
      const tag = e.target.tagName;
      const inInput = tag === 'INPUT' || tag === 'SELECT' || tag === 'TEXTAREA';

      if (e.key === 'Escape') {
        document.querySelectorAll('.modal-backdrop').forEach(m => m.classList.add('hidden'));
        return;
      }

      if (inInput) return;

      if (e.code === 'Space' && state.workspace === 'record') {
        e.preventDefault();
        if (state.isPlaying) pausePlayback();
        else startPlayback();
        return;
      }

      if (state.workspace === 'record' && state.selectedNoteId !== null) {
        if (e.key === 'Backspace' || e.key === 'Delete') {
          e.preventDefault();
          deleteSelectedNote();
          return;
        }
        if (/^[0-9]$/.test(e.key)) {
          e.preventDefault();
          clearTimeout(state.digitTimer);
          const combined = state.digitBuffer + e.key;
          const parsed = parseInt(combined, 10);
          if (parsed <= 24) {
            state.digitBuffer = combined;
            setSelectedNoteFret(parsed);
          } else {
            state.digitBuffer = e.key;
            setSelectedNoteFret(parseInt(e.key, 10));
          }
          state.digitTimer = setTimeout(() => { state.digitBuffer = ''; }, 700);
        }
      }
    });
  }

  function updateAcousticMicUi() {
    const panel = document.getElementById('acousticMicPanel');
    const btn = document.getElementById('acousticModeToggle');
    panel.classList.toggle('hidden', !state.acousticMicMode);
    btn.classList.toggle('active', state.acousticMicMode);
    btn.setAttribute('aria-pressed', String(state.acousticMicMode));
  }

  function setBpm(val) {
    state.bpm = Math.max(50, Math.min(200, val));
    document.getElementById('bpmInput').value = state.bpm;
  }

  /* -------------------- BOOTSTRAP -------------------- */
  function init() {
    bindGlobalEvents();
    renderPluginRack();
    loadDemoTake('mayer', true);
    updateTunerTarget(5, 'E2', 82.41, 82.41, -0.3, true, STRING_BASE_B[5]);
    renderCalibrationMatrix();
    renderFretboard('calibrateFretboard', 'calibrate');
    requestAnimationFrame(renderFrame);
  }

  document.addEventListener('DOMContentLoaded', init);
})();
