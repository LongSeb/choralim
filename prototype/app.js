/* ==========================================================================
   CHORALIM STUDIO PROTOTYPE — Interactive Audio, Calibration, DSP & Tab Engine
   Zero build step · Pure Vanilla JS + Web Audio API + HTML5 Canvas
   ========================================================================== */

(() => {
  'use strict';

  const themeSelect = document.getElementById('themeSelect');
  const root = document.documentElement;
  try {
    const saved = localStorage.getItem('choralim.theme');
    if (saved === 'royal-purple' || saved === 'obsidian-amber') root.dataset.theme = saved;
  } catch { /* Storage can be unavailable when opened from disk. */ }
  themeSelect.value = root.dataset.theme;
  themeSelect.addEventListener('change', () => {
    root.dataset.theme = themeSelect.value;
    try { localStorage.setItem('choralim.theme', themeSelect.value); } catch { /* Use this tab only. */ }
  });

  const reducedMotion = window.matchMedia('(prefers-reduced-motion: reduce)');
  const palette = {};
  function refreshPalette() {
    const style = getComputedStyle(root);
    for (const key of ['border-hairline', 'border-emphasis', 'border-bright', 'accent-primary',
      'accent-primary-soft', 'accent-primary-wash', 'ink-secondary', 'ink-muted-elevated',
      'telemetry-di', 'telemetry-di-wash', 'telemetry-good', 'telemetry-good-wash',
      'telemetry-warn', 'telemetry-clip', 'telemetry-clip-wash']) {
      palette[key] = style.getPropertyValue('--' + key).trim();
    }
  }
  new MutationObserver(refreshPalette).observe(root, { attributes: true, attributeFilter: ['data-theme'] });
  refreshPalette();

  const needsReview = note => note.tech !== 'x' && Number.isFinite(note.conf) && note.conf < 85;

  /* -------------------- MUSIC THEORY & TUNING CONSTANTS -------------------- */
  const NOTE_NAMES = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'Gb', 'G', 'Ab', 'A', 'Bb', 'B'];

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

  /* -------------------- DEMO TAKES (64 16th-note steps = 4 bars) -------------------- */
  // Attack and length in sixteenths, followed by the printed string and fret.
  function hit(step, length, string, fret, tech = '', conf = 99) {
    return { step, length, stringIdx: string - 1, fret, tech, conf };
  }

  const DEMO_TAKES = {
    mayer: {
      title: 'Take 01 · Clean arpeggio',
      preset: 'e_standard',
      bpm: 88,
      notes: [
        // Emaj9. A quick hammer leads into a held E over B, then a pickup.
        hit(0, 3, 6, 0), hit(3, 1, 4, 6), hit(4, 1, 3, 4, 'h'), hit(5, 3, 3, 6),
        hit(8, 4, 2, 5, '', 84), hit(8, 4, 3, 4), hit(14, 1, 3, 6, 'p'), hit(15, 1, 3, 4),
        // C#m7. Answer the first bar one string higher.
        hit(16, 3, 5, 4), hit(19, 1, 4, 6), hit(20, 2, 3, 4), hit(22, 2, 2, 5),
        hit(24, 1, 1, 4, 'h'), hit(25, 1, 1, 7, 'p'), hit(26, 2, 1, 4), hit(28, 4, 2, 5, '~'),
        // Amaj7 into Bsus4. Slide both voices together.
        hit(32, 4, 5, 0), hit(36, 2, 3, 6, '/'), hit(36, 2, 2, 5, '/'),
        hit(38, 2, 3, 8), hit(38, 2, 2, 7), hit(40, 6, 1, 0), hit(40, 6, 2, 7),
        // Open E with a suspended fourth resolving to G#.
        hit(48, 2, 6, 0), hit(50, 1, 3, 2, 'p'), hit(51, 1, 3, 1),
        hit(52, 12, 4, 2), hit(52, 12, 3, 1), hit(52, 12, 2, 0), hit(52, 12, 1, 0)
      ]
    },
    blues: {
      title: 'Take 02 · Blues double-stops',
      preset: 'e_standard',
      bpm: 94,
      notes: [
        // A minor pentatonic. Leave space after each double-stop.
        hit(0, 2, 6, 5), hit(3, 1, 4, 5, 'h'), hit(4, 2, 4, 7),
        hit(6, 2, 3, 5), hit(6, 2, 2, 5), hit(9, 1, 3, 5, 'x'),
        hit(10, 2, 3, 7, 'b'), hit(12, 3, 2, 5, '~'),
        hit(16, 2, 4, 7), hit(18, 2, 3, 7, '/'), hit(18, 2, 2, 8, '/'),
        hit(20, 4, 3, 9, '', 83), hit(20, 4, 2, 10),
        hit(26, 2, 1, 8, 'b'), hit(28, 1, 2, 8, 'p'), hit(29, 3, 2, 5, '~'),
        // D9 stabs, then walk back down to the root.
        hit(32, 3, 5, 5), hit(35, 1, 4, 4), hit(36, 2, 3, 5), hit(36, 2, 2, 5),
        hit(39, 1, 3, 5, 'x'), hit(40, 3, 3, 5), hit(40, 3, 2, 5),
        hit(44, 2, 3, 7, '\\'), hit(46, 2, 3, 5),
        hit(48, 4, 4, 7), hit(53, 1, 4, 5, 'h'), hit(54, 2, 4, 7),
        hit(56, 8, 6, 5), hit(56, 8, 4, 5), hit(56, 8, 3, 6, '~')
      ]
    },
    prog7: {
      title: 'Take 03 · 7-string prog riff',
      preset: 'b_standard_7',
      bpm: 118,
      notes: [
        // Low B pedal, displaced accents and a short ascending answer.
        hit(0, 1, 7, 0, 'PM'), hit(2, 1, 7, 0, 'PM'), hit(3, 1, 7, 3, 'h'),
        hit(4, 2, 7, 5), hit(6, 1, 7, 0, 'PM'), hit(8, 2, 6, 2, '/'),
        hit(10, 2, 6, 5, '', 83), hit(12, 1, 7, 0, 'PM'), hit(14, 1, 7, 5, 'h'), hit(15, 1, 7, 7),
        hit(16, 3, 7, 3), hit(19, 1, 6, 5), hit(20, 4, 5, 4),
        hit(24, 1, 2, 7, 'h'), hit(25, 1, 2, 10, 'p'), hit(26, 2, 2, 7), hit(28, 4, 3, 7, '~'),
        // Return to the pedal, breaking off before the last downbeat.
        hit(32, 1, 7, 0, 'PM'), hit(34, 1, 7, 0, 'PM'), hit(35, 1, 7, 0, 'x'),
        hit(36, 2, 7, 7), hit(38, 1, 7, 0, 'PM'), hit(40, 1, 6, 5, 'h'),
        hit(41, 1, 6, 7, '/'), hit(42, 2, 6, 9), hit(44, 2, 5, 9),
        hit(48, 16, 7, 0), hit(48, 16, 6, 2), hit(48, 16, 5, 2), hit(48, 16, 4, 4)
      ]
    }
  };

  // The demo uses one rhythmic voice with chords. Edits may interrupt a
  // long note. Shorten the whole chord together, without overwriting its
  // authored length in case the inserted attack is deleted.
  const LENGTHS = [
    [16, 'whole'], [12, 'half', true], [8, 'half'], [6, 'quarter', true],
    [4, 'quarter'], [3, 'eighth', true], [2, 'eighth'], [1, '16th']
  ];

  function roomForNote(step, notes) {
    let room = 16 - step % 16;
    for (const n of notes) {
      if (n.step > step) room = Math.min(room, n.step - step);
    }
    return room;
  }

  function noteLength(note, notes = state.notes) {
    const room = roomForNote(note.step, notes);
    const length = note.length ?? (note.tech === 'PM' || note.tech === 'x' ? 1 : 2);
    return LENGTHS.find(([ticks]) => ticks <= Math.min(room, length))[0];
  }

  function lengthLabel(ticks) {
    const [, name, dotted] = LENGTHS.find(([size]) => size === ticks);
    return (dotted ? 'Dotted ' : '') + name + ' note';
  }

  // Additional controls adjust built-in Web Audio nodes in the monitor path.
  const PLUGIN_CATALOG = [
    {
      uid: 'drive', name: 'Drive', category: 'Adds saturation to the amp.', dspType: 'drive',
      knobs: [{ key: 'drive', label: 'DRIVE', min: 0, max: 10, value: 4.5, def: 4.5 }]
    },
    {
      uid: 'highgain', name: 'High gain', category: 'Pushes the amp harder.', dspType: 'highgain',
      knobs: [{ key: 'drive', label: 'GAIN', min: 0, max: 10, value: 7.4, def: 7.4 }]
    },
    {
      uid: 'eq', name: 'High shelf', category: 'Cuts or boosts treble above 3.1 kHz.', dspType: 'eq',
      knobs: [{ key: 'air', label: 'GAIN dB', min: -6, max: 6, value: 2.2, def: 0 }]
    },
    {
      uid: 'reverb', name: 'Plate send', category: 'Adds more of the plate return.', dspType: 'reverb',
      knobs: [{ key: 'mix', label: 'SEND', min: 0, max: 100, value: 28, def: 28 }]
    }
  ];

  const MAYER_PRESETS = {
    slow_dancing: {
      label: 'Clean',
      ampModel: 'smooth',
      gain: 3.6, bass: 5.8, mid: 6.4, treble: 5.4, presence: 5.8, master: 7.2,
      boost: 2.8, reverbMix: 34, reverbDecay: 4.8
    },
    gravity_edge: {
      label: 'Edge of breakup',
      ampModel: 'headroom',
      gain: 5.2, bass: 5.2, mid: 7.1, treble: 6.0, presence: 6.5, master: 7.6,
      boost: 5.4, reverbMix: 28, reverbDecay: 4.2
    },
    bold_as_drive: {
      label: 'Overdrive',
      ampModel: 'sig83',
      gain: 7.4, bass: 6.2, mid: 7.6, treble: 6.4, presence: 6.8, master: 7.0,
      boost: 7.2, reverbMix: 22, reverbDecay: 3.4
    }
  };

  /* -------------------- APPLICATION STATE -------------------- */
  let nextNoteId = 1;

  const state = {
    workspace: 'calibrate',
    inputGainDb: 0,
    liveInputActive: false,
    acousticMicMode: false,

    stringCount: 6,
    tuningPreset: 'e_standard',
    tuningMidis: [...TUNING_PRESETS.e_standard.midis],
    selectedCalString: 5, // Low E2 initially selected
    calibratedStrings: new Set(),
    referenceTimer: null,

    tuner: {
      noteName: 'E2',
      stringIdx: 5,
      measuredHz: 82.41,
      targetHz: 82.41,
      cents: 0,
      displayCents: 0,
      locked: false,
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
        name: 'Clean boost',
        bypassed: false,
        removable: false,
        params: { boost: 2.8, tone: 5.6 }
      },
      {
        id: 'slot_mayer',
        type: 'amp',
        slotTag: 'SLOT 02 · AMP DEMO',
        name: 'Guitar amp',
        bypassed: false,
        removable: false,
        ampModel: 'smooth', // 'smooth' | 'headroom' | 'sig83'
        params: { gain: 3.6, bass: 5.8, mid: 6.4, treble: 5.4, presence: 5.8, master: 7.2 }
      },
      {
        id: 'slot_plate',
        type: 'reverb',
        slotTag: 'SLOT 03 · POST-FX',
        name: 'Plate reverb',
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
      const linearIn = Math.pow(10, state.inputGainDb / 20);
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
      let extraAirDb = boostSlot && !boostSlot.bypassed ? boostSlot.params.tone - 5.6 : 0;
      let extraReverbMix = 0;
      extras.forEach(p => {
        if (p.dspType === 'drive') extraDrive += p.params.drive * 0.35;
        if (p.dspType === 'highgain') extraDrive += p.params.drive * 0.85;
        if (p.dspType === 'eq') extraAirDb += (p.params.air || 0);
        if (p.dspType === 'reverb') extraReverbMix += p.params.mix * 0.5;
      });

      // Slot 1: Boost
      const boostFactor = (!boostSlot || boostSlot.bypassed) ? 1.0 : (1.0 + boostSlot.params.boost * 0.16);
      this.boostGain.gain.setTargetAtTime(boostFactor, now, 0.02);

      // Slot 2: Amp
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
      const dead = tech === 'x';
      const actualDur = Math.min(duration, dead ? 0.075 : isPalmMute ? 0.19 : Infinity);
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
        out[i] = dead
          ? (Math.random() - 0.5) * 0.48 * velocity * Math.exp(-6 * i / totalSamples)
          : sample;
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
      } else if ((tech === '/' || tech === '\\') && options.slideTo) {
        src.playbackRate.setValueAtTime(1, startTime + Math.max(0, actualDur - 0.1));
        src.playbackRate.exponentialRampToValueAtTime(2 ** ((options.slideTo - midi) / 12), startTime + actualDur);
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
      envGain.gain.setValueAtTime(0.75, startTime + actualDur - Math.min(actualDur * 0.2, 0.025));
      envGain.gain.linearRampToValueAtTime(0.0001, startTime + actualDur);

      src.connect(envGain);
      envGain.connect(this.inputGain);
      src.start(startTime);
      src.stop(startTime + actualDur + 0.02);
      if (options.transport) {
        const release = () => {
          const now = this.ctx.currentTime;
          envGain.gain.cancelScheduledValues(now);
          envGain.gain.setTargetAtTime(0, now, 0.003);
          src.stop(now + 0.015);
        };
        playingVoices.add(release);
        src.onended = () => playingVoices.delete(release);
      }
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
      return { freq: sr / bestLag, rms };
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
    const selected = excludeStringIdx === -1 ? null : state.notes.find(n => n.id === state.selectedNoteId);
    for (let s = 0; s < state.stringCount; s++) {
      if (s === excludeStringIdx) continue;
      if (selected && state.notes.some(n => n.step === selected.step && n.stringIdx === s)) continue;
      const fret = midi - state.tuningMidis[s];
      if (fret >= 0 && fret <= 24) {
        positions.push({ stringIdx: s, fret });
      }
    }
    // Sort by ergonomic comfort (frets 2..12 preferred)
    positions.sort((a, b) => Math.abs(a.fret - 6) - Math.abs(b.fret - 6));
    return positions;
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
          <path class="knob-track" d="${bgPath}" fill="none" stroke="var(--border-emphasis)" stroke-width="5" stroke-linecap="round" />
          <path class="knob-fill" d="${valPath}" fill="none" stroke="var(--accent-primary)" stroke-width="5.5" stroke-linecap="round" />
        </svg>
        <div class="knob-cap"><span class="knob-pointer"></span></div>
      `;
    } else {
      const fill = knobEl.querySelector('.knob-fill');
      if (fill) fill.setAttribute('d', valPath);
    }

    const cap = knobEl.querySelector('.knob-cap');
    if (cap) cap.style.transform = `rotate(${angle.toFixed(1)}deg)`;
    knobEl.setAttribute('aria-valuemin', min);
    knobEl.setAttribute('aria-valuemax', max);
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

    knobEl.addEventListener('pointerdown', (e) => {
      e.preventDefault();
      if (e.altKey) {
        applyVal(Number(knobEl.dataset.default));
        return;
      }
      knobEl.setPointerCapture(e.pointerId);
      knobEl.classList.add('dragging');
      const startY = e.clientY;
      const startVal = parseFloat(knobEl.dataset.value ?? 5);
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const range = max - min;

      const onMove = (ev) => {
        const dy = startY - ev.clientY;
        const speed = ev.shiftKey ? 1800 : 180;
        applyVal(startVal + (dy / speed) * range);
      };
      const onUp = () => {
        knobEl.classList.remove('dragging');
        knobEl.removeEventListener('pointermove', onMove);
        knobEl.removeEventListener('lostpointercapture', onUp);
      };
      knobEl.addEventListener('pointermove', onMove);
      knobEl.addEventListener('lostpointercapture', onUp);
    });

    knobEl.addEventListener('wheel', (e) => {
      e.preventDefault();
      const min = parseFloat(knobEl.dataset.min ?? 0);
      const max = parseFloat(knobEl.dataset.max ?? 10);
      const step = (max - min) / (e.shiftKey ? 200 : 50);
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
      const step = (max - min) / (e.shiftKey ? 10 : 100);
      if (e.key === 'Home' || e.key === 'End') {
        e.preventDefault();
        applyVal(e.key === 'Home' ? min : max);
        return;
      }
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

    const altGhosts = selectedNote && selectedNote.tech !== 'x'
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
          markerHtml = `<span class="fb-marker selected-note">${selectedNote.tech === 'x' ? 'x' : f}</span>`;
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
      const bCoeff = STRING_BASE_B[stringIdx] * 2 ** (fret / 6);
      updateTunerTarget(stringIdx, noteName, null, freq, 0, false, bCoeff);
      document.getElementById('calFretReadout').textContent =
        `Auditioning Str ${stringIdx + 1} · Fret ${fret} · ${noteName} (${freq.toFixed(2)} Hz)`;
      if (fret === 0 && !state.liveInputActive) {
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
      const bFormatted = `${(STRING_BASE_B[s] * 1e4).toFixed(2)}e-4`;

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
            <i class="dot"></i>${isLocked ? (state.liveInputActive ? 'IN TUNE' : 'PLAYED') : '—'}
          </span>
          <button type="button" class="str-pluck-btn" data-pluck-str="${s}" aria-label="Play reference for string ${s + 1}">Play</button>
        </div>
      `;
    }
    const focus = container.contains(document.activeElement) ? document.activeElement.dataset : null;
    container.innerHTML = html;
    if (focus?.pluckStr) container.querySelector('[data-pluck-str="' + focus.pluckStr + '"]')?.focus({ preventScroll: true });
    if (focus?.strTuning) container.querySelector('[data-str-tuning="' + focus.strTuning + '"]')?.focus({ preventScroll: true });

    // Bind row selection, manual per-string tuning change, and pluck button
    container.querySelectorAll('.string-row').forEach(row => {
      row.addEventListener('click', (e) => {
        if (e.target.closest('select') || e.target.closest('button')) return;
        const s = parseInt(row.dataset.calRow, 10);
        state.selectedCalString = s;
        const midi = state.tuningMidis[s];
        const hz = midiToFreq(midi);
        updateTunerTarget(s, midiToNoteName(midi), null, hz, 0, false, STRING_BASE_B[s]);
        renderCalibrationMatrix();
      });
    });

    container.querySelectorAll('.str-note-select').forEach(sel => {
      sel.addEventListener('change', () => {
        const s = parseInt(sel.dataset.strTuning, 10);
        state.tuningMidis[s] = parseInt(sel.value, 10);
        state.tuningPreset = 'custom';
        document.getElementById('tuningPresetSelect').value = 'custom';
        stopReferences();
        state.calibratedStrings.delete(s);
        syncTuningAcrossApp();
        playReference(s);
      });
    });

    container.querySelectorAll('.str-pluck-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        const s = parseInt(btn.dataset.pluckStr, 10);
        playReference(s);
      });
    });

    updateCalibrationSummary();
  }

  function updateCalibrationSummary() {
    const lockedCount = [...state.calibratedStrings].filter(s => s < state.stringCount).length;
    document.getElementById('calProgressBadge').textContent = `${lockedCount} / ${state.stringCount} ${state.liveInputActive ? 'in tune' : 'played'}`;

    const tabDot = document.getElementById('tabCalDot');
    tabDot.classList.toggle('locked', lockedCount === state.stringCount);

    // Tuning summary (low to high standard guitar notation)
    const tuningLetters = [...state.tuningMidis]
      .slice(0, state.stringCount)
      .reverse()
      .map(m => NOTE_NAMES[m % 12])
      .join(' ');
    document.getElementById('profileTuningSummary').textContent = tuningLetters;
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
    if (bVal) state.tuner.activeB = bVal;

    document.getElementById('tunerNoteName').textContent = noteName;
    document.getElementById('tunerStringTag').textContent = `STR ${stringIdx + 1}`;
    const detected = measuredHz !== null;
    document.getElementById('tunerMeasuredHz').textContent = detected ? measuredHz.toFixed(2) + ' Hz' : '—';
    document.getElementById('tunerTargetHz').textContent = targetHz.toFixed(2) + ' Hz';
    const centsEl = document.getElementById('tunerCentsVal');
    centsEl.textContent = detected ? (cents >= 0 ? '+' : '') + cents.toFixed(1) + '¢' : '—';
    centsEl.className = 'mono tuner-val' + (locked ? ' green' : '');

    const pill = document.getElementById('tunerLockPill');
    pill.textContent = !detected ? (state.liveInputActive ? 'LISTENING' : 'REFERENCE')
      : locked ? 'IN TUNE' : Math.abs(cents) <= 3 ? 'ON PITCH' : cents > 0 ? 'SHARP' : 'FLAT';
    pill.className = 'mono status-badge' + (locked ? ' locked' : '');

    const bMantissa = (state.tuner.activeB * 1e4).toFixed(2);
    document.getElementById('spectrumBVal').textContent = `${bMantissa}×10⁻⁴`;
    const h6StretchCents = 1200 * Math.log2(Math.sqrt(1 + state.tuner.activeB * 36));
    document.getElementById('spectrumH6Val').textContent = `+${h6StretchCents.toFixed(1)}¢`;
  }

  function lockCalibratedString(stringIdx) {
    state.calibratedStrings.add(stringIdx);
    renderCalibrationMatrix();
  }

  function stopReferences() {
    clearTimeout(state.referenceTimer);
    state.referenceTimer = null;
    document.getElementById('autoCalibrateBtn').textContent = 'Play all strings';
  }

  function resetReferences() {
    stopReferences();
    liveLockStableFrames = 0;
    state.calibratedStrings.clear();
    const s = state.selectedCalString;
    const midi = state.tuningMidis[s];
    updateTunerTarget(s, midiToNoteName(midi), null, midiToFreq(midi), 0, false, STRING_BASE_B[s]);
    document.getElementById('calFretReadout').textContent = '';
    renderCalibrationMatrix();
  }

  function playReference(stringIdx) {
    auditionFretPosition(stringIdx, 0, 'calibrate');
  }

  function playAllStrings() {
    if (state.referenceTimer !== null) return stopReferences();
    let index = state.stringCount - 1;
    document.getElementById('autoCalibrateBtn').textContent = 'Stop sequence';
    function playNext() {
      playReference(index--);
      if (index >= 0) state.referenceTimer = setTimeout(playNext, 800);
      else stopReferences();
    }
    playNext();
  }

  function applyStringCount(count, preservePreset = false) {
    if (!preservePreset && count === state.stringCount) return;
    state.stringCount = count;
    document.querySelectorAll('#stringCountControl .seg-btn').forEach(b => {
      b.setAttribute('aria-pressed', b.classList.toggle('active', Number(b.dataset.strings) === count));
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

    // Remove notes on strings that are no longer part of the instrument.
    state.notes = state.notes.filter(n => n.stringIdx < state.stringCount);
    state.selectedCalString = count - 1;
    resetReferences();
    syncTuningAcrossApp();
    updateTakeStats();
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

  /* -------------------- WORKSPACE 02: SIGNAL CHAIN & MONITOR RACK -------------------- */
  function renderPluginRack() {
    const rack = document.getElementById('pluginRack');
    if (!rack) return;

    let html = '';
    state.plugins.forEach((slot, idx) => {
      const tag = slot.type === 'extra' ? 'SLOT ' + String(idx + 1).padStart(2, '0') : slot.slotTag;
      if (slot.type === 'pedal') {
        html += `
          <div class="plugin-module pedal-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${tag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div class="module-name">${slot.name}</div>
              </div>
              <div class="pedal-knobs-row">
                ${makeKnobUnitHtml(slot.id, 'boost', 'BOOST', 0, 10, slot.params.boost, 2.8, 'sm')}
                ${makeKnobUnitHtml(slot.id, 'tone', 'TONE', 0, 10, slot.params.tone, 5.6, 'sm')}
              </div>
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
              <span class="module-slot-tag">${tag}</span>
              <div class="module-top-actions">
                <select id="mayerPresetSelect" class="studio-select compact" aria-label="Amp Preset">${presetOptions}</select>
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div class="module-name">${slot.name}</div>
                <div class="pilot-lamp-assembly" title="Amp bypass indicator">
                  <div class="pilot-jewel ${slot.bypassed ? 'off' : ''}" id="rackPilotJewel"></div>
                  <span class="micro-label">PILOT</span>
                </div>
              </div>

              <div class="amp-controls-strip">
                <span class="micro-label">AMP VOICING</span>
                <div class="segmented-control" id="ampVoicingSwitch">
                  <button type="button" class="seg-btn ${slot.ampModel === 'smooth' ? 'active' : ''}" data-amp="smooth">Clean</button>
                  <button type="button" class="seg-btn ${slot.ampModel === 'headroom' ? 'active' : ''}" data-amp="headroom">Crunch</button>
                  <button type="button" class="seg-btn ${slot.ampModel === 'sig83' ? 'active' : ''}" data-amp="sig83">Lead</button>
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
              <span class="mono muted-copy">MONITOR</span>
              <button type="button" class="btn-secondary compact" id="openNativeUiBtn">Amp controls</button>
            </div>
          </div>
        `;
      } else if (slot.type === 'reverb') {
        html += `
          <div class="plugin-module reverb-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${tag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div class="module-name">${slot.name}</div>
              </div>
              <div class="pedal-knobs-row">
                ${makeKnobUnitHtml(slot.id, 'mix',   'MIX %', 0, 100, slot.params.mix,   34,  'sm')}
                ${makeKnobUnitHtml(slot.id, 'decay', 'DECAY', 0, 10,  slot.params.decay, 4.8, 'sm')}
              </div>
            </div>
          </div>
        `;
      } else {
        // Extra monitor control
        const knobsHtml = slot.knobDefs
          .map(k => makeKnobUnitHtml(slot.id, k.key, k.label, k.min, k.max, slot.params[k.key], k.def, 'sm'))
          .join('');
        html += `
          <div class="plugin-module extra-slot ${slot.bypassed ? 'bypassed' : ''}" data-slot-id="${slot.id}">
            <div class="module-topbar">
              <span class="module-slot-tag">${tag}</span>
              <div class="module-top-actions">
                <button type="button" class="bypass-btn ${slot.bypassed ? 'off' : ''}" data-bypass="${slot.id}">
                  <span class="led"></span>${slot.bypassed ? 'BYP' : 'ON'}
                </button>
                <button type="button" class="remove-slot-btn" data-remove="${slot.id}" title="Remove effect">×</button>
              </div>
            </div>
            <div class="module-body">
              <div class="module-brand">
                <div class="module-name">${slot.name}</div>
              </div>
              <div class="pedal-knobs-row">${knobsHtml}</div>
            </div>
          </div>
        `;
      }
    });

    rack.innerHTML = html;
    rack.querySelectorAll('[data-amp]').forEach(b => b.setAttribute('aria-pressed', b.classList.contains('active')));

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
        showToast('Effect removed');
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

    const activeCount = state.plugins.filter(p => !p.bypassed).length;
    document.getElementById('monitorChainTelemetry').textContent =
      `${activeCount} active effect${activeCount === 1 ? '' : 's'}`;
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
    showToast(`Preset · ${preset.label}`);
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
          <span class="plugin-cat-name">${item.name}</span>
          <span class="plugin-cat-meta">${item.category}</span>
        </div>
        <button type="button" class="btn-primary compact" data-add-plugin="${item.uid}">Add</button>
      </div>
    `).join('');

    list.querySelectorAll('[data-add-plugin]').forEach(btn => {
      btn.addEventListener('click', () => {
        const spec = PLUGIN_CATALOG.find(c => c.uid === btn.dataset.addPlugin);
        if (!spec) return;
        const params = {};
        spec.knobs.forEach(k => { params[k.key] = k.value; });
        state.plugins.push({
          id: `extra_${spec.uid}_${Date.now()}`,
          type: 'extra',
          name: spec.name,
          dspType: spec.dspType,
          bypassed: false,
          removable: true,
          knobDefs: spec.knobs,
          params
        });
        audio.syncDspParams();
        renderPluginRack();
        closeModal();
        showToast(`${spec.name} added`);
      });
    });

    openModal('pluginDrawerModal');
  }

  function openNativeUiModal() {
    syncNativeUiModalContent();
    openModal('nativeUiModal');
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
      smooth: 'CLEAN',
      headroom: 'CRUNCH',
      sig83: 'LEAD'
    };
    document.getElementById('nativeVoicingReadout').textContent = voicingMap[amp.ampModel] || '';
    document.getElementById('nativePilotJewel').classList.toggle('off', amp.bypassed);

    document.querySelectorAll('#nativeAmpSwitch .seg-btn').forEach(b => {
      b.setAttribute('aria-pressed', b.classList.toggle('active', b.dataset.amp === amp.ampModel));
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
    state.takeTitle = take.title;
    state.bpm = take.bpm;
    document.getElementById('bpmInput').value = take.bpm;
    document.getElementById('demoTakeSelect').value = takeKey;

    applyTuningPreset(take.preset, silent);

    state.notes = take.notes.map(n => ({ ...n, id: nextNoteId++ }));

    // Start on the first position to review.
    const firstAmbig = state.notes.find(needsReview) || state.notes[0];
    state.selectedNoteId = firstAmbig ? firstAmbig.id : null;

    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
  }

  function updateTakeStats() {
    const count = state.notes.filter(needsReview).length;
    const summary = [];
    if (state.notes.length) {
      summary.push(state.notes.length + (state.notes.length === 1 ? ' note' : ' notes'));
      if (state.notes.some(n => n.suggested)) summary.push('Suggested positions');
      if (count) summary.push('Check ' + count + (count === 1 ? ' position' : ' positions'));
    }
    document.getElementById('takeSummary').textContent =
      summary.join(' · ') || 'No notes. Choose a space on the staff to add one.';
  }

  function renderTabStaff(followSelection = false) {
    const container = document.getElementById('tabStaffContainer');
    if (!container) return;

    // Fast lookup: `${stringIdx}_${step}` -> note
    const noteMap = new Map();
    state.notes.forEach(n => {
      if (n.stringIdx < state.stringCount) {
        noteMap.set(`${n.stringIdx}_${n.step}`, n);
      }
    });

    // Wrap at bar lines so the grid stays playable on a narrow screen.
    let html = '';
    for (let bar = 0; bar < 4; bar++) {
      html += `<div class="tab-bar">
        <div class="tab-measure-cell ${state.punchBar === bar ? 'punch-target' : ''}">
          <span aria-label="Bar ${bar + 1}">B${bar + 1}</span>
          <div class="tab-beat-ticks"><span>1</span><span>2</span><span>3</span><span>4</span></div>
        </div>`;
      for (let s = 0; s < state.stringCount; s++) {
        const label = midiToShortLabel(state.tuningMidis[s], s === 0);
        html += `<div class="tab-string-row"><div class="tab-string-label">${label}</div>`;
        for (let step = bar * 16; step < (bar + 1) * 16; step++) {
          const isBarStart = step % 16 === 0;
          const isBeatStart = step % 4 === 0;
          const isPlayhead = (state.isPlaying || state.isRecording) && state.playheadStep === step;
          const note = noteMap.get(`${s}_${step}`);

          let pillHtml = '';
          if (note) {
            const isSelected = note.id === state.selectedNoteId;
            const isLowConf = needsReview(note);
            const length = noteLength(note);
            const dead = note.tech === 'x';
            const techSup = note.tech && !dead ? `<span class="note-tech-sup">${note.tech}</span>` : '';
            const titleTip = `String ${s + 1} · ${dead ? 'Dead note' : 'Fret ' + note.fret} · ${lengthLabel(length)}${isLowConf ? ' · Check position' : ''}`;
            pillHtml = `
              ${length > 1 ? `<span class="tab-hold" style="width:${(length - 1) * 100}%"></span>` : ''}
              <span class="tab-note-pill ${isSelected ? 'selected' : ''} ${isLowConf ? 'low-conf' : ''} ${isPlayhead ? 'playing-now' : ''}" data-note-id="${note.id}" title="${titleTip}">
                ${dead ? 'x' : note.fret}${techSup}
              </span>
            `;
          }

          const cellLabel = `Bar ${bar + 1}, step ${step % 16 + 1}, string ${s + 1}` +
            (note ? `, ${note.tech === 'x' ? 'dead note' : 'fret ' + note.fret}, ${lengthLabel(noteLength(note))}${needsReview(note) ? ', check position' : ''}` : ', empty');
          html += `<button type="button" tabindex="-1" aria-label="${cellLabel}" class="tab-step-cell ${isBarStart ? 'bar-start' : ''} ${isBeatStart ? 'beat-start' : ''} ${isPlayhead ? 'playhead-col' : ''}" data-cell-str="${s}" data-cell-step="${step}">${pillHtml}</button>`;
        }
        html += '</div>';
      }
      html += '</div>';
    }

    const focused = container.contains(document.activeElement) ? document.activeElement.dataset : null;
    container.innerHTML = html;
    const current = focused && (followSelection
      ? container.querySelector('.selected')?.closest('button')
      : container.querySelector(`[data-cell-str="${focused.cellStr}"][data-cell-step="${focused.cellStep}"]`));
    const entry = current || container.querySelector('.selected')?.closest('button') || container.querySelector('button');
    entry.tabIndex = 0;
    current?.focus({ preventScroll: true });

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
            length: state.notes.find(n => n.step === step)?.length ?? 2,
            stringIdx: s,
            fret: 5,
            tech: '',
            conf: 100
          };
          state.notes.push(newNote);
          selectNote(newNote.id, true);
          updateTakeStats();
        }
      });
    });
  }

  function selectNote(noteId, audition = false) {
    state.selectedNoteId = noteId;
    if (document.activeElement.closest('.tab-step-cell')) document.activeElement.blur();
    state.digitBuffer = '';
    const note = state.notes.find(n => n.id === noteId);
    if (note && audition) {
      const midi = state.tuningMidis[note.stringIdx] + note.fret;
      audio.pluck(midi, { stringIdx: note.stringIdx, tech: note.tech, duration: 1.2 });
      vibrateStringVisual(note.stringIdx);
    }
    renderTabStaff(true);
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    document.querySelector('.tab-step-cell[tabindex="0"]')?.focus({ preventScroll: true });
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
    const lengthSelect = document.getElementById('noteLength');
    lengthSelect.disabled = !note;
    lengthSelect.value = note ? String(noteLength(note)) : '';
    const room = note ? roomForNote(note.step, state.notes) : 0;
    for (const option of lengthSelect.options) option.disabled = Number(option.value) > room;

    if (!note) {
      titleEl.textContent = 'Select a note.';
      fretValEl.textContent = '—';
      decBtn.disabled = true;
      incBtn.disabled = true;
      moveBtn.disabled = true;
      confirmBtn.disabled = true;
      delBtn.disabled = true;
      altPillsEl.innerHTML = `<span class="muted-copy">Select a note.</span>`;
      techBtns.forEach(b => { b.disabled = true; b.classList.remove('active'); });
      return;
    }

    const bar = Math.floor(note.step / 16) + 1;
    const beat = ((note.step % 16) / 4 + 1).toFixed(2).replace(/\.00$/, '');
    const midi = state.tuningMidis[note.stringIdx] + note.fret;
    const pitchName = midiToNoteName(midi);
    const hz = midiToFreq(midi).toFixed(1);
    const dead = note.tech === 'x';
    titleEl.textContent = dead ? `Bar ${bar} · Beat ${beat} · Dead note · String ${note.stringIdx + 1}` :
      `Bar ${bar} · Beat ${beat} · ${pitchName} (${hz} Hz) · String ${note.stringIdx + 1} · Fret ${note.fret}` +
      (note.suggested ? ' · Suggested position' : needsReview(note) ? ' · Check string' : '');
    fretValEl.textContent = dead ? 'x' : note.fret;

    decBtn.disabled = dead || note.fret <= 0;
    incBtn.disabled = dead || note.fret >= 24;
    confirmBtn.disabled = !needsReview(note) && !note.suggested;
    delBtn.disabled = false;

    techBtns.forEach(b => {
      b.disabled = false;
      b.classList.toggle('active', b.dataset.tech === (note.tech || ''));
    });

    if (dead) {
      moveBtn.disabled = true;
      altPillsEl.textContent = 'Unpitched';
      return;
    }

    // Compute exact same-pitch alternate string positions
    const alts = getAlternatePositions(midi, note.stringIdx);
    moveBtn.disabled = alts.length === 0;
    if (alts.length === 0) {
      altPillsEl.innerHTML = `<span class="muted-copy">No other string available.</span>`;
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

    if (note.tech === 'x' || state.notes.some(n => n.step === note.step && n.stringIdx === targetStr)) return;
    note.stringIdx = targetStr;
    note.fret = targetFret;
    note.conf = 100;
    note.suggested = false;

    const midi = state.tuningMidis[targetStr] + targetFret;
    audio.pluck(midi, { stringIdx: targetStr, tech: note.tech, duration: 1.2 });
    vibrateStringVisual(targetStr);

    renderTabStaff(true);
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
    showToast(`Moved ${midiToNoteName(midi)} to String ${targetStr + 1} · Fret ${targetFret}`);
  }

  function setSelectedNoteFret(newFret) {
    const note = state.notes.find(n => n.id === state.selectedNoteId);
    if (!note) return;
    if (note.tech === 'x') note.tech = '';
    note.fret = Math.max(0, Math.min(24, newFret));
    note.conf = 100;
    note.suggested = false;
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
    renderTabStaff();
    renderNoteInspector();
    renderFretboard('recordFretboard', 'record');
    updateTakeStats();
  }

  /* -------------------- TRANSPORT: PLAYBACK, RECORD TAKE & PUNCH-IN -------------------- */
  const playingVoices = new Set();
  let transportTimer = null;

  function releaseTransport() {
    clearTimeout(transportTimer);
    for (const release of playingVoices) release();
    playingVoices.clear();
    if (state.activeFretHighlights.length) {
      state.activeFretHighlights = [];
      renderFretboard('recordFretboard', 'record');
    }
  }

  function connection(note, notes) {
    if (!['h', 'p', '/', '\\'].includes(note.tech)) return;
    const end = note.step + noteLength(note, notes);
    const target = notes.find(n => n.stringIdx === note.stringIdx && n.step === end && n.tech !== 'x');
    if (!target || target.fret === note.fret) return;
    if (note.tech === 'h' && target.fret > note.fret) return target;
    if (note.tech === 'p' && target.fret < note.fret) return target;
    if (note.tech === '/' || note.tech === '\\') return target;
  }

  function playAttack(note, notes) {
    const { stringIdx, tech, step, fret } = note;
    const target = connection(note, notes);
    const legato = notes.some(n => n.stringIdx === stringIdx && n.step < step && connection(n, notes) === note);
    const duration = noteLength(note, notes) * stepDurationMs() / 1000;
    const velocity = legato ? 0.62 : step % 4 === 0 ? 0.92 : step % 2 === 0 ? 0.81 : 0.72;
    audio.pluck(state.tuningMidis[stringIdx] + fret, {
      stringIdx, tech, duration, velocity, transport: true,
      slideTo: target && state.tuningMidis[stringIdx] + target.fret
    });
    if (tech !== 'x') flashFretHighlight(stringIdx, fret, duration * 1000);
  }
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
    releaseTransport();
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
    releaseTransport();
    state.playheadStep = 0;

    document.getElementById('playPauseBtn').classList.remove('playing');
    document.getElementById('playBtnLabel').textContent = 'Play';
    document.getElementById('playIconSvg').innerHTML =
      `<path d="M4.5 3L13 8L4.5 13V3Z" fill="currentColor" />`;

    const recBtn = document.getElementById('recordTakeBtn');
    recBtn.classList.remove('recording');
    document.getElementById('recordBtnLabel').textContent = state.liveInputActive ? 'Record notes' : 'Run demo take';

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
    document.getElementById('recordBtnLabel').textContent = isPunch ? `Stop bar ${state.punchBar + 1}` : 'Stop take';

    const startStep = isPunch ? state.punchBar * 16 : 0;
    const endStep = isPunch ? startStep + 16 : 64;
    state.playheadStep = startStep;

    if (!isPunch) state.takeTitle = state.liveInputActive ? 'Live input' : DEMO_TAKES[state.currentTakeKey].title;
    const baseTemplate = DEMO_TAKES[state.currentTakeKey].notes;
    if (isPunch) {
      // Replace only the selected bar.
      state.notes = state.notes.filter(n => n.step < startStep || n.step >= endStep);
      recordingSourcePattern = [
        hit(startStep, 3, 5, 5), hit(startStep + 3, 1, 4, 5, 'h'), hit(startStep + 4, 2, 4, 7),
        hit(startStep + 6, 2, 3, 7, '/'), hit(startStep + 8, 4, 3, 9),
        hit(startStep + 14, 2, 2, 7, '~')
      ];
      showToast(`Replacing bar ${state.punchBar + 1}`);
    } else {
      state.notes = [];
      state.selectedNoteId = null;
      recordingSourcePattern = baseTemplate.map(n => ({ ...n }));
      showToast(state.liveInputActive
        ? 'Play single notes for four bars.'
        : 'Playing the four-bar example.');
    }

    renderTabStaff();
    renderNoteInspector();
    scheduleTransportTick();
  }

  function scheduleTransportTick() {
    if (!state.isPlaying && !state.isRecording) return;

    const started = performance.now();
    const step = state.playheadStep;
    updateTransportPosDisplay();

    // Metronome click on quarter notes
    if (state.metronome && step % 4 === 0) {
      audio.playMetronomeClick(step % 16 === 0);
    }

    if (state.isPlaying) {
      const stepNotes = state.notes.filter(n => n.step === step && n.stringIdx < state.stringCount);
      stepNotes.forEach(n => playAttack(n, state.notes));
      renderTabStaff();
    } else if (state.isRecording) {

      if (!state.liveInputActive) {
        // Replay the existing example pattern.
        const incoming = recordingSourcePattern.filter(n => n.step === step && n.stringIdx < state.stringCount);
        incoming.forEach(srcNote => {
          state.notes.push({ ...srcNote, id: nextNoteId++ });
          playAttack(srcNote, recordingSourcePattern);

        });
      } else {
        // Live Mic / Interface recording capture
        const pitch = audio.detectLivePitch();
        const pos = pitch && getAlternatePositions(Math.round(freqToMidiFloat(pitch.freq)))[0];
        if (pos && step !== lastLiveRecStep) {
          state.notes.push({
            id: nextNoteId++,
            step,
            stringIdx: pos.stringIdx,
            fret: pos.fret,
            tech: '',
            suggested: true
          });
          lastLiveRecStep = step;
          flashFretHighlight(pos.stringIdx, pos.fret, 320);
        }
      }

      renderTabStaff();
      updateTakeStats();
    }

    // Advance playhead
    const endStep = state.isRecording && state.punchMode ? (state.punchBar + 1) * 16 : 64;
    const nextStep = step + 1;

    const delay = Math.max(0, stepDurationMs() - (performance.now() - started));
    if (nextStep >= endStep && (state.isRecording || !state.loop)) {
      transportTimer = setTimeout(() => {
        const recording = state.isRecording;
        const wasPunch = state.punchMode;
        stopTransport();
        if (!recording) return;
        const firstAmbig = state.notes.find(needsReview) || state.notes[0];
        state.selectedNoteId = firstAmbig?.id ?? null;
        renderTabStaff();
        renderNoteInspector();
        renderFretboard('recordFretboard', 'record');
        updateTakeStats();
        showToast(wasPunch
          ? `Bar ${state.punchBar + 1} replaced`
          : `Four bars · ${state.notes.length} notes`);
      }, delay);
      return;
    }
    state.playheadStep = nextStep % 64;
    transportTimer = setTimeout(scheduleTransportTick, delay);
  }

  /* -------------------- EXPORT GENERATORS (ASCII, JSON, MUSICXML, BINARY MIDI) -------------------- */
  function generateAsciiTab() {
    const presetName = state.tuningPreset === 'custom'
      ? 'Custom Tuning'
      : TUNING_PRESETS[state.tuningPreset].name;
    const header = [
      `Choralim · Guitar tab`,
      state.takeTitle,
      `${presetName} · ${state.stringCount} strings · ${state.bpm} BPM · 4/4`,
      ``
    ];

    const textOf = n => n.tech === 'x' ? 'x' : `${n.fret}${n.tech || ''}`;
    const widths = Array(64).fill(3);
    for (const note of state.notes) widths[note.step] = Math.max(widths[note.step], textOf(note).length + 1);
    const lines = [];
    for (let s = 0; s < state.stringCount; s++) {
      const lbl = midiToShortLabel(state.tuningMidis[s], s === 0).padEnd(2, ' ');
      let row = `${lbl}|`;
      for (let step = 0; step < 64; step++) {
        if (step > 0 && step % 16 === 0) row += '|';
        const note = state.notes.find(n => n.stringIdx === s && n.step === step);
        row += (note ? textOf(note) : '').padEnd(widths[step], '-');
      }
      row += '|';
      lines.push(row);
    }

    return [...header, ...lines].join('\n');
  }

  function generateTakeJson() {
    const payload = {
      format: 'Choralim prototype take',
      score: {
        title: state.takeTitle,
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
              sixteenthLength: noteLength(n),
              string: n.stringIdx + 1,
              fret: n.fret,
              pitch: n.tech === 'x' ? null : midiToNoteName(state.tuningMidis[n.stringIdx] + n.fret),
              technique: n.tech || 'normal'
            }))
        }))
      }
    };
    return JSON.stringify(payload, null, 2);
  }

  function generateMusicXml() {
    const rhythm = ticks => {
      const [, name, dotted] = LENGTHS.find(([size]) => size === ticks);
      return `<duration>${ticks}</duration><type>${name}</type>${dotted ? '<dot/>' : ''}`;
    };
    function rest(start, end) {
      let xml = '';
      while (start < end) {
        const [size] = LENGTHS.find(([ticks]) => ticks <= end - start && start % Math.min(ticks, 4) === 0);
        xml += `      <note><rest/>${rhythm(size)}</note>\n`;
        start += size;
      }
      return xml;
    }

    const links = new Map();
    for (const note of state.notes) {
      const target = connection(note, state.notes);
      if (target) links.set(target, note);
    }
    function techniqueXml(note) {
      let technical = '';
      let slides = '';
      for (const [source, type] of [[links.get(note), 'stop'], [connection(note, state.notes) && note, 'start']]) {
        if (!source) continue;
        const name = source.tech === 'h' ? 'hammer-on' : source.tech === 'p' ? 'pull-off' : 'slide';
        const mark = type === 'start' && name !== 'slide' ? source.tech.toUpperCase() : '';
        const element = `<${name} type="${type}" number="${source.stringIdx + 1}">${mark}</${name}>`;
        if (name === 'slide') slides += element;
        else technical += element;
      }
      if (note.tech === 'b') technical += '<bend><bend-alter>2</bend-alter></bend>';
      if (note.tech === 'PM' || note.tech === '~') {
        technical += `<other-technical>${note.tech === 'PM' ? 'P.M.' : 'vib.'}</other-technical>`;
      }
      const fret = note.tech === 'x' ? '' : `<fret>${note.fret}</fret>`;
      return `<notations>${slides}<technical><string>${note.stringIdx + 1}</string>${fret}${technical}</technical></notations>`;
    }
    const pitchStep = m => NOTE_NAMES[m % 12][0];
    const pitchAlter = m => NOTE_NAMES[m % 12].endsWith('b') ? -1 : 0;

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

      // Only the first member of a chord advances MusicXML's score position.
      let cursor = bar * 16;
      const notesXml = barNotes.map((n, i) => {
        const midi = state.tuningMidis[n.stringIdx] + n.fret;
        const alt = pitchAlter(midi);
        const isChord = i > 0 && barNotes[i - 1].step === n.step;
        const gap = rest(cursor, n.step);
        const length = noteLength(n);
        if (!isChord) cursor = n.step + length;
        const pitch = n.tech === 'x' ? '<unpitched/>' :
          `<pitch><step>${pitchStep(midi)}</step>${alt ? '<alter>-1</alter>' : ''}<octave>${Math.floor(midi / 12) - 1}</octave></pitch>`;
        return `${gap}      <note>${isChord ? '<chord/>' : ''}
        ${pitch}
        ${rhythm(length)}${n.tech === 'x' ? '<notehead>x</notehead>' : ''}
        ${techniqueXml(n)}
      </note>`;
      }).join('\n') + '\n' + rest(cursor, (bar + 1) * 16);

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
        <direction-type><metronome><beat-unit>quarter</beat-unit><per-minute>${state.bpm}</per-minute></metronome></direction-type>
        <sound tempo="${state.bpm}"/>
      </direction>\n` : ''}${notesXml.trimEnd()}
    </measure>\n`;
    }

    return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE score-partwise PUBLIC "-//Recordare//DTD MusicXML 4.0 Partwise//EN" "http://www.musicxml.org/dtds/partwise.dtd">
<score-partwise version="4.0">
  <work><work-title>${state.takeTitle}</work-title></work>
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
      const dur = noteLength(n) * stepTicks;
      const dead = n.tech === 'x';
      const key = dead ? 37 : midi; // GM side stick for a muted rake.
      events.push({ tick: start, bytes: [dead ? 0x99 : 0x90, key, dead ? 60 : 96] });
      events.push({ tick: start + dur, bytes: [dead ? 0x89 : 0x80, key, 0], release: true });
    });

    events.sort((a, b) => a.tick - b.tick || Number(!!b.release) - Number(!!a.release));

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
    writeVlq(64 * stepTicks - lastTick, track);
    track.push(0xFF, 0x2F, 0x00);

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
    const tuning = [...state.tuningMidis].reverse().map(midiToNoteName).join(' ');
    subEl.textContent = `${tuning} · ${state.bpm} BPM`;

    if (state.exportFormat === 'ascii') {
      codeEl.textContent = generateAsciiTab();
      metaEl.textContent = 'Plain text tab (.txt)';
    } else if (state.exportFormat === 'json') {
      codeEl.textContent = generateTakeJson();
      metaEl.textContent = 'JSON · Tuning, timing, frets and techniques';
    } else if (state.exportFormat === 'musicxml') {
      codeEl.textContent = generateMusicXml();
      metaEl.textContent = 'MusicXML · Includes string and fret positions';
    } else {
      const midiBytes = buildMidiBinary();
      codeEl.textContent = ['MIDI · Single track', state.bpm + ' BPM · 4/4', '',
        ...[...state.notes].sort((a, b) => a.step - b.step).map(note => {
          const bar = 1 + Math.floor(note.step / 16);
          const beat = 1 + (note.step % 16) / 4;
          const pitch = note.tech === 'x' ? 'Dead note' : midiToNoteName(state.tuningMidis[note.stringIdx] + note.fret);
          return `Bar ${bar} · Beat ${beat.toFixed(2)} · ${pitch} · ${lengthLabel(noteLength(note))}`;
        })].join('\n');
      metaEl.textContent = `MIDI · ${midiBytes.length} bytes · Pitch and timing` +
        (state.notes.some(n => n.tech === 'x') ? ' · Dead notes use a side stick' : '');
    }
  }

  function downloadCurrentExport() {
    const baseName = `choralim-take-${state.bpm}bpm`;
    let blob;
    let filename;

    if (state.exportFormat === 'ascii') {
      blob = new Blob([generateAsciiTab()], { type: 'text/plain;charset=utf-8' });
      filename = `${baseName}.txt`;
    } else if (state.exportFormat === 'json') {
      blob = new Blob([generateTakeJson()], { type: 'application/json;charset=utf-8' });
      filename = `${baseName}.json`;
    } else if (state.exportFormat === 'musicxml') {
      blob = new Blob([generateMusicXml()], { type: 'application/xml;charset=utf-8' });
      filename = `${baseName}.musicxml`;
    } else {
      blob = new Blob([buildMidiBinary()], { type: 'audio/midi' });
      filename = `${baseName}.mid`;
    }

    downloadBlob(blob, filename);
  }

  function downloadBlob(blob, filename) {
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  /* -------------------- REAL-TIME 60FPS CANVAS VISUALIZERS -------------------- */
  let liveLockStableFrames = 0;

  function renderFrame() {
    drawHeaderPeakMeter();

    if (state.liveInputActive && state.workspace === 'calibrate') {
      pollLiveInputPitch();
    }

    if (state.workspace === 'calibrate') {
      drawStrobeTuner();
      drawHarmonicSpectrum();
    } else if (state.workspace === 'signal') {
      drawDryDiOscilloscope();
    } else if (state.workspace === 'record') {
      drawTakeOverview();
    }

    requestAnimationFrame(renderFrame);
  }

  function pollLiveInputPitch() {
    const det = audio.detectLivePitch();
    if (!det) {
      liveLockStableFrames = 0;
      if (state.tuner.measuredHz !== null && state.workspace === 'calibrate') {
        const s = state.selectedCalString;
        const midi = state.tuningMidis[s];
        updateTunerTarget(s, midiToNoteName(midi), null, midiToFreq(midi), 0, false, STRING_BASE_B[s]);
      }
      return;
    }
    const midiFloat = freqToMidiFloat(det.freq);
    // Compare to the closest open string, even if the incoming note is a semitone off.
    let bestStr = state.selectedCalString;
    let bestDiff = Math.abs(state.tuningMidis[bestStr] - midiFloat);
    for (let s = 0; s < state.stringCount; s++) {
      const diff = Math.abs(state.tuningMidis[s] - midiFloat);
      if (diff < bestDiff) {
        bestDiff = diff;
        bestStr = s;
      }
    }

    const target = state.tuningMidis[bestStr];
    const cents = (midiFloat - target) * 100;
    if (state.tuner.stringIdx !== bestStr) liveLockStableFrames = 0;
    liveLockStableFrames = Math.abs(cents) <= 3 ? liveLockStableFrames + 1 : 0;

    const locked = liveLockStableFrames > 14;
    updateTunerTarget(bestStr, midiToNoteName(target), det.freq, midiToFreq(target), cents, locked, STRING_BASE_B[bestStr]);
    if (locked && !state.calibratedStrings.has(bestStr)) {
      state.selectedCalString = bestStr;
      lockCalibratedString(bestStr);
      showToast(`In tune · String ${bestStr + 1} (${midiToNoteName(target)})`);
    }
  }

  function drawHeaderPeakMeter() {
    const canvas = document.getElementById('headerPeakMeter');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;

    let level = 0;
    const analyser = audio.liveAnalyser || audio.diAnalyser;
    if (analyser) {
      const td = new Float32Array(256);
      analyser.getFloatTimeDomainData(td);
      for (const sample of td) level = Math.max(level, Math.abs(sample));
    }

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
      let color = palette['telemetry-good'];
      if (i >= 15) color = palette['telemetry-clip'];
      else if (i >= 11) color = palette['telemetry-warn'];

      const isLit = i < activeSegs || (i === holdSeg && audio.peakHold > 0.08);
      ctx.fillStyle = isLit ? color : palette['border-hairline'];
      ctx.fillRect(x, 3, segW, h - 6);
    }
  }

  function drawStrobeTuner() {
    const canvas = document.getElementById('tunerStrobeCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;

    if (reducedMotion.matches) state.tuner.displayCents = state.tuner.cents;
    state.tuner.displayCents += (state.tuner.cents - state.tuner.displayCents) * 0.18;
    const clamped = Math.max(-50, Math.min(50, state.tuner.displayCents));
    const norm = (clamped + 50) / 100; // 0..1

    ctx.clearRect(0, 0, w, h);

    // Center locked sweet-spot band (±3¢)
    const centerX = w / 2;
    const sweetHalf = w * 0.035;
    ctx.fillStyle = state.tuner.locked ? palette['telemetry-good-wash'] : palette['border-hairline'];
    ctx.fillRect(centerX - sweetHalf, 4, sweetHalf * 2, h - 8);

    // Precision tick marks
    for (let c = -50; c <= 50; c += 2) {
      const x = ((c + 50) / 100) * w;
      const major = c % 10 === 0;
      const isZero = c === 0;
      ctx.strokeStyle = isZero
        ? palette['telemetry-good']
        : major ? palette['border-bright'] : palette['border-hairline'];
      ctx.lineWidth = isZero ? 1.8 : 1;
      ctx.beginPath();
      ctx.moveTo(x, major ? 8 : 16);
      ctx.lineTo(x, h - (major ? 8 : 16));
      ctx.stroke();
    }

    // Active strobe illumination bar from center to needle
    const needleX = norm * w;
    if (state.tuner.measuredHz === null) return;
    const inTune = Math.abs(clamped) <= 3.0;
    ctx.fillStyle = inTune ? palette['telemetry-good-wash'] : palette['accent-primary-wash'];
    ctx.fillRect(Math.min(centerX, needleX), h / 2 - 4, Math.abs(needleX - centerX), 8);

    // Needle cursor
    ctx.strokeStyle = inTune ? palette['telemetry-good'] : palette['accent-primary'];
    ctx.lineWidth = 2.5;
    ctx.beginPath();
    ctx.moveTo(needleX, 4);
    ctx.lineTo(needleX, h - 4);
    ctx.stroke();

    // Specular head diamond
    ctx.fillStyle = inTune ? palette['telemetry-good'] : palette['accent-primary-soft'];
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
    ctx.strokeStyle = palette['border-hairline'];
    ctx.lineWidth = 1;
    for (let i = 0; i <= 4; i++) {
      const y = padT + (plotH * i) / 4;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(w - padR, y);
      ctx.stroke();
    }

    // Illustrative partials from the selected string model, independent of the input.
    const B = state.tuner.activeB || 1.84e-4;

    const partialAmps = [0.95, 0.78, 0.64, 0.48, 0.39, 0.29, 0.21, 0.14];
    ctx.font = '10px "JetBrains Mono", monospace';
    ctx.textAlign = 'center';

    for (let n = 1; n <= 8; n++) {
      const x = padL + ((n - 0.5) / 8) * plotW;
      const amp = Math.min(0.96, partialAmps[n - 1]);
      const barH = amp * plotH;
      const barW = 14;

      const grad = ctx.createLinearGradient(0, padT + plotH - barH, 0, padT + plotH);
      grad.addColorStop(0, n === 1 ? palette['accent-primary-soft'] : palette['accent-primary']);
      grad.addColorStop(1, palette['accent-primary-wash']);
      ctx.fillStyle = grad;
      ctx.fillRect(x - barW / 2, padT + plotH - barH, barW, barH);

      ctx.fillStyle = palette['ink-secondary'];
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
    ctx.strokeStyle = palette['ink-secondary'];
    ctx.lineWidth = 2;
    ctx.stroke();

    // Curve data dots on integer harmonics
    for (let n = 1; n <= 8; n++) {
      const centsStretch = 1200 * Math.log2(Math.sqrt(1 + B * n * n));
      const x = padL + ((n - 0.5) / 8) * plotW;
      const y = padT + plotH - Math.min(0.92, centsStretch / 14) * plotH;
      ctx.fillStyle = palette['ink-secondary'];
      ctx.beginPath();
      ctx.arc(x, y, 2.7, 0, Math.PI * 2);
      ctx.fill();
    }

    // Axis label
    ctx.fillStyle = palette['ink-muted-elevated'];
    ctx.textAlign = 'left';
    ctx.fillText('H1–8', 4, padT + 8);
    ctx.fillStyle = palette['ink-secondary'];
    ctx.textAlign = 'right';
    ctx.fillText('Example stretch (¢)', w - padR, padT + 8);
  }

  function drawDryDiOscilloscope() {
    const canvas = document.getElementById('dryDiWaveformCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Center hairline
    ctx.strokeStyle = palette['telemetry-di-wash'];
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(0, h / 2);
    ctx.lineTo(w, h / 2);
    ctx.stroke();

    const analyser = audio.diAnalyser;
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
    }
    ctx.strokeStyle = palette['telemetry-di'];
    ctx.lineWidth = 1.4;
    ctx.stroke();

    document.getElementById('diTapTelemetry').textContent = peak > 0
      ? (20 * Math.log10(peak)).toFixed(1) + ' dBFS peak' : 'No signal';
  }

  function drawTakeOverview() {
    const canvas = document.getElementById('recordWaveformCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width;
    const h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Highlight Punch-In Bar region subtly
    const barW = w / 4;
    ctx.fillStyle = state.punchMode && state.isRecording
      ? palette['telemetry-clip-wash']
      : palette['accent-primary-wash'];
    ctx.fillRect(state.punchBar * barW, 0, barW, h);

    // Bar vertical lines
    for (let b = 1; b < 4; b++) {
      ctx.strokeStyle = palette['border-emphasis'];
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(b * barW, 0);
      ctx.lineTo(b * barW, h);
      ctx.stroke();
    }

    // This is a map of the score, with string 1 on top. No audio is stored.
    const lane = h / state.stringCount;
    const column = w / 64;
    for (let row = 0; row < state.stringCount; row++) {
      ctx.fillStyle = palette['border-emphasis'];
      ctx.fillRect(0, Math.floor(lane * (row + 0.5)), w, 1);
    }
    for (const note of state.notes) {
      ctx.fillStyle = note.id === state.selectedNoteId ? palette['accent-primary'] : palette['ink-secondary'];
      ctx.fillRect(note.step * column + 1, note.stringIdx * lane + 1, Math.max(1, column * noteLength(note) - 2), lane - 2);
    }

    // Playhead line
    const phX = (state.playheadStep / 64) * w;
    ctx.strokeStyle = state.isRecording ? palette['telemetry-clip'] : palette['accent-primary'];
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(phX, 0);
    ctx.lineTo(phX, h);
    ctx.stroke();
  }

  /* -------------------- EVENT WIRING & INITIALIZATION -------------------- */
  let modalTrigger;
  function openModal(id) {
    const modal = document.getElementById(id);
    modalTrigger = document.activeElement;
    document.querySelector('.app-shell').inert = true;
    modal.classList.remove('hidden');
    modal.querySelector('[data-close-modal]').focus();
  }

  function closeModal() {
    const modal = document.querySelector('.modal-backdrop:not(.hidden)');
    if (!modal) return;
    modal.classList.add('hidden');
    document.querySelector('.app-shell').inert = false;
    const trigger = modalTrigger?.isConnected ? modalTrigger : document.getElementById(modalTrigger?.id);
    trigger?.focus({ preventScroll: true });
    modalTrigger = null;
  }

  function openWorkspaceFromHash() {
    const workspace = location.hash.slice(1);
    const tabs = [...document.querySelectorAll('.ws-tab')];
    (tabs.find(tab => tab.dataset.workspace === workspace) || tabs[0]).click();
  }

  function bindGlobalEvents() {
    window.addEventListener('hashchange', openWorkspaceFromHash);
    document.getElementById('tabStaffContainer').addEventListener('keydown', e => {
      if (e.altKey || !e.key.startsWith('Arrow')) return;
      const { cellStr, cellStep } = e.target.dataset;
      const string = Number(cellStr) + (e.key === 'ArrowUp' ? -1 : e.key === 'ArrowDown' ? 1 : 0);
      const step = Number(cellStep) + (e.key === 'ArrowLeft' ? -1 : e.key === 'ArrowRight' ? 1 : 0);
      const next = document.querySelector(`[data-cell-str="${string}"][data-cell-step="${step}"]`);
      e.preventDefault();
      if (next) {
        e.target.tabIndex = -1;
        next.tabIndex = 0;
        next.focus();
      }
    });

    // Workspace Tab Switcher
    document.querySelectorAll('.ws-tab').forEach(tab => {
      tab.addEventListener('click', () => {
        const ws = tab.dataset.workspace;
        if (state.workspace !== ws) {
          stopReferences();
          document.querySelector('.workspace-viewport').scrollTop = 0;
        }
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
        liveBtn.querySelector('.live-label').textContent = 'Use live input';
        updateInputMode();
        return;
      }

      liveBtn.disabled = true;
      try {
        await audio.enableLiveInput();
        state.liveInputActive = true;
        liveBtn.classList.add('active');
        liveBtn.setAttribute('aria-pressed', 'true');
        liveBtn.querySelector('.live-label').textContent = 'Stop live input';
        updateInputMode();
      } catch {
        audio.disableLiveInput();
        showToast('Could not open the microphone. Check browser permissions.');
      } finally {
        liveBtn.disabled = false;
      }
    });

    function updateInputMode() {
      if (state.isRecording) stopTransport();
      const live = state.liveInputActive;
      document.getElementById('footerEngineDot').classList.toggle('live', live);
      document.getElementById('footerStatusText').textContent = live
        ? 'Live input · Single notes only' : 'Synth guitar · Demo takes';
      document.getElementById('tunerSourceHint').textContent = live
        ? 'Pluck one open string at a time.' : 'Reference pitch · Enable live input for a reading.';
      document.getElementById('recordBtnLabel').textContent = live ? 'Record notes' : 'Run demo take';
      document.getElementById('recordTakeBtn').title = live
        ? 'Replace the take with four bars of single notes (R)' : 'Replace the take with the selected example (R)';
      const punch = document.getElementById('punchInBtn');
      punch.textContent = live ? 'Punch in' : 'Demo punch';
      punch.title = live ? 'Record over this bar (Shift+R)' : 'Replace this bar with the demo phrase (Shift+R)';
      document.getElementById('measureNoiseBtn').disabled = !live;
      document.getElementById('roomNoiseFloorVal').textContent = live ? '—' : 'No input';
      resetReferences();
    }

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
      if (!audio.liveAnalyser) return;
      const samples = new Float32Array(audio.liveAnalyser.fftSize);
      audio.liveAnalyser.getFloatTimeDomainData(samples);
      const power = samples.reduce((total, v) => total + v * v, 0) / samples.length;
      document.getElementById('roomNoiseFloorVal').textContent =
        power ? (10 * Math.log10(power)).toFixed(1) + ' dBFS RMS' : 'No signal';
    });

    document.getElementById('pluckSelectedBtn').addEventListener('click', () => playReference(state.selectedCalString));
    document.getElementById('autoCalibrateBtn').addEventListener('click', playAllStrings);
    document.getElementById('resetCalibrationBtn').addEventListener('click', resetReferences);

    document.getElementById('saveProfileBtn').addEventListener('click', () => {
      const setup = {
        guitar: document.getElementById('profileNameInput').value.trim(),
        pickup: document.getElementById('pickupCharSelect').selectedOptions[0].textContent,
        openStrings: state.tuningMidis.map(midiToNoteName)
      };
      downloadBlob(new Blob([JSON.stringify(setup, null, 2)], { type: 'application/json' }), 'choralim-setup.json');
    });

    // Workspace 02 Controls
    document.querySelectorAll('#monitorPathCompare .seg-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        state.auditionPath = btn.dataset.path;
        document.querySelectorAll('#monitorPathCompare .seg-btn').forEach(b => {
          b.setAttribute('aria-pressed', b.classList.toggle('active', b.dataset.path === state.auditionPath));
        });
        audio.syncDspParams();
        strumTestChord();
        showToast(state.auditionPath === 'dry'
          ? 'Dry DI · Before effects'
          : 'Monitor · Web Audio effects');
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

    // Seek within the four-bar overview
    document.getElementById('recordWaveformWrap').addEventListener('click', (e) => {
      if (state.isRecording) return;
      if (state.isPlaying) releaseTransport();
      const rect = e.currentTarget.getBoundingClientRect();
      const ratio = Math.max(0, Math.min(0.99, (e.clientX - rect.left) / rect.width));
      state.playheadStep = Math.floor(ratio * 64);
      if (state.isPlaying) return scheduleTransportTick();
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

    const lengthSelect = document.getElementById('noteLength');
    for (const [ticks] of LENGTHS) lengthSelect.add(new Option(lengthLabel(ticks), ticks));
    lengthSelect.addEventListener('change', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (!note) return;
      for (const n of state.notes) {
        if (n.step === note.step) n.length = Number(lengthSelect.value);
      }
      renderTabStaff();
      renderNoteInspector();
    });

    document.querySelectorAll('#techBtnGroup .tech-btn').forEach(btn => {
      btn.addEventListener('click', () => {
        const note = state.notes.find(n => n.id === state.selectedNoteId);
        if (!note) return;
        note.tech = btn.dataset.tech;
        const midi = state.tuningMidis[note.stringIdx] + note.fret;
        audio.pluck(midi, { stringIdx: note.stringIdx, tech: note.tech, duration: 1.1 });
        renderFretboard('recordFretboard', 'record');
        renderTabStaff();
        renderNoteInspector();
        updateTakeStats();
      });
    });

    document.getElementById('confirmNoteBtn').addEventListener('click', () => {
      const note = state.notes.find(n => n.id === state.selectedNoteId);
      if (!note) return;
      note.conf = 100;
      note.suggested = false;
      renderTabStaff();
      renderNoteInspector();
      updateTakeStats();
      showToast('Position kept.');
    });

    document.getElementById('deleteNoteBtn').addEventListener('click', deleteSelectedNote);

    // Export Modal
    document.getElementById('openExportBtn').addEventListener('click', () => {
      renderExportPreview();
      openModal('exportModal');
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
        showToast('Preview copied.');
      } catch (_) {
        showToast('Clipboard unavailable. Select the preview text to copy it.');
      }
    });

    document.getElementById('downloadExportBtn').addEventListener('click', downloadCurrentExport);

    // Modal close buttons & backdrop click
    document.querySelectorAll('[data-close-modal]').forEach(btn => {
      btn.addEventListener('click', closeModal);
    });

    document.querySelectorAll('.modal-backdrop').forEach(backdrop => {
      backdrop.addEventListener('click', (e) => {
        if (e.target === backdrop) closeModal();
      });
    });

    // Global Keyboard Shortcuts (Spacebar Play/Pause, 0-24 Fret Editing, Delete, Escape)
    window.addEventListener('keydown', (e) => {
      const tag = e.target.tagName;
      const inInput = tag === 'INPUT' || tag === 'SELECT' || tag === 'TEXTAREA';

      if (e.key === 'Escape') {
        closeModal();
        return;
      }

      if (inInput || document.querySelector('.modal-backdrop:not(.hidden)')) return;
      if (e.ctrlKey || e.metaKey) {
        if (state.workspace === 'record' && e.key.toLowerCase() === 'e') {
          e.preventDefault();
          document.getElementById('openExportBtn').click();
          return;
        }
        if (['1', '2', '3'].includes(e.key)) {
          e.preventDefault();
          document.querySelectorAll('.ws-tab')[Number(e.key) - 1].click();
        }
        return;
      }
      if (state.workspace === 'record') {
        const selected = state.notes.find(n => n.id === state.selectedNoteId);
        if (e.key.toLowerCase() === 'r' && !e.repeat) {
          e.preventDefault();
          if (state.isRecording) stopTransport();
          else startRecording(e.shiftKey);
          return;
        }
        if (e.key === '[' || e.key === ']') {
          e.preventDefault();
          const notes = state.notes.filter(needsReview).sort((a, b) => a.step - b.step);
          if (!notes.length) return showToast('No positions to review.');
          if (e.key === '[') notes.reverse();
          const index = notes.indexOf(selected);
          const next = index >= 0 ? notes[index + 1] :
            notes.find(n => e.key === '[' ? n.step < selected?.step : n.step > selected?.step);
          selectNote((next || notes[0]).id);
          document.querySelector('.tab-note-pill.selected')?.scrollIntoView({ block: 'nearest' });
          return;
        }
        if (selected && e.altKey && ['ArrowUp', 'ArrowDown'].includes(e.key)) {
          e.preventDefault();
          const direction = e.key === 'ArrowUp' ? -1 : 1;
          const alt = getAlternatePositions(state.tuningMidis[selected.stringIdx] + selected.fret, selected.stringIdx)
            .filter(p => (p.stringIdx - selected.stringIdx) * direction > 0)
            .sort((a, b) => (a.stringIdx - b.stringIdx) * direction)[0];
          if (alt) moveSelectedNoteToPosition(alt.stringIdx, alt.fret);
          return;
        }
        if (e.key === 'Enter' && selected && (needsReview(selected) || selected.suggested) &&
            (tag !== 'BUTTON' || e.target.querySelector('.tab-note-pill.selected'))) {
          e.preventDefault();
          document.getElementById('confirmNoteBtn').click();
          return;
        }
      }
      if (tag === 'BUTTON' && !e.target.matches('.tab-step-cell') && e.code === 'Space') return;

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
    openWorkspaceFromHash();
    requestAnimationFrame(renderFrame);
  }

  document.addEventListener('DOMContentLoaded', init);
})();
