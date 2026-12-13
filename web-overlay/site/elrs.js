// ELRS 2.4 GHz monitor: the page side of elrs/elrs_monitor.h. app.js owns the worker and the adapter; this file
// asks it for the ELRS mode (window.fpv) and draws what the monitor reports 10 times a second ('elrs-status'):
// the band's spectrum and waterfall, and the link the detector found (elrs/elrs_detect.h).
const $ = (id) => document.getElementById(id);
const fpv = () => window.fpv;
const LO = 2398, HI = 2486; // the detector's display span (MHz)
const WIFI = [[1, 2412], [6, 2437], [11, 2462]]; // the usual Wi-Fi channels, ~20 MHz wide
let active = false, st = null, mode = 'watch';

// ---------------------------------------------------------------- enter / leave
window.addEventListener('elrs-enter', async () => {
  fpv().enterElrs();
  active = true;
  st = null;
  $('elrs').hidden = false;
  resize();
  renderLink();
  hint('Starting the 2.4 GHz monitor…');
  const r = await fpv().cmd('elrs_open');
  if (!r.ok) {
    leave();
    return fpv().fail(`Could not start the ELRS monitor: ${r.text}`);
  }
  setMode('watch');
  fpv().cmd($('elrs-auto').checked ? 'elrs_gain auto' : `elrs_gain ${$('elrs-gain').value}`);
});
function leave() {
  active = false;
  $('elrs').hidden = true;
}
window.addEventListener('elrs-left', leave);
$('elrs-back').onclick = async () => {
  leave();
  await fpv().backToVideo();
};

// ---------------------------------------------------------------- controls
function setMode(m) {
  mode = m;
  for (const b of $('elrs-mode').querySelectorAll('button')) b.classList.toggle('on', b.dataset.mode === m);
  $('elrs-win-ctl').style.opacity = m === 'watch' ? 1 : 0.4;
  fpv().cmd(m === 'watch' ? `elrs_watch ${$('elrs-win').value}` : 'elrs_sweep');
}
$('elrs-mode').addEventListener('click', (e) => e.target.dataset.mode && setMode(e.target.dataset.mode));
$('elrs-win').oninput = () => ($('elrs-win-v').textContent = $('elrs-win').value);
$('elrs-win').onchange = () => setMode('watch');
$('elrs-gain').oninput = () => ($('elrs-gain-v').textContent = $('elrs-gain').value);
$('elrs-gain').onchange = () => {
  $('elrs-auto').checked = false; // a gain set by hand turns automatic gain off
  fpv().cmd(`elrs_gain ${$('elrs-gain').value}`);
};
$('elrs-auto').onchange = () =>
  fpv().cmd($('elrs-auto').checked ? 'elrs_gain auto' : `elrs_gain ${$('elrs-gain').value}`);
$('elrs-capture').onclick = () => {
  if (mode !== 'watch') setMode('watch');
  $('elrs-capture').disabled = true;
  $('elrs-capture').textContent = 'Capturing…';
  fpv().cmd('elrs_capture 0.5');
};
// a capture: 16-bit I/Q (fpvDROID's .cs16: int16 I,Q, the 12-bit ADC << 4) and a .json beside it
window.addEventListener('elrs-capture', ({ detail: m }) => {
  const stamp = new Date().toISOString().replace(/[:.]/g, '-').slice(0, 19);
  const name = `elrs_${(m.centre / 1e6).toFixed(0)}MHz_${(m.fs / 1e6).toFixed(0)}Msps_${stamp}`;
  download(new Blob([m.buf], { type: 'application/octet-stream' }), `${name}.cs16`);
  const meta = { format: 'cs16 (int16 I,Q interleaved; 12-bit ADC << 4)', fs: m.fs, centre_hz: m.centre,
    gain_db: m.gain, samples: m.buf.byteLength / 4, link: st?.det?.link ?? null, captured: new Date().toISOString() };
  download(new Blob([JSON.stringify(meta, null, 2)], { type: 'application/json' }), `${name}.json`);
  $('elrs-capture').disabled = false;
  $('elrs-capture').textContent = 'Capture 0.5 s';
});
function download(blob, name) {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 5000);
}

// ---------------------------------------------------------------- status
window.addEventListener('elrs-status', ({ detail }) => {
  if (!active) return;
  st = detail;
  if (st.gain_max && +$('elrs-gain').max !== Math.floor(st.gain_max)) $('elrs-gain').max = Math.floor(st.gain_max);
  if (st.auto_gain && document.activeElement !== $('elrs-gain')) {
    // automatic gain: the slider follows what it chose
    $('elrs-gain').value = Math.round(st.gain_db);
    $('elrs-gain-v').textContent = Math.round(st.gain_db);
  }
  if (st.rx_state === 'lost' || st.rx_state === 'error') {
    leave();
    fpv().cmd('elrs_close');
    return fpv().fail(st.rx_state === 'lost' ? 'The adapter was unplugged. Plug it back in and click Connect.'
      : `The adapter stopped: ${st.rx_error}. Click Connect to start again.`);
  }
  for (const row of st.det.rows) pushRow(row);
  drawSpectrum();
  renderLink();
  renderStat();
});

// ---------------------------------------------------------------- drawing
const spec = $('elrs-spec'), wf = $('elrs-wf');
const sctx = spec.getContext('2d'), wctx = wf.getContext('2d');
let dpr = 1;
function resize() {
  dpr = window.devicePixelRatio || 1;
  for (const c of [spec, wf]) {
    const r = c.getBoundingClientRect();
    const w = Math.max(100, Math.round(r.width * dpr)), h = Math.max(60, Math.round(r.height * dpr));
    if (c.width !== w || c.height !== h) {
      c.width = w;
      c.height = h;
    }
  }
  wctx.fillStyle = '#0b0c0e';
  wctx.fillRect(0, 0, wf.width, wf.height);
  drawSpectrum();
}
window.addEventListener('resize', () => active && resize());
const PAD_L = 34, PAD_B = 18; // css px for the axes
const xOf = (mhz, w) => PAD_L * dpr + ((mhz - LO) / (HI - LO)) * (w - PAD_L * dpr);

// dB over the noise floor -> colour (dark blue, cyan, yellow, red)
const PALETTE = Array.from({ length: 51 }, (_, i) => {
  const t = Math.min(1, Math.max(0, (i - 3) / 35));
  const stops = [[11, 12, 14], [20, 50, 120], [30, 160, 200], [250, 220, 80], [240, 80, 60]];
  const p = t * (stops.length - 1), k = Math.min(stops.length - 2, Math.floor(p)), f = p - k;
  return stops[k].map((v, j) => Math.round(v + (stops[k + 1][j] - v) * f));
});

function pushRow(row) {
  const w = wf.width, h = wf.height, rh = Math.max(1, Math.round(2 * dpr));
  wctx.drawImage(wf, 0, 0, w, h - rh, 0, rh, w, h - rh); // scroll down
  wctx.fillStyle = '#0b0c0e';
  wctx.fillRect(0, 0, w, rh);
  const bin = st.det.bin_mhz;
  for (let i = 0; i < row.length; i++) {
    const v = row[i];
    if (v < 0) continue;
    const x0 = xOf(LO + i * bin, w), x1 = xOf(LO + (i + 1) * bin, w);
    const c = PALETTE[Math.min(50, v)];
    wctx.fillStyle = `rgb(${c[0]},${c[1]},${c[2]})`;
    wctx.fillRect(Math.floor(x0), 0, Math.ceil(x1 - x0), rh);
  }
}

function drawSpectrum() {
  const w = spec.width, h = spec.height, c = sctx;
  c.fillStyle = '#0b0c0e';
  c.fillRect(0, 0, w, h);
  const top = 6 * dpr, bot = h - PAD_B * dpr, yOf = (db) => bot - (Math.min(50, Math.max(0, db)) / 50) * (bot - top);
  c.font = `${10 * dpr}px system-ui, sans-serif`;
  // grid: every 10 dB, every 10 MHz
  c.strokeStyle = 'rgba(255,255,255,0.07)';
  c.fillStyle = '#9aa0a6';
  c.lineWidth = 1;
  for (let db = 0; db <= 50; db += 10) {
    const y = Math.round(yOf(db)) + 0.5;
    c.beginPath();
    c.moveTo(PAD_L * dpr, y);
    c.lineTo(w, y);
    c.stroke();
    c.fillText(`${db}`, 6 * dpr, y + 3 * dpr);
  }
  for (let f = 2400; f <= 2480; f += 10) {
    const x = Math.round(xOf(f, w)) + 0.5;
    c.beginPath();
    c.moveTo(x, top);
    c.lineTo(x, bot);
    c.stroke();
    c.fillText(`${f}`, x - 12 * dpr, h - 5 * dpr);
  }
  // Wi-Fi channels 1, 6, 11
  c.fillStyle = 'rgba(253,214,99,0.06)';
  for (const [ch, f] of WIFI) {
    c.fillRect(xOf(f - 10, w), top, xOf(f + 10, w) - xOf(f - 10, w), bot - top);
    c.fillStyle = 'rgba(253,214,99,0.45)';
    c.fillText(`Wi-Fi ${ch}`, xOf(f, w) - 18 * dpr, top + 10 * dpr);
    c.fillStyle = 'rgba(253,214,99,0.06)';
  }
  if (!st) return;
  const d = st.det;
  // the window being watched
  if (mode === 'watch' && d.fs_msps) {
    const half = d.fs_msps >= 39 ? 17 : 0.46 * d.fs_msps;
    c.fillStyle = 'rgba(138,180,248,0.08)';
    c.fillRect(xOf(d.centre_mhz - half, w), top, xOf(d.centre_mhz + half, w) - xOf(d.centre_mhz - half, w), bot - top);
  }
  const trace = (arr, stroke, fill) => {
    c.beginPath();
    let pen = false;
    for (let i = 0; i < arr.length; i++) {
      if (arr[i] < 0) {
        pen = false;
        continue;
      }
      const x = xOf(LO + (i + 0.5) * d.bin_mhz, w), y = yOf(arr[i]);
      pen ? c.lineTo(x, y) : c.moveTo(x, y);
      pen = true;
    }
    c.strokeStyle = stroke;
    c.lineWidth = dpr;
    c.stroke();
    if (fill) {
      // a bar per bin for the mean
      c.fillStyle = fill;
      for (let i = 0; i < arr.length; i++) {
        if (arr[i] < 0) continue;
        const x0 = xOf(LO + i * d.bin_mhz, w), x1 = xOf(LO + (i + 1) * d.bin_mhz, w);
        c.fillRect(x0, yOf(arr[i]), Math.max(1, x1 - x0), bot - yOf(arr[i]));
      }
    }
  };
  trace(d.avg, 'rgba(138,180,248,0.9)', 'rgba(138,180,248,0.18)');
  trace(d.peak, 'rgba(232,234,237,0.35)');
  // the latest packets: a tick each at the top, green for LoRa chirps
  for (const b of d.recent) {
    c.fillStyle = b.chirp ? 'rgba(129,201,149,0.9)' : 'rgba(154,160,166,0.6)';
    const x0 = xOf(b.f - b.bw / 2, w), x1 = xOf(b.f + b.bw / 2, w);
    c.fillRect(x0, top, Math.max(2, x1 - x0), 3 * dpr);
  }
  c.fillStyle = '#9aa0a6';
  c.fillText('dB over noise', PAD_L * dpr + 4 * dpr, bot - 4 * dpr);
}

// ---------------------------------------------------------------- the link card, the hint, the numbers
function renderLink() {
  const el = $('elrs-link');
  const L = st?.det?.link;
  if (!st) {
    el.innerHTML = '<h2><span class="pulse"></span>Starting…</h2>';
    return;
  }
  if (!L?.found) {
    el.innerHTML = '<div><h2><span class="pulse"></span>Listening</h2><div class="sub">No ELRS link yet</div></div>' +
      `<dl><dt>Narrowband bursts</dt><dd>${st.det.bursts_total - st.det.wide_total}</dd>` +
      `<dt>Wide (Wi-Fi)</dt><dd>${st.det.wide_total}</dd></dl>`;
    hint(mode === 'sweep'
      ? 'Sweeping the band four windows at a time. Use Watch to find a link: the detector needs a few seconds of one window.'
      : 'Turn on your ELRS transmitter (and the receiver, for telemetry). ELRS hops across 2400–2480 MHz; a window ' +
        'hears roughly a quarter of its packets, enough to recognise it in 2–6 s.');
    return;
  }
  const share = L.rate_hz ? Math.min(100, (100 * L.seen_per_s) / L.rate_hz) : 0;
  const mod = L.chirp ? `LoRa SF${L.sf} · ${Math.round(L.bw_mhz * 1000)} kHz` : `FLRC · ~${L.bw_mhz.toFixed(1)} MHz`;
  const second = L.other_share > 0
    ? `<dt>Second transmitter</dt><dd>+${L.other_db.toFixed(0)} dB · ${(100 * L.other_share).toFixed(0)} %</dd>` : '';
  const held = L.age_s > 0.5; // not found in the latest analysis: the last one, kept for a few seconds
  el.innerHTML = `<div class="${held ? '' : 'found'}"><h2>ELRS link</h2></div>` +
    (held ? `<div class="small dim">last heard ${L.age_s.toFixed(0)} s ago</div>` : '') +
    `<div class="sub">${L.mode}</div><dl>` +
    `<dt>Packet rate</dt><dd>${L.rate_hz.toFixed(L.rate_hz < 200 ? 1 : 0)} Hz <span class="dim">(${L.period_ms.toFixed(2)} ms)</span></dd>` +
    `<dt>Modulation</dt><dd>${mod}</dd>` +
    `<dt>Airtime</dt><dd>${L.dur_ms.toFixed(2)} ms</dd>` +
    `<dt>Heard</dt><dd>${L.seen_per_s.toFixed(0)} /s <span class="dim">(${share.toFixed(0)} %)</span></dd>` +
    `<dt>Channels heard</dt><dd>${L.channels} <span class="dim">· ~${L.spacing_mhz.toFixed(1)} MHz apart</span></dd>` +
    `<dt>Signal</dt><dd>+${L.main_db.toFixed(0)} dB over noise</dd>${second}</dl>` +
    `<div class="conf"><div style="width:${Math.round(100 * L.confidence)}%"></div></div>` +
    `<div class="small dim">Confidence ${(100 * L.confidence).toFixed(0)} % · timing ${(100 * L.coherence).toFixed(0)} %</div>`;
  hint((L.other_share > 0
    ? 'Two power levels: the stronger is usually the handset, the weaker the receiver’s telemetry (or the other way ' +
      'round if the adapter is nearer the model). '
    : '') + 'Signal is relative to the adapter’s noise floor (the chip has no calibrated power reading). ' +
    'Packet contents are not decoded yet: use Capture to save raw I/Q for offline decoding.');
}
function hint(t) {
  $('elrs-hint').textContent = t;
}
function renderStat() {
  const d = st.det;
  const lines = [
    `${st.chip || 'adapter'} · USB ${st.usb3 ? '3' : '2'} · ${st.msps} MS/s · ${st.mode}`,
    st.mode === 'watch' ? `window ${(d.centre_mhz - 9.2).toFixed(0)}–${(d.centre_mhz + 9.2).toFixed(0)} MHz` : 'band 2402–2482 MHz',
    `gain ${st.gain_db.toFixed(0)} dB${st.auto_gain ? ' (auto)' : ''} · noise floor ${d.floor_db.toFixed(1)} dB (ADC)`,
    `DSP ${(100 * st.load).toFixed(0)} % · banks ${st.banks} · dropped ${st.dropped} · restarts ${st.restarts}`,
  ];
  $('elrs-stat').innerHTML = (d.clip
    ? `<span class="warn">${st.auto_gain ? 'Overload: lowering the gain' : 'Overload: lower the gain, or turn on Auto'}</span>\n`
    : '') +
    lines.map((l) => l.replace(/</g, '&lt;')).join('\n');
}
