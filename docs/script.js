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

  const names = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'Gb', 'G', 'Ab', 'A', 'Bb', 'B'];
  const frequency = midi => 440 * 2 ** ((midi - 69) / 12);
  const noteName = midi => names[midi % 12] + (Math.floor(midi / 12) - 1);

  // Reference pitches only. The browser prototype has the plucked-string synth.
  let audio;
  let phrase;
  function pluck(midi, string, delay = 0, output) {
    audio ??= new AudioContext();
    if (audio.state === 'suspended') audio.resume();
    const start = audio.currentTime + delay;
    const tone = audio.createOscillator();
    const gain = audio.createGain();
    tone.type = 'triangle';
    const filter = audio.createBiquadFilter();
    filter.type = 'lowpass';
    filter.frequency.value = 4200 / string;
    tone.frequency.value = frequency(midi);
    gain.gain.setValueAtTime(0, start);
    gain.gain.linearRampToValueAtTime(0.16, start + 0.007);
    gain.gain.exponentialRampToValueAtTime(0.0001, start + 1.4);
    tone.connect(filter).connect(gain).connect(output || audio.destination);
    tone.start(start);
    tone.stop(start + 1.42);
  }

  // The first eight eighth notes from Take 01 in the prototype.
  const open = [64, 59, 55, 50, 45, 40];
  const bar = [[6, 0], [4, 6], [3, 4], [3, 6], [2, 5], [3, 6], [3, 4], [4, 6]];
  const staff = document.getElementById('staff');
  const position = document.getElementById('position');
  const choices = document.querySelectorAll('[data-string]');
  function showBar(string) {
    const fret = 64 - open[string - 1];
    bar[4] = [string, fret];
    staff.replaceChildren();
    open.forEach((midi, row) => {
      const course = document.createElement('div');
      course.className = 'course';
      const label = document.createElement('span');
      label.textContent = row ? names[midi % 12] : 'e';
      course.append(label);
      bar.forEach(([s, f], beat) => {
        if (s !== row + 1) return;
        const note = document.createElement('span');
        note.textContent = f;
        note.style.gridColumn = beat + 2;
        if (beat === 4) note.className = 'voicing';
        course.append(note);
      });
      staff.append(course);
    });
    staff.setAttribute('aria-label', 'Eighth notes. ' + bar.map(([s, f]) => 'String ' + s + ', fret ' + f).join('. '));
    choices.forEach(button => button.setAttribute('aria-pressed', Number(button.dataset.string) === string));
    position.textContent = 'E4 · String ' + string + (fret ? ' · Fret ' + fret : ' · Open') + ' · Synth tone';
  }
  choices.forEach(button => button.addEventListener('click', () => {
    const string = Number(button.dataset.string);
    phrase?.disconnect();
    showBar(string);
    pluck(64, string);
  }));
  showBar(2);

  document.getElementById('playPhraseBtn').addEventListener('click', () => {
    audio ??= new AudioContext();
    phrase?.disconnect();
    phrase = audio.createGain();
    phrase.connect(audio.destination);
    bar.forEach(([s, f], i) => pluck(open[s - 1] + f, s, i * 30 / 88, phrase));
  });

  const tuning = document.getElementById('tuning');
  const strings = document.getElementById('strings');
  const pitch = document.getElementById('pitch');
  function showTuning() {
    const notes = tuning.value.split(' ').map(Number);
    strings.replaceChildren();
    pitch.textContent = 'Choose a string to hear its pitch.';
    notes.forEach((midi, index) => {
      const number = notes.length - index;
      const button = document.createElement('button');
      button.type = 'button';
      button.setAttribute('aria-pressed', 'false');
      button.setAttribute('aria-label', 'String ' + number + ', ' + noteName(midi));
      const label = document.createElement('b');
      label.textContent = noteName(midi);
      button.append(String(number), label);
      button.addEventListener('click', () => {
        for (const item of strings.children) item.setAttribute('aria-pressed', item === button);
        pitch.textContent = 'String ' + number + ' · ' + noteName(midi) + ' · ' + frequency(midi).toFixed(2) + ' Hz';
        pluck(midi, number);
      });
      strings.append(button);
    });
  }
  tuning.addEventListener('change', showTuning);
  showTuning();
})();
