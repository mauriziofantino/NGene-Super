/* Offline double-precision reference and end-to-end replay comparison.
 * Run with NGENE_EXECUTABLE pointing to a native web-enabled binary. */
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const net = require('node:net');
const {spawn} = require('node:child_process');

const tau = 2 * Math.PI;
const syntheticRate = 2097152;
const period = 1048576;
const dcStep = period / 2;
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

function fir(factor) {
  const radius = 12 * factor;
  const cutoff = 0.45 / factor;
  const coefficients = Float64Array.from({length: 2 * radius + 1}, (_, index) => {
    const time = index - radius;
    const window = 0.42 + 0.5 * Math.cos(Math.PI * time / radius) +
      0.08 * Math.cos(tau * time / radius);
    return window * (time ? Math.sin(tau * cutoff * time) / (Math.PI * time) : 2 * cutoff);
  });
  const sum = coefficients.reduce((a, b) => a + b);
  return coefficients.map(value => value / sum);
}

function gain(taps, normalizedFrequency) {
  const center = (taps.length - 1) / 2;
  return Math.abs(taps.reduce((sum, tap, index) =>
    sum + tap * Math.cos(tau * normalizedFrequency * (index - center)), 0));
}

function fft(real, imag) {
  for (let i = 1, reverse = 0; i < real.length; i++) {
    let bit = real.length >> 1;
    while (reverse & bit) { reverse ^= bit; bit >>= 1; }
    reverse ^= bit;
    if (i < reverse) {
      [real[i], real[reverse]] = [real[reverse], real[i]];
      [imag[i], imag[reverse]] = [imag[reverse], imag[i]];
    }
  }
  for (let span = 2; span <= real.length; span *= 2) {
    for (let k = 0; k < span / 2; k++) {
      const cos = Math.cos(-tau * k / span), sin = Math.sin(-tau * k / span);
      for (let left = k; left < real.length; left += span) {
        const right = left + span / 2;
        const re = real[right] * cos - imag[right] * sin;
        const im = real[right] * sin + imag[right] * cos;
        real[right] = real[left] - re; imag[right] = imag[left] - im;
        real[left] += re; imag[left] += im;
      }
    }
  }
}

function reference(samples, frame, factor, center, conventional = false) {
  const rate = frame.sample_rate_hz;
  const n = frame.fft_size * (conventional ? factor : 1);
  const first = Number(BigInt(frame.first_sample) % BigInt(period));
  const taps = factor === 1 || conventional ? [1] : fir(factor);
  const start = conventional && factor > 1 ? (fir(factor).length - 1) / 2 : 0;
  const step = conventional ? 1 : factor;
  const count = (n - 1) * step + taps.length + start;
  const i = new Float64Array(count), q = new Float64Array(count);
  for (let k = 0; k < count; k++) {
    const index = 2 * ((first + k) % period);
    const re = samples.readInt8(index) - frame.spectrum_removed_dc_i;
    const im = samples.readInt8(index + 1) - frame.spectrum_removed_dc_q;
    const phase = -tau * center * k / rate;
    i[k] = re * Math.cos(phase) - im * Math.sin(phase);
    q[k] = im * Math.cos(phase) + re * Math.sin(phase);
  }
  const re = new Float64Array(n), im = new Float64Array(n);
  let windowSum = 0;
  for (let k = 0; k < n; k++) {
    const hann = 0.5 - 0.5 * Math.cos(tau * k / n);
    const window = conventional ? hann : Math.round(32768 * hann) / 32768;
    windowSum += window;
    for (let j = 0; j < taps.length; j++) {
      re[k] += taps[j] * i[start + k * step + j];
      im[k] += taps[j] * q[start + k * step + j];
    }
    re[k] *= window;
    im[k] *= window;
  }
  fft(re, im);
  return Float64Array.from(re, (_, k) => {
    const bin = (k + n / 2) % n;
    return Math.max(-200, 20 * Math.log10(Math.hypot(re[bin], im[bin]) / (128 * windowSum)));
  });
}

function samples(kind) {
  const rate = syntheticRate;
  const result = Buffer.alloc(2 * period);
  let state = 3498564;
  const noise = () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return (state / 4294967296 - 0.5) * 2;
  };
  for (let k = 0; k < period; k++) {
    let i = kind === 'dc' ? 23 : 0, q = kind === 'dc' ? -13 : 0;
    if (kind === 'dc_step') { i = k < dcStep ? 23 : 29; q = -13; }
    if (kind === 'white') { i = 30 * noise(); q = 30 * noise(); }
    if (kind === 'close_equal') {
      for (const frequency of [65536, 65728]) {
        const phase = tau * frequency * k / rate;
        i += 28 * Math.cos(phase); q += 28 * Math.sin(phase);
      }
    }
    if (kind === 'mixed') {
      i = 11 + 3 * noise();
      q = -7 + 3 * noise();
      for (const [frequency, amplitude] of [[65536, 36], [65632, 13], [-81920, 23],
        [128000, 9], [282752, 55], [44312, 4], [-16384, 1]]) {
        const phase = tau * frequency * k / rate;
        i += amplitude * Math.cos(phase); q += amplitude * Math.sin(phase);
      }
    }
    result.writeInt8(Math.round(Math.min(127, Math.max(-128, i))), 2 * k);
    result.writeInt8(Math.round(Math.min(127, Math.max(-128, q))), 2 * k + 1);
  }
  return result;
}

(async () => {
  for (const factor of [2, 4, 8, 16, 32]) {
    const taps = fir(factor);
    const response = Array.from({length: 501}, (_, k) => gain(taps, k / 1000));
    const passband = Array.from({length: 201}, (_, k) => gain(taps, 0.4 * k / (200 * factor)));
    const stopband = [gain(taps, 0.6 / factor), ...response.slice(Math.ceil(600 / factor))];
    const edgeDb = 20 * Math.log10(Math.min(...passband));
    const aliasDb = 20 * Math.log10(Math.max(...stopband));
    assert(edgeDb > -1 && aliasDb < -65, JSON.stringify({factor, edgeDb, aliasDb}));
    console.log(JSON.stringify({factor, edgeDb, aliasDb}));
  }
  const probe = net.createServer();
  await new Promise(resolve => probe.listen(0, '127.0.0.1', resolve));
  const {port} = probe.address();
  await new Promise(resolve => probe.close(resolve));
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'ngene-zoom-'));
  const child = spawn(path.resolve(process.env.NGENE_EXECUTABLE || 'build/ngene'),
    ['--web', '--port', String(port), '--output-dir', root], {stdio:'ignore'});
  const exited = new Promise((resolve, reject) => {
    child.once('error', reject);
    child.once('exit', resolve);
  });
  const base = 'http://127.0.0.1:' + port + '/api/v1/';
  let token;
  async function api(route, body) {
    const options = body === undefined ? undefined : {method:'POST',
      headers:{'X-NGene-Token':token, 'Content-Type':'application/json'}, body:JSON.stringify(body)};
    const response = await fetch(base + route, options);
    const value = await response.json();
    assert(response.ok, JSON.stringify(value));
    return value;
  }
  async function until(fn, label) {
    for (let attempt = 0; attempt < 160; attempt++) {
      const result = await fn();
      if (result) return result;
      await sleep(50);
    }
    throw Error('Timed out: ' + label);
  }
  async function command(route) {
    await api(route, {revision:(await api('status')).revision});
  }
  async function configure(frontend, n, factor, center) {
    const {revision} = await api('config');
    const ini = frontend + '\n[receiver]\nmode=capture\nrun_seconds=0\n[buffer]\nwindow_samples=2097\n' +
      '[dsp]\nspectrum_fft=float\n[analysis]\nspectrum_enabled=true\nfft_size=' + n +
      '\nwindow=hann\naverages=1\nupdate_hz=30\nzoom_factor=' + factor + '\nzoom_offset_hz=' + center;
    await api('config', {revision, ini});
  }
  try {
    token = await until(async () => {
      try { return (await api('bootstrap')).token; } catch { return null; }
    }, 'service ready');
    if (process.env.NGENE_TEST_SIGE_ABSENT) {
      assert((await api('bootstrap')).sige, 'SiGe must be compiled in');
      await configure('[frontend]\ntype=sige\nsample_rate_hz=8183800\ncenter_frequency_hz=1575381500\n' +
        'signal_frequency_hz=1575420000\n', 16384, 1, 0);
      await command('modules/monitoring/1');
      const status = await until(async () => {
        const s = await api('status');
        return s.state === 'error' && s;
      }, 'absent SiGe');
      assert.equal(status.received_samples, '0');
      assert.equal(status.analysis.sequence_id, '0');
      assert.deepEqual(status.analysis.dbfs, []);
      console.log(JSON.stringify({source:'absent SiGe', fft:16384, message:status.message}));
    }
    const realCapture = process.env.NGENE_SIGE_REPLAY;
    const realSamples = realCapture ? Buffer.alloc(2 * period) : null;
    if (realSamples) {
      const descriptor = fs.openSync(realCapture, 'r');
      try { assert.equal(fs.readSync(descriptor, realSamples, 0, realSamples.length, 0), realSamples.length); }
      finally { fs.closeSync(descriptor); }
    }
    for (const [kind, n, factor, center] of [
      ['zero',16384,1,0], ['zero',16384,4,0], ['dc',16384,1,0], ['dc',16384,4,0],
      ['dc_step',16384,1,0], ['dc_step',16384,4,0], ['dc_step',16384,4,65536],
      ['dc_step',4096,4,235520], ['dc_step',4096,4,471040],
      ['mixed',16384,1,0], ['mixed',16384,4,0], ['mixed',16384,4,65536],
      ['mixed',4096,4,235520], ['mixed',4096,4,471040], ['mixed',4096,8,-81920],
      ['mixed',4096,16,-81920], ['mixed',4096,32,65536], ['mixed',65536,4,65536],
      ['close_equal',1024,32,65536], ['white',4096,8,0],
      ...(realSamples ? [['sige_replay',16384,1,0], ['sige_replay',16384,4,0], ['sige_replay',16384,4,250000]] : [])
    ]) {
      const rate = kind === 'sige_replay' ? 8183800 : syntheticRate;
      const data = kind === 'sige_replay' ? realSamples : samples(kind);
      assert.equal(data.length, 2 * period);
      const capture = path.join(root, 'test.cs8');
      fs.writeFileSync(capture, data);
      await configure('[frontend]\ntype=file\nsample_rate_hz=' + rate +
        '\ncenter_frequency_hz=1575420000\n[replay]\nformat=CI8\nrealtime=true\nloop=true\npath=' +
        capture.replaceAll('\\', '/') + '\n', n, factor, center);
      await command('modules/monitoring/1');
      const {analysis: frame, known_dropped_samples, ring_high_water} = await until(async () => {
        const s = await api('status');
        if (s.state === 'error') throw Error(s.message);
        const first = Number(BigInt(s.analysis.first_sample) % BigInt(period));
        if (kind === 'dc_step' && (first < dcStep || first + s.analysis.observed_pairs > period)) return null;
        return s.analysis.dbfs.length && s;
      }, 'spectrum');
      await command('receiver/stop');
      await until(async () => (await api('status')).state === 'stopped', 'stop');
      assert.equal(frame.bin_hz, rate / factor / n);
      assert.equal(frame.observed_pairs, factor === 1 ? n : (n - 1) * factor + fir(factor).length);
      assert(frame.integrity_ok);
      if (kind === 'zero' || kind === 'dc') {
        assert(frame.dbfs.every(value => value === -200));
        assert.equal(frame.spectrum_removed_dc_i, kind === 'dc' ? 23 : 0);
        assert.equal(frame.spectrum_removed_dc_q, kind === 'dc' ? -13 : 0);
      }
      if (kind === 'dc_step') {
        assert.equal(frame.spectrum_removed_dc_i, 23);
        assert.equal(frame.spectrum_removed_dc_q, -13);
        const level = 20 * Math.log10(6 / 128);
        const response = factor === 1 ? 1 : gain(fir(factor), center / rate);
        if (factor === 1 || center < 100000) assert(Math.abs(frame.peak_dbfs - level) < 0.3);
        else if (center < 300000) assert(Math.abs(frame.peak_dbfs - level - 20 * Math.log10(response)) < 0.1);
        else assert(frame.peak_dbfs < level - 65);
      }
      const expected = reference(data, frame, factor, center);
      const binsPerGroup = n / frame.dbfs.length;
      const output = process.env.NGENE_ZOOM_EVIDENCE;
      let maxSignalErrorDb = 0, sumSquaredError = 0, compared = 0;
      let worst;
      const comparison = ['start_hz,end_hz,evo_dbfs,reference_dbfs'];
      for (const [index, actual] of frame.dbfs.entries()) {
        const wanted = Math.max(...expected.slice(index * binsPerGroup, (index + 1) * binsPerGroup));
        if (output) {
          const start = center + (index * binsPerGroup - n / 2) * frame.bin_hz;
          comparison.push([start, start + binsPerGroup * frame.bin_hz, actual, wanted].join(','));
        }
        if (wanted > -80) {
          const error = Math.abs(actual - wanted);
          if (error > maxSignalErrorDb) {
            maxSignalErrorDb = error;
            worst = {index, actual, wanted};
          }
          sumSquaredError += error * error;
          compared++;
        }
      }
      if (output) {
        fs.mkdirSync(output, {recursive:true});
        fs.writeFileSync(path.join(output, [kind,n,factor,center].join('_') + '.csv'), comparison.join('\n') + '\n');
      }
      assert(maxSignalErrorDb < 0.15, JSON.stringify({kind,n,factor,center,maxSignalErrorDb,worst,first:frame.first_sample}));
      if (kind === 'close_equal') {
        const central = n / 2;
        for (const index of [central, central + 3]) {
          assert(Math.abs(frame.dbfs[index] - 20 * Math.log10(28 / 128)) < 0.15);
          assert(frame.dbfs[index] > frame.dbfs[index - 1] + 4);
          assert(frame.dbfs[index] > frame.dbfs[index + 1] + 4);
        }
      }
      const peakIndex = expected.indexOf(Math.max(...expected));
      if (kind === 'mixed') {
        assert.equal(frame.peak_hz, center + (peakIndex - n / 2) * frame.bin_hz);
        const relative = (peakIndex - n / 2) * frame.bin_hz;
        const unfiltered = reference(data, frame, factor, center, true);
        if (Math.abs(relative) < 0.35 * rate / factor) {
          const longIndex = unfiltered.length / 2 + peakIndex - n / 2;
          assert(Math.abs(unfiltered[longIndex] - frame.peak_dbfs) < 0.2);
        }
      }
      console.log(JSON.stringify({kind,n,factor,center,peakHz:frame.peak_hz,peakDb:frame.peak_dbfs,
        maxSignalErrorDb, rmsDb:compared ? Math.sqrt(sumSquaredError / compared) : null,
        pairs:frame.observed_pairs, computeMs:frame.compute_ms, ageMs:frame.age_seconds * 1000,
        skipped:frame.skipped_bursts, known_dropped_samples, ring_high_water}));
    }
  } finally {
    if (token) await api('shutdown', {}).catch(() => {});
    await Promise.race([exited, sleep(2000)]);
    if (child.exitCode === null) child.kill();
    await exited;
    fs.rmSync(root, {recursive:true, force:true});
  }
})().catch(error => { console.error(error); process.exitCode = 1; });

