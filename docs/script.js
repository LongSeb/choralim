/* ==========================================================================
   CHORALIM — Interactive Product Marketing & Studio Explorer Script
   Pure ES6+, zero external dependencies, zero console errors.
   ========================================================================== */

(function () {
  'use strict';

  const prefersReducedMotion = window.matchMedia('(prefers-reduced-motion: reduce)').matches;

  /* ------------------------------------------------------------------------
     1. Mobile Navigation Drawer & Sticky Product Bar State
     ------------------------------------------------------------------------ */
  const mobileToggle = document.getElementById('mobileNavToggle');
  const mobileDrawer = document.getElementById('mobileNavDrawer');
  const productBar = document.getElementById('productBar');

  if (mobileToggle && mobileDrawer) {
    mobileToggle.addEventListener('click', () => {
      const expanded = mobileToggle.getAttribute('aria-expanded') === 'true';
      mobileToggle.setAttribute('aria-expanded', String(!expanded));
      mobileDrawer.hidden = expanded;
    });

    mobileDrawer.querySelectorAll('a').forEach((link) => {
      link.addEventListener('click', () => {
        mobileToggle.setAttribute('aria-expanded', 'false');
        mobileDrawer.hidden = true;
      });
    });
  }

  if (productBar) {
    const updateStickyState = () => {
      productBar.classList.toggle('is-stuck', window.scrollY > 56);
    };
    window.addEventListener('scroll', updateStickyState, { passive: true });
    updateStickyState();
  }

  /* ------------------------------------------------------------------------
     2. Smooth Scroll Reveal (Zero Layout Shift)
     ------------------------------------------------------------------------ */
  const revealNodes = document.querySelectorAll('.reveal');
  if ('IntersectionObserver' in window && !prefersReducedMotion) {
    const observer = new IntersectionObserver(
      (entries) => {
        entries.forEach((entry) => {
          if (entry.isIntersecting) {
            entry.target.classList.add('is-visible');
            observer.unobserve(entry.target);
          }
        });
      },
      { threshold: 0.12, rootMargin: '0px 0px -36px 0px' }
    );

    revealNodes.forEach((el) => {
      if (!el.classList.contains('is-visible')) {
        observer.observe(el);
      }
    });
  } else {
    revealNodes.forEach((el) => el.classList.add('is-visible'));
  }

  /* ------------------------------------------------------------------------
     3. Interactive 01–05 Workflow Explorer Data & Switching
     ------------------------------------------------------------------------ */
  const TAB_META = {
    '01': {
      chrome: 'CALIBRATION SUITE',
      callouts: [
        {
          badge: 'A',
          title: '60-Second Open-String Sweep',
          desc: 'Pluck each open string once to lock pitch, decay envelope, and gauge-specific stiffness coefficient B.'
        },
        {
          badge: 'B',
          title: 'Unambiguous Fret Separation',
          desc: 'Uses overtone stretch physics to tell String 2 · Fret 5 apart from String 3 · Fret 9 on the same pitch.'
        },
        {
          badge: 'C',
          title: 'Saved Guitar Profiles',
          desc: 'Store independent fingerprints for your Strat, Les Paul, 7-string, or alternate tunings like DADGAD and Open G.'
        }
      ]
    },
    '02': {
      chrome: 'DUAL-PATH PLUGIN HOST',
      callouts: [
        {
          badge: 'A',
          title: 'Pre-FX Dry DI Isolation',
          desc: 'Taps raw Hi-Z audio before any amp sim or overdrive so harmonic analysis stays spotless at 94 dB SNR.'
        },
        {
          badge: 'B',
          title: 'Native VST3 & AU Rack',
          desc: 'Host Neural DSP Archetype: John Mayer X, Helix Native, or Valhalla directly inside Choralim with sub-5ms monitoring.'
        },
        {
          badge: 'C',
          title: 'No External Splitter Required',
          desc: 'Use the audio interface already on your desk—no Quad Cortex, DI box, or DAW loopback hacks.'
        }
      ]
    },
    '03': {
      chrome: 'LIVE POLYPHONIC ENGINE',
      callouts: [
        {
          badge: 'A',
          title: 'Real-Time Onset & Fret Trace',
          desc: 'Tracks single-note melodies, double-stops, and extended voicings simultaneously on your CPU.'
        },
        {
          badge: 'B',
          title: 'Ergonomic Hand-Position Solver',
          desc: 'Combines inharmonicity likelihood with human left-hand reach constraints to eliminate impossible stretches.'
        },
        {
          badge: 'C',
          title: 'Per-Note Confidence Telemetry',
          desc: 'Flags ambiguous harmonics visually so you know at a glance which bars are locked and where to review.'
        }
      ]
    },
    '04': {
      chrome: 'TAB EDITOR & RE-VOICING',
      callouts: [
        {
          badge: 'A',
          title: 'One-Click String Re-Voicing',
          desc: 'Swap any note between equivalent fretboard positions while preserving exact pitch, duration, and phrasing.'
        },
        {
          badge: 'B',
          title: 'Live Hand-Span Recalculation',
          desc: 'Immediately updates biomechanical fret span and B-match confidence as you adjust a phrase to your hands.'
        },
        {
          badge: 'C',
          title: 'Studio Score Export',
          desc: 'Export clean, bar-aligned Guitar Pro (.gp), MusicXML, MIDI, or ASCII tab ready for bandmates or DAWs.'
        }
      ]
    },
    '05': {
      chrome: 'ACOUSTIC & ROOM PROFILER (PHASE 2)',
      callouts: [
        {
          badge: 'A',
          title: 'Room Noise-Floor Calibration',
          desc: 'Measures ambient hum and room RT60 before recording to tune transient gates for acoustic guitars.'
        },
        {
          badge: 'B',
          title: 'Condenser, Stereo XY & Hybrid',
          desc: 'Supports single 12th-fret condensers, stereo pairs, and phase-aligned mic + piezo acoustic setups.'
        },
        {
          badge: 'C',
          title: 'Zero-Pickup Natural Feel',
          desc: 'Designed for fingerstyle and steel-string acoustic players who want accurate tabs without mounting MIDI hardware.'
        }
      ]
    }
  };

  const tabButtons = Array.from(document.querySelectorAll('.explorer-tab'));
  const tabPanels = Array.from(document.querySelectorAll('.stage-panel'));
  const stageModeLabel = document.getElementById('stageModeLabel');
  const explorerCallouts = document.getElementById('explorerCallouts');

  let activeTabId = '01';
  let transcribeRunning = true;
  let transcribeTimer = null;

  function renderCallouts(tabId) {
    if (!explorerCallouts || !TAB_META[tabId]) return;
    const items = TAB_META[tabId].callouts;
    explorerCallouts.innerHTML = items
      .map(
        (item) => `
        <div class="callout-item">
          <span class="callout-badge" aria-hidden="true">${item.badge}</span>
          <div>
            <h4 class="callout-title">${item.title}</h4>
            <p class="callout-desc">${item.desc}</p>
          </div>
        </div>
      `
      )
      .join('');
  }

  function activateTab(tabId) {
    activeTabId = tabId;

    tabButtons.forEach((btn) => {
      const selected = btn.dataset.tab === tabId;
      btn.classList.toggle('is-active', selected);
      btn.setAttribute('aria-selected', String(selected));
    });

    tabPanels.forEach((panel) => {
      const match = panel.id === `panel-${tabId}`;
      panel.classList.toggle('is-active', match);
      panel.hidden = !match;
    });

    if (stageModeLabel && TAB_META[tabId]) {
      stageModeLabel.textContent = TAB_META[tabId].chrome;
    }

    renderCallouts(tabId);

    // Manage Tab 03 playback interval cleanly
    if (tabId === '03' && transcribeRunning && !prefersReducedMotion) {
      startTranscribeLoop();
    } else {
      stopTranscribeLoop();
    }
  }

  tabButtons.forEach((btn, idx) => {
    btn.addEventListener('click', () => activateTab(btn.dataset.tab));
    btn.addEventListener('keydown', (e) => {
      let nextIdx = null;
      if (e.key === 'ArrowRight') nextIdx = (idx + 1) % tabButtons.length;
      if (e.key === 'ArrowLeft') nextIdx = (idx - 1 + tabButtons.length) % tabButtons.length;
      if (e.key === 'Home') nextIdx = 0;
      if (e.key === 'End') nextIdx = tabButtons.length - 1;
      if (nextIdx !== null) {
        e.preventDefault();
        tabButtons[nextIdx].focus();
        activateTab(tabButtons[nextIdx].dataset.tab);
      }
    });
  });

  /* ------------------------------------------------------------------------
     4. PANEL 01 — Interactive String Calibration Suite
     ------------------------------------------------------------------------ */
  const STRINGS_6 = [
    { num: 6, note: 'E2', hz: 82.41, cents: -0.2, beta: '0.84 × 10⁻⁴', betaFactor: 0.34, gauge: '.046 Wound' },
    { num: 5, note: 'A2', hz: 110.00, cents: +0.3, beta: '1.12 × 10⁻⁴', betaFactor: 0.45, gauge: '.036 Wound' },
    { num: 4, note: 'D3', hz: 146.83, cents: -0.1, beta: '1.58 × 10⁻⁴', betaFactor: 0.56, gauge: '.026 Wound' },
    { num: 3, note: 'G3', hz: 196.00, cents: +0.4, beta: '2.94 × 10⁻⁴', betaFactor: 0.88, gauge: '.017 Plain' },
    { num: 2, note: 'B3', hz: 246.94, cents: -0.3, beta: '2.15 × 10⁻⁴', betaFactor: 0.70, gauge: '.013 Plain' },
    { num: 1, note: 'E4', hz: 329.63, cents: +0.1, beta: '3.42 × 10⁻⁴', betaFactor: 0.96, gauge: '.010 Plain' }
  ];

  const STRING_7_B1 = {
    num: 7,
    note: 'B1',
    hz: 61.74,
    cents: -0.4,
    beta: '0.68 × 10⁻⁴',
    betaFactor: 0.28,
    gauge: '.059 Wound'
  };

  let isSevenString = false;
  let selectedStringNote = 'E2';

  const stringSelectorEl = document.getElementById('stringSelector');
  const sevenStringToggle = document.getElementById('sevenStringToggle');
  const calHz = document.getElementById('calHz');
  const calCents = document.getElementById('calCents');
  const calBeta = document.getElementById('calBeta');
  const calGauge = document.getElementById('calGauge');
  const calActiveStringLabel = document.getElementById('calActiveStringLabel');
  const calNeedle = document.getElementById('calNeedle');
  const calSpectrumSvg = document.getElementById('calSpectrumSvg');

  function getActiveStrings() {
    return isSevenString ? [STRING_7_B1, ...STRINGS_6] : STRINGS_6;
  }

  function renderCalibrationSpectrum(strObj) {
    if (!calSpectrumSvg) return;
    const partials = 8;
    let svgContent = `
      <defs>
        <linearGradient id="barGrad" x1="0" y1="0" x2="0" y2="1">
          <stop offset="0%" stop-color="#FFD9B8"/>
          <stop offset="55%" stop-color="#FFAE78"/>
          <stop offset="100%" stop-color="#FF7A2E" stop-opacity="0.35"/>
        </linearGradient>
      </defs>
      <g stroke="rgba(255,255,255,0.06)" stroke-width="1">
        <line x1="20" y1="28" x2="400" y2="28"/>
        <line x1="20" y1="68" x2="400" y2="68"/>
        <line x1="20" y1="108" x2="400" y2="108"/>
        <line x1="20" y1="148" x2="400" y2="148"/>
      </g>
    `;

    for (let n = 1; n <= partials; n++) {
      const baseX = 34 + (n - 1) * 48;
      // Realistic quadratic stretch shift for visual clarity
      const stretchPx = Math.round(strObj.betaFactor * n * n * 0.24);
      const amp = Math.max(24, Math.round(118 * Math.pow(0.76, n - 1) + (n === 3 ? 12 : 0)));
      const yTop = 148 - amp;

      // Ideal harmonic tick
      svgContent += `
        <line x1="${baseX}" y1="148" x2="${baseX}" y2="${Math.max(26, yTop - 6)}" stroke="rgba(255,255,255,0.18)" stroke-dasharray="2 2" stroke-width="1"/>
        <rect x="${baseX + stretchPx - 4}" y="${yTop}" width="8" height="${amp}" rx="1.5" fill="url(#barGrad)"/>
        <text x="${baseX - 4}" y="166" fill="#85817C" font-family="JetBrains Mono, monospace" font-size="9">f${n}</text>
      `;
    }

    svgContent += `
      <text x="20" y="16" fill="#85817C" font-family="JetBrains Mono, monospace" font-size="8.5">PARTIAL DISPERSION (MEASURED VS IDEAL HARMONIC)</text>
      <text x="310" y="16" fill="#FFAE78" font-family="JetBrains Mono, monospace" font-size="8.5">B = ${strObj.beta}</text>
    `;
    calSpectrumSvg.innerHTML = svgContent;
  }

  function selectCalibrationString(noteName) {
    const list = getActiveStrings();
    const target = list.find((s) => s.note === noteName) || list[0];
    selectedStringNote = target.note;

    if (stringSelectorEl) {
      stringSelectorEl.classList.toggle('is-seven', isSevenString);
      stringSelectorEl.innerHTML = list
        .map(
          (s) => `
          <button type="button" class="string-btn ${s.note === selectedStringNote ? 'is-selected' : ''}" data-note="${s.note}">
            <span class="str-note">${s.note}</span>
            <span class="str-idx">STR ${s.num}</span>
          </button>
        `
        )
        .join('');

      stringSelectorEl.querySelectorAll('.string-btn').forEach((btn) => {
        btn.addEventListener('click', () => selectCalibrationString(btn.dataset.note));
      });
    }

    if (calHz) calHz.textContent = `${target.hz.toFixed(2)} Hz`;
    if (calCents) calCents.textContent = `${target.cents >= 0 ? '+' : ''}${target.cents.toFixed(1)} ¢`;
    if (calBeta) calBeta.textContent = target.beta;
    if (calGauge) calGauge.textContent = target.gauge;
    if (calActiveStringLabel) calActiveStringLabel.textContent = `STRING ${target.num} · ${target.note} · LOCKED`;
    if (calNeedle) {
      const pct = 50 + target.cents * 2.2;
      calNeedle.style.left = `${pct}%`;
    }

    renderCalibrationSpectrum(target);
  }

  if (sevenStringToggle) {
    sevenStringToggle.addEventListener('click', () => {
      isSevenString = !isSevenString;
      sevenStringToggle.setAttribute('aria-pressed', String(isSevenString));
      sevenStringToggle.textContent = `7-String (B1): ${isSevenString ? 'ON' : 'OFF'}`;
      if (!isSevenString && selectedStringNote === 'B1') {
        selectedStringNote = 'E2';
      }
      selectCalibrationString(isSevenString ? 'B1' : selectedStringNote);
    });
  }

  /* ------------------------------------------------------------------------
     5. PANEL 02 — Interactive Dual-Path Plugin Host
     ------------------------------------------------------------------------ */
  const AMP_PRESETS = {
    clean: {
      gain: 2.8,
      treble: 6.4,
      mid: 5.6,
      reverb: 3.9,
      master: 7.2,
      summary: 'Monitor: Warm clean headroom · Dry DI untouched'
    },
    edge: {
      gain: 5.7,
      treble: 6.9,
      mid: 6.8,
      reverb: 3.1,
      master: 6.5,
      summary: 'Monitor: Dynamic edge-of-breakup crunch · Dry DI untouched'
    },
    lead: {
      gain: 8.2,
      treble: 7.4,
      mid: 7.6,
      reverb: 4.8,
      master: 5.8,
      summary: 'Monitor: Saturated mid-boost lead · Dry DI untouched'
    }
  };

  let ampBypassed = false;
  let currentPreset = 'clean';

  const ampBypassBtn = document.getElementById('ampBypassBtn');
  const ampBypassLabel = document.getElementById('ampBypassLabel');
  const wetRailCard = document.getElementById('wetRailCard');
  const presetPills = Array.from(document.querySelectorAll('.preset-pill'));
  const presetSummary = document.getElementById('presetSummary');
  const dryMeter = document.getElementById('dryMeter');

  function setKnobAngle(el, val) {
    if (!el) return;
    const deg = -135 + (val / 10) * 270;
    el.style.transform = `rotate(${deg.toFixed(1)}deg)`;
  }

  function applyAmpPreset(presetKey) {
    currentPreset = presetKey;
    const data = AMP_PRESETS[presetKey];
    if (!data) return;

    presetPills.forEach((pill) => {
      pill.classList.toggle('is-active', pill.dataset.preset === presetKey);
    });

    setKnobAngle(document.getElementById('knobGain'), data.gain);
    setKnobAngle(document.getElementById('knobTreble'), data.treble);
    setKnobAngle(document.getElementById('knobMid'), data.mid);
    setKnobAngle(document.getElementById('knobReverb'), data.reverb);
    setKnobAngle(document.getElementById('knobMaster'), data.master);

    const setVal = (id, v) => {
      const node = document.getElementById(id);
      if (node) node.textContent = v.toFixed(1);
    };
    setVal('valGain', data.gain);
    setVal('valTreble', data.treble);
    setVal('valMid', data.mid);
    setVal('valReverb', data.reverb);
    setVal('valMaster', data.master);

    if (presetSummary) {
      presetSummary.textContent = ampBypassed
        ? 'Monitor: Amp Bypassed (Direct Clean DI) · Transcription Active'
        : data.summary;
    }
  }

  presetPills.forEach((pill) => {
    pill.addEventListener('click', () => applyAmpPreset(pill.dataset.preset));
  });

  if (ampBypassBtn) {
    ampBypassBtn.addEventListener('click', () => {
      ampBypassed = !ampBypassed;
      ampBypassBtn.setAttribute('aria-pressed', String(ampBypassed));
      if (ampBypassLabel) ampBypassLabel.textContent = ampBypassed ? 'BYPASSED' : 'AMP ACTIVE';
      if (wetRailCard) wetRailCard.classList.toggle('is-bypassed', ampBypassed);
      applyAmpPreset(currentPreset);
    });
  }

  // Subtle living Dry DI input meter shimmer when Panel 02 is visible
  if (dryMeter && !prefersReducedMotion) {
    let meterTick = 0;
    setInterval(() => {
      if (activeTabId !== '02') return;
      meterTick += 1;
      const pct = 58 + Math.round(Math.sin(meterTick * 0.7) * 14 + Math.cos(meterTick * 1.3) * 7);
      dryMeter.style.width = `${pct}%`;
    }, 320);
  }

  /* ------------------------------------------------------------------------
     6. PANEL 03 — Live Waveform -> Fretboard Trace -> Real-Time Tab
     ------------------------------------------------------------------------ */
  // 8-step G-major neo-soul / blues lick
  const LIVE_STEPS = [
    { label: 'G3 · STR 4 FR 5 (99.1%)', notes: [{ s: 4, f: 5 }] },
    { label: 'B3+D4 · DOUBLE-STOP (98.4%)', notes: [{ s: 3, f: 4 }, { s: 2, f: 3 }] },
    { label: 'E4 · STR 2 FR 5 (98.9%)', notes: [{ s: 2, f: 5 }] },
    { label: 'G4 · STR 2 FR 8 (97.6%)', notes: [{ s: 2, f: 8 }] },
    { label: 'F#4 · STR 2 FR 7 (98.2%)', notes: [{ s: 2, f: 7 }] },
    { label: 'D4+G4 · TRIAD TOP (97.8%)', notes: [{ s: 3, f: 7 }, { s: 2, f: 8 }] },
    { label: 'B3 · STR 3 FR 4 (99.3%)', notes: [{ s: 3, f: 4 }] },
    { label: 'G3 · STR 4 FR 5 (99.4%)', notes: [{ s: 4, f: 5 }] }
  ];

  const STRING_NAMES = ['e', 'B', 'G', 'D', 'A', 'E']; // s: 1..6
  let liveStepIdx = 0;

  const transcribeWaveSvg = document.getElementById('transcribeWaveSvg');
  const wavePlayhead = document.getElementById('wavePlayhead');
  const liveFretboard = document.getElementById('liveFretboard');
  const liveTabStream = document.getElementById('liveTabStream');
  const transcribeNoteReadout = document.getElementById('transcribeNoteReadout');
  const playPhraseBtn = document.getElementById('playPhraseBtn');
  const playPhraseIcon = document.getElementById('playPhraseIcon');
  const playPhraseText = document.getElementById('playPhraseText');

  function renderWaveformSvg() {
    if (!transcribeWaveSvg) return;
    let bars = '<line x1="0" y1="36" x2="760" y2="36" stroke="rgba(255,255,255,0.08)" stroke-width="1"/>';
    for (let i = 0; i < 95; i++) {
      const x = i * 8 + 4;
      const beatDist = Math.abs((i % 12) - 2);
      const env = Math.max(0.12, Math.exp(-beatDist * 0.38));
      const h = Math.round(env * (18 + ((i * 19) % 14)));
      const isOnset = i % 12 === 2;
      bars += `<rect x="${x}" y="${36 - h}" width="3" height="${h * 2}" rx="1" fill="${
        isOnset ? '#FFAE78' : 'rgba(243,241,238,0.28)'
      }"/>`;
    }
    transcribeWaveSvg.innerHTML = bars;
  }

  function renderTranscribeStep(stepIdx) {
    const step = LIVE_STEPS[stepIdx];
    if (!step) return;

    if (transcribeNoteReadout) {
      transcribeNoteReadout.textContent = `ACTIVE: ${step.label}`;
    }

    if (wavePlayhead) {
      const pct = 6 + (stepIdx / (LIVE_STEPS.length - 1)) * 88;
      wavePlayhead.style.left = `${pct}%`;
    }

    // Render mini fretboard (frets 1..10)
    if (liveFretboard) {
      let html = '<div class="fb-grid">';
      html += '<div class="fb-fret-num"></div>';
      for (let f = 1; f <= 10; f++) {
        html += `<div class="fb-fret-num">${f}</div>`;
      }
      for (let s = 1; s <= 6; s++) {
        html += `<div class="fb-str-label">${STRING_NAMES[s - 1]}</div>`;
        for (let f = 1; f <= 10; f++) {
          const hit = step.notes.find((n) => n.s === s && n.f === f);
          html += `<div class="fb-cell">${hit ? `<span class="fb-dot">${f}</span>` : ''}</div>`;
        }
      }
      html += '</div>';
      liveFretboard.innerHTML = html;
    }

    // Render 6-string tab stream
    if (liveTabStream) {
      let tabHtml = '';
      for (let s = 1; s <= 6; s++) {
        let row = `<div class="tab-line"><span>${STRING_NAMES[s - 1]}|</span>`;
        LIVE_STEPS.forEach((st, idx) => {
          const note = st.notes.find((n) => n.s === s);
          const isAct = idx === stepIdx && note;
          const cellText = note ? `-${note.f}-` : '---';
          row += `<span class="tab-step ${isAct ? 'is-active' : ''}">${cellText}</span>`;
        });
        row += '<span>|</span></div>';
        tabHtml += row;
      }
      liveTabStream.innerHTML = tabHtml;
    }
  }

  function startTranscribeLoop() {
    stopTranscribeLoop();
    transcribeTimer = setInterval(() => {
      liveStepIdx = (liveStepIdx + 1) % LIVE_STEPS.length;
      renderTranscribeStep(liveStepIdx);
    }, 680);
  }

  function stopTranscribeLoop() {
    if (transcribeTimer) {
      clearInterval(transcribeTimer);
      transcribeTimer = null;
    }
  }

  if (playPhraseBtn) {
    playPhraseBtn.addEventListener('click', () => {
      transcribeRunning = !transcribeRunning;
      if (playPhraseIcon) playPhraseIcon.textContent = transcribeRunning ? '❚❚' : '▶';
      if (playPhraseText) playPhraseText.textContent = transcribeRunning ? 'Pause Live Stream' : 'Resume Live Stream';
      if (transcribeRunning) {
        startTranscribeLoop();
      } else {
        stopTranscribeLoop();
      }
    });
  }

  /* ------------------------------------------------------------------------
     7. PANEL 04 — Interactive Edit & One-Click String Re-Voicing
     ------------------------------------------------------------------------ */
  const REVOICE_NOTES = [
    { id: 'n0', col: 0, editable: false, s: 4, f: 5, pitch: 'G3 · 196.00 Hz' },
    { id: 'n1', col: 1, editable: false, s: 3, f: 4, pitch: 'B3 · 246.94 Hz' },
    {
      id: 'n2',
      col: 2,
      editable: true,
      pitch: 'E4 · 329.63 Hz',
      activeVariant: 0,
      variants: [
        { s: 2, f: 5, pos: 'Str 2 (B) · Fret 5', alt: 'Str 3 (G) · Fret 9', conf: '98.4% B-Match', span: '3 Frets (Ergonomic)' },
        { s: 3, f: 9, pos: 'Str 3 (G) · Fret 9', alt: 'Str 2 (B) · Fret 5', conf: '96.1% Alt Voicing', span: '5 Frets (Slide Feel)' }
      ]
    },
    { id: 'n3', col: 3, editable: false, s: 2, f: 8, pitch: 'G4 · 392.00 Hz' },
    {
      id: 'n4',
      col: 4,
      editable: true,
      pitch: 'D4 · 293.66 Hz',
      activeVariant: 0,
      variants: [
        { s: 2, f: 3, pos: 'Str 2 (B) · Fret 3', alt: 'Str 3 (G) · Fret 7', conf: '97.9% B-Match', span: '3 Frets (Ergonomic)' },
        { s: 3, f: 7, pos: 'Str 3 (G) · Fret 7', alt: 'Str 2 (B) · Fret 3', conf: '96.8% Alt Voicing', span: '2 Frets (Compact)' }
      ]
    },
    { id: 'n5', col: 5, editable: false, s: 4, f: 5, pitch: 'G3 · 196.00 Hz' }
  ];

  let selectedRvId = 'n2';

  const revoiceTabBox = document.getElementById('revoiceTabBox');
  const swapVoicingBtn = document.getElementById('swapVoicingBtn');
  const exportGpDemoBtn = document.getElementById('exportGpDemoBtn');
  const exportToast = document.getElementById('exportToast');

  function getNoteCoords(n) {
    if (!n.editable) return { s: n.s, f: n.f };
    const v = n.variants[n.activeVariant];
    return { s: v.s, f: v.f };
  }

  function renderRevoiceEditor() {
    if (!revoiceTabBox) return;

    let html = '';
    for (let s = 1; s <= 6; s++) {
      html += `<div class="rv-line"><span class="rv-str-name">${STRING_NAMES[s - 1]}|</span><div class="rv-slots">`;
      for (let col = 0; col < 6; col++) {
        const note = REVOICE_NOTES.find((n) => n.col === col);
        const coords = note ? getNoteCoords(note) : null;
        if (note && coords && coords.s === s) {
          const classes = [
            'rv-note-btn',
            note.editable ? 'is-editable' : '',
            note.id === selectedRvId ? 'is-selected' : ''
          ]
            .filter(Boolean)
            .join(' ');
          html += `<div class="rv-slot"><button type="button" class="${classes}" data-nvid="${note.id}" title="${
            note.editable ? 'Click to select or re-voice' : 'Context note'
          }">${coords.f}</button></div>`;
        } else {
          html += '<div class="rv-slot"></div>';
        }
      }
      html += '</div></div>';
    }

    revoiceTabBox.innerHTML = html;

    revoiceTabBox.querySelectorAll('.rv-note-btn').forEach((btn) => {
      btn.addEventListener('click', () => {
        const id = btn.dataset.nvid;
        const target = REVOICE_NOTES.find((n) => n.id === id);
        if (!target || !target.editable) return;
        if (selectedRvId === id) {
          target.activeVariant = target.activeVariant === 0 ? 1 : 0;
        } else {
          selectedRvId = id;
        }
        renderRevoiceEditor();
      });
    });

    // Update Inspector
    const activeNote = REVOICE_NOTES.find((n) => n.id === selectedRvId);
    if (activeNote && activeNote.editable) {
      const v = activeNote.variants[activeNote.activeVariant];
      const setTxt = (id, txt) => {
        const el = document.getElementById(id);
        if (el) el.textContent = txt;
      };
      setTxt('rvPitch', activeNote.pitch);
      setTxt('rvPosition', v.pos);
      setTxt('rvAlt', v.alt);
      setTxt('rvConfidence', v.conf);
      setTxt('rvSpan', v.span);
    }
  }

  if (swapVoicingBtn) {
    swapVoicingBtn.addEventListener('click', () => {
      const activeNote = REVOICE_NOTES.find((n) => n.id === selectedRvId);
      if (activeNote && activeNote.editable) {
        activeNote.activeVariant = activeNote.activeVariant === 0 ? 1 : 0;
        renderRevoiceEditor();
      }
    });
  }

  if (exportGpDemoBtn && exportToast) {
    let toastTimer = null;
    exportGpDemoBtn.addEventListener('click', () => {
      exportToast.textContent = '✓ Prepared choralim-take-04.gp (Guitar Pro 8 · 6-string)';
      clearTimeout(toastTimer);
      toastTimer = setTimeout(() => {
        exportToast.textContent = '';
      }, 3200);
    });
  }

  /* ------------------------------------------------------------------------
     8. PANEL 05 — Phase 2 Acoustic & Mic Readiness
     ------------------------------------------------------------------------ */
  const MIC_MODES = {
    condenser: {
      title: '12TH FRET CARDIOID CONDENSER',
      status: '● STUDIO READY',
      snr: '34.2 dB',
      fill: '82%',
      floor: '-64.8 dBFS',
      rt60: '0.32 s',
      transient: '96% Sharp'
    },
    stereo: {
      title: 'STEREO XY SMALL-DIAPHRAGM PAIR',
      status: '● BALANCED FIELD',
      snr: '31.6 dB',
      fill: '76%',
      floor: '-61.2 dBFS',
      rt60: '0.38 s',
      transient: '93% Natural'
    },
    blend: {
      title: 'PHASE-ALIGNED MIC + PIEZO BLEND',
      status: '● HIGH ISOLATION',
      snr: '41.8 dB',
      fill: '94%',
      floor: '-72.4 dBFS',
      rt60: '0.18 s',
      transient: '99% Locked'
    }
  };

  const micModeButtons = Array.from(document.querySelectorAll('.mic-mode-btn'));
  micModeButtons.forEach((btn) => {
    btn.addEventListener('click', () => {
      const mode = MIC_MODES[btn.dataset.mic];
      if (!mode) return;
      micModeButtons.forEach((b) => b.classList.toggle('is-active', b === btn));

      const setTxt = (id, val) => {
        const el = document.getElementById(id);
        if (el) el.textContent = val;
      };
      setTxt('micSetupTitle', mode.title);
      setTxt('micReadyStatus', mode.status);
      setTxt('micSnrVal', mode.snr);
      setTxt('micFloor', mode.floor);
      setTxt('micRt60', mode.rt60);
      setTxt('micTransient', mode.transient);

      const fillEl = document.getElementById('micSnrFill');
      if (fillEl) fillEl.style.width = mode.fill;
    });
  });

  /* ------------------------------------------------------------------------
     Initialize All Interactive Panels on Load
     ------------------------------------------------------------------------ */
  selectCalibrationString('E2');
  applyAmpPreset('clean');
  renderWaveformSvg();
  renderTranscribeStep(0);
  renderRevoiceEditor();
  activateTab('01');
})();
