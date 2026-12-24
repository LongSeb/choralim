(() => {
  'use strict';

  const byId = id => document.getElementById(id);
  const root = document.documentElement;
  const theme = byId('themeSelect');
  try {
    const saved = localStorage.getItem('choralim.theme');
    if (saved === 'royal-purple' || saved === 'obsidian-amber') root.dataset.theme = saved;
  } catch { /* Keep the default theme if storage is unavailable. */ }
  theme.value = root.dataset.theme;
  theme.addEventListener('change', () => {
    root.dataset.theme = theme.value;
    try { localStorage.setItem('choralim.theme', theme.value); } catch { /* Session only. */ }
  });

  // All three figures and their full-size links work without scripting.
  const switches = document.querySelectorAll('.switches [aria-controls]');
  const viewer = document.querySelector('.studio dialog');
  function showStudioView(selected) {
    for (const button of switches) {
      const active = selected === button;
      button.setAttribute('aria-pressed', active);
      byId(button.getAttribute('aria-controls')).hidden = !active;
    }
  }
  for (const button of switches) {
    button.addEventListener('click', () => showStudioView(button));
  }
  showStudioView(switches[0]);
  root.classList.add('interactive');

  const currentView = () => document.querySelector('.studio figure:not([hidden]) .screen');
  byId('expand').addEventListener('click', () => currentView().click());
  if (viewer.showModal) {
    for (const link of document.querySelectorAll('.screen')) {
      link.addEventListener('click', event => {
        if (event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) return;
        event.preventDefault();
        const viewport = viewer.querySelector('div');
        viewport.replaceChildren(link.querySelector('img').cloneNode());
        viewer.showModal();
        viewport.scrollTo(0, 0);
      });
    }
    viewer.addEventListener('click', event => {
      if (event.target === viewer) viewer.close();
    });
  }

  // Choralim CLI output for the included mic excerpt with standard.onnx.
  // Each tuple is the detected attack in seconds, string (high E = 1), fret.
  const take = [
    [0.208, 4, 7], [0.448, 3, 7], [0.704, 2, 5], [1.120, 1, 5], [1.504, 2, 5],
    [2.560, 3, 7], [2.768, 2, 6], [2.976, 2, 7], [3.216, 3, 7]
  ];
  const labels = ['e', 'B', 'G', 'D', 'A', 'E'];
  const duration = 3.77;
  const edit = 7;
  const recording = byId('recording');
  const transport = byId('playPhraseBtn');
  const staff = byId('staff');
  const position = byId('position');
  const seek = byId('seek');
  const timeline = document.querySelector('.timeline');
  const choices = document.querySelectorAll('[data-string]');
  const notes = [];
  let activeNote = -1;

  // Absolute peaks of 140 equal-length slices of guitarset-phrase.wav.
  const peaks = [
    0,0,0,0,0,2,2,69,63,46,43,25,4,4,3,7,43,42,36,35,31,29,27,23,6,7,76,69,58,58,54,25,9,6,5,
    4,3,3,3,2,17,100,87,54,42,39,35,12,7,7,6,5,5,4,3,49,49,42,39,41,41,37,29,32,32,26,24,25,26,25,
    19,20,21,19,18,17,15,14,13,14,14,13,12,12,13,12,11,13,13,11,9,9,9,8,3,18,15,6,3,2,6,8,88,87,66,
    55,55,47,44,47,36,18,19,18,17,7,3,2,3,42,32,27,26,24,24,22,21,20,19,18,17,15,15,14,13,14,12,11,7,3
  ];
  const waveform = document.createElementNS('http://www.w3.org/2000/svg', 'path');
  waveform.setAttribute('d', peaks.map((value, i) => {
    const height = Math.max(1, Math.round(0.39 * value));
    return 'M' + (i * 4 + 2) + ' ' + (40 - height) + 'v' + (height * 2);
  }).join(''));
  byId('peaks').append(waveform);

  function renderTab() {
    staff.replaceChildren();
    labels.forEach((name, i) => {
      const course = document.createElement('div');
      course.className = 'course';
      const label = document.createElement('span');
      label.textContent = name;
      course.append(label);
      take.forEach(([time, string, fret], index) => {
        if (i + 1 !== string) return;
        const note = document.createElement('b');
        note.textContent = fret;
        note.style.left = (time * 100 / duration) + '%';
        if (index === edit) note.classList.add('selected');
        if (index === activeNote) note.classList.add('sounding');
        notes[index] = note;
        course.append(note);
      });
      staff.append(course);
    });
    staff.setAttribute('aria-label', 'E standard. ' + take.map(([, string, fret]) =>
      'String ' + string + ', fret ' + fret).join('. '));
    choices.forEach(button => button.setAttribute('aria-pressed', Number(button.dataset.string) === take[edit][1]));
  }
  renderTab();
  choices.forEach(button => button.addEventListener('click', () => {
    const original = button.dataset.string === '2';
    take[edit] = original ? [2.976, 2, 7] : [2.976, 3, 11];
    renderTab();
    position.textContent = original ? 'Original · F♯4 on B' : 'Alternate · F♯4 on G';
  }));
  document.querySelector('.options').addEventListener('keydown', event => {
    if (!event.altKey || !['ArrowUp', 'ArrowDown'].includes(event.key)) return;
    event.preventDefault();
    const button = choices[event.key === 'ArrowUp' ? 0 : 1];
    button.focus();
    button.click();
  });

  function updatePlayhead() {
    const t = recording.currentTime;
    seek.value = t;
    timeline.style.setProperty('--playhead', (t / duration * 100) + '%');
    seek.setAttribute('aria-valuetext', t.toFixed(2) + ' seconds');
    byId('time').textContent = t.toFixed(2) + ' / 3.77 s';
    let index = -1;
    if (!recording.ended) take.forEach(([time], i) => { if (time <= t) index = i; });
    if (index === activeNote) return;
    notes[activeNote]?.classList.remove('sounding');
    activeNote = index;
    notes[index]?.classList.add('sounding');
  }

  let timer;
  function transportState() {
    const running = !recording.paused && !recording.ended;
    transport.classList.toggle('playing', running);
    transport.setAttribute('aria-label', running ? 'Pause recording' : 'Play recording');
    clearInterval(timer);
    // Note onsets can be closer together than native timeupdate events.
    if (running) timer = setInterval(updatePlayhead, 32);
    updatePlayhead();
  }
  for (const event of ['playing', 'pause', 'ended', 'seeked']) recording.addEventListener(event, transportState);
  seek.addEventListener('input', () => {
    recording.currentTime = Number(seek.value);
    updatePlayhead();
  });
  byId('rate').addEventListener('change', event => {
    recording.playbackRate = Number(event.target.value);
  });
  transport.addEventListener('click', async () => {
    if (!recording.paused) return recording.pause();
    try {
      stopTone();
      if (recording.ended || recording.currentTime >= duration) recording.currentTime = 0;
      await recording.play();
    } catch {
      position.textContent = 'Audio unavailable. You can still edit and save the tab.';
      transportState();
    }
  });
  byId('saveTab').addEventListener('click', () => {
    const lines = labels.map((label, i) => label + '|' + take.map(([, string, fret]) =>
      string === i + 1 ? '--' + String(fret).padEnd(3, '-') : '-----').join('') + '|');
    const contents = ['A short line in D / E standard', 'Note order only. Listen to the recording for timing.', '',
      ...lines, '', 'Choralim transcription of GuitarSet 05_Jazz1-130-D_solo_mic, 0.44-4.21s.',
      'Qingyang Xi, Rachel M. Bittner, Johan Pauwels, Xuzhou Ye and Juan P. Bello.',
      'https://zenodo.org/records/3371780 / CC BY 4.0 https://creativecommons.org/licenses/by/4.0/'].join('\n');
    const file = new Blob([contents], {type:'text/plain;charset=utf-8'});
    const link = document.createElement('a');
    link.href = URL.createObjectURL(file);
    link.download = 'choralim-line-in-d.txt';
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  });

  const tuning = byId('tuning');
  const strings = byId('strings');
  const pitch = byId('pitch');
  let audio;
  let gain;
  function stopTone() {
    if (!gain) return;
    gain.gain.cancelScheduledValues(audio.currentTime);
    gain.gain.setTargetAtTime(0, audio.currentTime, 0.008);
    gain = null;
  }
  async function reference(button, midi) {
    recording.pause();
    stopTone();
    const hz = 440 * 2 ** ((midi - 69) / 12);
    for (const item of strings.children) item.setAttribute('aria-pressed', item === button);
    pitch.textContent = button.getAttribute('aria-label') + ' · ' + hz.toFixed(2) + ' Hz';
    try {
      audio ??= new AudioContext();
      if (audio.state === 'suspended') await audio.resume();
      if (!button.isConnected || button.getAttribute('aria-pressed') !== 'true' || !recording.paused) return;
      stopTone();
      const start = audio.currentTime;
      const tone = audio.createOscillator();
      tone.type = 'triangle';
      tone.frequency.value = hz;
      gain = audio.createGain();
      gain.gain.setValueAtTime(0, start);
      gain.gain.linearRampToValueAtTime(0.14, start + 0.01);
      gain.gain.exponentialRampToValueAtTime(0.0001, start + 2.6);
      tone.connect(gain).connect(audio.destination);
      tone.start(start);
      tone.stop(start + 2.62);
    } catch {
      pitch.textContent = 'Audio unavailable · ' + hz.toFixed(2) + ' Hz';
    }
  }
  function showTuning() {
    stopTone();
    const names = ['C','D♭','D','E♭','E','F','G♭','G','A♭','A','B♭','B'];
    const values = tuning.value.split(' ').map(Number);
    strings.replaceChildren();
    pitch.textContent = 'Low to high · A4 = 440 Hz';
    values.forEach((midi, i) => {
      const string = values.length - i;
      const note = names[midi % 12] + (Math.floor(midi / 12) - 1);
      const button = document.createElement('button');
      button.type = 'button';
      button.setAttribute('aria-pressed', 'false');
      button.setAttribute('aria-label', 'String ' + string + ' ' + note);
      button.style.setProperty('--gauge', (0.65 + string * 0.39) + 'px');
      const label = document.createElement('b');
      label.textContent = note;
      button.append(String(string) + ' ', label);
      button.addEventListener('click', () => reference(button, midi));
      strings.append(button);
    });
  }
  tuning.addEventListener('change', showTuning);
  showTuning();
})();
