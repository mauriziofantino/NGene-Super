import {createReceiverWorkspace} from './workspace.js';
import {createReceiverConfiguration} from './receiver-config.js';
import {moduleParameters} from './module-parameters.js';
import {frequencyUnits, frequencyToHz, frequencyFromHz} from './frequency-units.js';
import {createWaterfallSurface, createWaterfallScroll, projectSurfacePoint, reliefPalette} from './waterfall-relief.js';

const selectedSession = 'receiver';
const sessionPrefix = () => '';
let deviceCaps = null;
let receiverWorkspace = null, activeWorkspaceView = 'journey';
/* NGene browser UI: presentation and commands only. No receiver/DSP implementation. */
const $ = id => document.getElementById(id);
let receiverConfiguration = null, moduleForm = null;
const fields = [
  ['Frontend', 'frontend.type', 'Source', 'select', ['file', 'hackrf', 'rtlsdr', 'bladerf', 'sige', 'pluto']],
  ['Frontend', 'frontend.serial', 'Device serial', 'text', null, '', 'Empty selects the only connected device of the selected type'],
  ['Frontend', 'frontend.sample_rate_hz', 'Sample rate', 'number', null, 'pairs/s'],
  ['Frontend', 'frontend.center_frequency_hz', 'SDR hardware tuning frequency', 'number', null, 'Hz'],
  ['Frontend', 'frontend.signal_frequency_hz', 'Signal centre frequency', 'number', null, 'Hz', '0 = follow hardware; digital IF = signal − hardware'],
  ['Frontend', 'hackrf.bandwidth_hz', 'Analogue filter', 'number', null, 'Hz', '0 = automatic supported filter'],
  ['HackRF', 'hackrf.lna_gain_db', 'LNA gain', 'select', [0,8,16,24,32,40], 'dB · step 8'],
  ['HackRF', 'hackrf.vga_gain_db', 'VGA gain', 'select', Array.from({length:32},(_,k)=>k*2), 'dB · step 2'],
  ['HackRF', 'hackrf.rf_amp', 'RF amplifier', 'select', ['false', 'true']],
  ['HackRF', 'hackrf.antenna_power', 'Antenna power', 'select', ['false', 'true']],
  ['RTL-SDR', 'rtlsdr.auto_gain', 'Automatic tuner gain', 'select', ['true','false']],
  ['RTL-SDR', 'rtlsdr.gain_tenths_db', 'Tuner gain', 'select', [], '0.1 dB', 'Query device limits to load supported tuner gains and any available IF gain controls'],
  ['RTL-SDR', 'rtlsdr.if_gain_db', 'E4000 IF gain', 'select', [-1,...Array.from({length:54},(_,k)=>k+3)], 'dB', '-1 = driver default; manual E4000 only. Earlier IF stages receive gain first.'],
  ['RTL-SDR', 'rtlsdr.ppm', 'Frequency correction', 'number', null, 'ppm'],
  ['RTL-SDR', 'rtlsdr.bias_tee', 'Bias tee', 'select', ['false','true']],
  ['RTL-SDR', 'rtlsdr.transfer_bytes', 'USB transfer size', 'number', null, 'bytes', '0 = default, 262144 bytes. Use multiples of 512.'],
  ['RTL-SDR', 'rtlsdr.transfer_count', 'Pending USB transfers', 'number', null, '', '0 = driver default'],
  ['bladeRF', 'bladerf.gain_db', 'RX gain', 'number', null, 'dB', 'Query device limits for frequency-dependent min, max and step'],
  ['bladeRF', 'bladerf.bias_tee', 'Bias tee', 'select', ['false','true']],
  ['bladeRF', 'bladerf.format', 'Sample precision', 'select', ['SC16_Q11','CI8'], '', 'SC16_Q11: 12-bit ADC in 16-bit I/Q; CI8: native 8-bit I/Q (requires device/FPGA support)'],
  ['File replay', 'replay.format', 'Native IQ format', 'select', ['CI8','CU8','SC16_Q11','CI16']],
  ['File replay', 'replay.spectrum_inverted', 'I/Q spectrum inverted', 'select', ['false','true'], '', 'On for native SiGe ADC I/Q; capture metadata preserves this convention.'],
  ['File replay', 'replay.path', 'Input file on receiver computer', 'text', null, '', 'Native I/Q (.cs8, .cu8, .sc16q11); sidecar loads format, rate and tuning'],
  ['File replay', 'replay.start_sample', 'Start sample pair', 'number', null, 'pairs'],
  ['File replay', 'replay.sample_limit', 'Range length', 'number', null, 'pairs', '0 = remainder of file'],
  ['File replay', 'replay.realtime', 'Real-time pacing', 'select', ['true', 'false']],
  ['File replay', 'replay.loop', 'Repeat range', 'select', ['true', 'false'], '', 'Each rewind reports a discontinuity'],
  ['RX session', 'receiver.mode', 'Mode', 'select', ['capture', 'record']],
  ['RX session', 'receiver.run_seconds', 'Run duration', 'number', null, 's', '0 = until Stop'],
  ['RX session', 'receiver.idle_timeout_ms', 'Input timeout', 'number', null, 'ms'],
  ['Buffers', 'buffer.window_samples', 'Common window', 'number', null, 'pairs'],
  ['Buffers', 'buffer.ingress_blocks', 'Frontend slots', 'number'],
  ['Buffers', 'buffer.ring_blocks', 'Central ring slots', 'number'],
  ['Buffers', 'buffer.overflow_policy', 'Input overflow', 'select', ['stop', 'drop_newest']],
  ['Recording', 'recording.enabled', 'Record on receiver start', 'select', ['false', 'true']],
  ['Recording', 'recording.prefix', 'Base filename', 'text', null, '', 'Letters, digits, _ and - · unique suffix added automatically'],
  ['Recording', 'recording.directory', 'Folder on receiver computer', 'text', null, '', 'Receiver-side path, e.g. /data/gnss or D:/GNSS. Parent folder must exist.'],
  ['Recording', 'recording.queue_blocks', 'Writer queue slots', 'number'],
  ['Recording', 'recording.segment_samples', 'Pairs per segment', 'number', null, '', '0 = single raw file']
];
let values = {}, savedValues = {}, revision = '1', token = '', status = null, capabilities = null;
let liveLog = null, liveLogActive = false, logService = 0;
let lastLiveSample = -Infinity, lastLiveState = '';
const liveLogLimit = 7200;
let dirty = false, httpBusy = false, pendingCommand = null, socket = null;
let terminalShutdown = false;
let serviceRequests = new AbortController();
let profileConflict = false;
let calibrationBusy = false, calibrationJobId = null, calibrationRequest = null;
let calibrationStopRequested = false;
let calibrationPolling = false, calibrationTerminal = '';
let calibrationSeenJob = 0n;
let waiting = false, statusRequestPending = false, lastRequest = 0, lastResponse = -Infinity, lastSample = null, lastMessage = '', lastCommand = '', lastRun = '';
let paused = false, fileBusy = false, lastFileRefresh = 0;
let selectedSettings = 'receiver', deletingFile = false;
let quitting = false, pendingTelemetry=null, renderPending=false;
const profileErrors = new Map(), profileTouched = new Set(), analysisErrors = new Map(), analysisTouched = new Set();
let profileValidationRequested = false, analysisValidationRequested = false, profileRequestNotice = null;
let lastNotice = {error:false, owner:'receiver'};
const analysisHelp = 'Runtime changes stay in this session. Save the full profile while stopped to persist them.';
const profileParameterHelp = {
  "frontend.type": "Select the SDR or file that supplies the shared I/Q stream. Saved source settings take effect the next time streaming starts.",
  "frontend.sample_rate_hz": "Complex I/Q pairs per second. It determines sample timing and how many samples each processing interval contains.",
  "frontend.center_frequency_hz": "Hardware tuning centre in the displayed RF units. Offset from the signal centre sets digital IF.",
  "hackrf.lna_gain_db": "Gain of the HackRF LNA stage in dB. Higher gain raises sample levels and can cause clipping.",
  "hackrf.vga_gain_db": "Gain of the HackRF VGA stage in dB. Adjust it to use the ADC range without excessive clipping.",
  "hackrf.rf_amp": "Enable the HackRF RF amplifier. Strong signals can overload the receive chain.",
  "hackrf.antenna_power": "Supply DC antenna power through the HackRF RF connector. Enable only for compatible hardware.",
  "rtlsdr.auto_gain": "Let the tuner select gain automatically. Turn off to apply a specific tuner gain.",
  "rtlsdr.ppm": "Oscillator correction in parts per million applied by the RTL-SDR tuner.",
  "rtlsdr.bias_tee": "Enable DC at the RTL-SDR RF connector for a compatible powered antenna or accessory.",
  "bladerf.bias_tee": "Enable DC at the bladeRF RX connector for a compatible powered accessory.",
  "replay.format": "Select the file’s packed I/Q representation. A wrong format changes sample interpretation and timing.",
  "replay.start_sample": "Skip this many complex pairs from the beginning of the file before replaying.",
  "replay.realtime": "Pace file delivery at the configured sample rate. Unpaced replay delivers data as fast as the pipeline accepts it.",
  "receiver.mode": "Choose capture or record-only for the legacy receiver start command. Workspace buttons select live processing explicitly.",
  "receiver.idle_timeout_ms": "Milliseconds without received samples before the shared input run ends.",
  "buffer.window_samples": "Number of complex pairs assembled per common dispatch window.",
  "buffer.ingress_blocks": "Frontend queue capacity in blocks. Larger queues use more memory and can absorb longer bursts.",
  "buffer.ring_blocks": "Central sample ring capacity in common windows. More slots reserve more memory.",
  "buffer.overflow_policy": "Stop the run on overflow or discard the newly arrived input and report a gap.",
  "recording.enabled": "Automatically start disk capture on legacy receiver start. The workspace recording control is independent.",
  "recording.queue_blocks": "Number of common windows the disk-writer queue can retain. More slots absorb longer writes and use more memory."
};
const analysisParameterHelp = {
  "spectrum_enabled": "Allow FFT-based spectral power in this INI profile. Select Spectrum / PSD to run it in the active workspace.",
  "histogram_enabled": "Allow I/Q histogram and statistics in this INI profile. Select their analysis lane to run them.",
  "fft_mode": "Select floating-point or fixed-point arithmetic and scaling for spectral transforms. Applies to both full-band and zoom spectra, with different precision and worker cost.",
  "fft_size": "Complex pairs per transform. More points reduce frequency-bin spacing at the same sample rate and increase observation length and work.",
  "window": "Weight each FFT segment before the transform. The choice trades main-lobe width against leakage into nearby bins.",
  "overlap_percent": "Percentage of one FFT segment shared with the next Welch segment. Higher overlap shortens the required burst span.",
  "averages": "Number of Welch segments averaged in linear power per spectrum. More segments increase work and reduce spectral variance.",
  "update_hz": "Maximum spectrum burst rate in Hz. Higher rates can increase analysis CPU use.",
  "units": "Report spectral power relative to full scale per FFT bin or per Hz using the window noise bandwidth.",
  "temporal": "Average successive spectra in linear power using a finite mean or exponential smoothing.",
  "temporal_frames": "Number of recent spectra contributing to the finite temporal mean.",
  "smoothing_alpha": "Weight of the newest spectrum in the exponential mean. 1 uses only the newest frame.",
  "histogram_update_hz": "Maximum histogram burst rate in Hz. Higher rates can increase analysis CPU use.",
  "histogram_pairs": "Complex pairs per histogram and statistics burst. More pairs increase observation duration and work.",
  "histogram_bins": "Number of amplitude bins for each I and Q distribution. Larger values show finer amplitude detail."
};
const interfaceParameterHelp = {
  "dbMin": "Lower spectrum power-axis limit in the selected spectral units.",
  "dbMax": "Upper spectrum power-axis limit in the selected spectral units.",
  "waveletDbMin": "Power mapped to the low end of the colour scale and the 3D surface height.",
  "waveletDbMax": "Power mapped to the high end of the colour scale and the 3D surface height.",
  "colourMin": "Power mapped to the low end of the shared waterfall colour scale.",
  "colourMax": "Power mapped to the high end of the shared waterfall colour scale.",
  "frequencyReference": "Reference for plot frequency labels. Choose ADC baseband, offset from the signal centre, or absolute RF.",
  "waterfallRows": "Maximum spectrum snapshots kept in the browser waterfall history. Larger values retain more history and use more memory.",
  "waterfallRate": "Maximum rate in Hz of snapshots added to the browser waterfall history.",
  "snapshotRepeat": "Seconds between waterfall captures. Use 0 for a single capture.",
  "histScale": "Show histogram bins as counts of samples or percentages of the observed I/Q pairs.",
  "histMax": "Upper histogram vertical limit in the selected scale. Use 0 for automatic scaling.",
  "refresh": "Maximum browser status refresh rate. It does not set the acquisition or analysis cadence.",
  "showSpectrum": "Show the spectrum plot. The Spectrum / PSD analysis selection controls processing.",
  "showWaterfall": "Show the time history of the shared spectrum snapshots.",
  "showWaterfall3D": "Render the same waterfall history as a power surface.",
  "showHistogram": "Show the histogram and statistics panels.",
  "showScalogram": "Show the 2D wavelet result when the transform lane supplies frames.",
  "showScalogram3D": "Show the wavelet result as a surface using the same transform as the 2D view.",
  "computeSpectrum": "Run the shared FFT and spectral power calculation for spectrum and waterfall views.",
  "computeHistogram": "Accumulate I/Q amplitudes and compute their statistics independently of the FFT.",
  "computeWavelet": "Compute a complex wavelet transform for both scalogram views. This adds a separate worker calculation.",
  "loadIni": "Load a saved INI into the editable draft. Apply the profile to use it.",
  "iniEditor": "Edit receiver-side INI keys directly. Use edited INI to load the text as a draft.",
  "pickerDirectory": "Directory on the receiver computer to browse for sample files.",
  "pickerFilter": "Filter the current directory listing by filename."
};

/** The same help text and stable identifier serve pointer, keyboard and future documentation. */
function parameterHelp(input, key, text, label = input?.closest('label')) {
  if (!input || !text) return;
  input.dataset.parameter = key;
  input.setAttribute('aria-description', text);
  const target = label || input;
  target.dataset.parameterHelp = text;
}
function installParameterHelp() {
  for (const [id, text] of Object.entries(interfaceParameterHelp)) {
    const prefix = id.startsWith('compute') ? 'monitoring' : 'interface';
    parameterHelp($(id), `${prefix}.${id}`, text);
  }
  const extra = [
    ['[data-tracking-range]', 'channels.correlator_range', 'Plot range in ADC units per sample. This adjusts the axis without changing tracking.'],
    ['[data-tracking-channel]', 'channels.selection', 'Select the GNSS channel to inspect. This does not reassign the channel.'],
    ['.caf-prn-picker select', 'channels.completed_round', 'Select an archived acquisition round to inspect in the search-space plot.'],
    ['[data-osnma-username]', 'osnma.username', 'Username of the GSC account used for the requested operation.'],
    ['[data-osnma-password]', 'osnma.password', 'Password of the GSC account used for this request.'],
    ['[data-osnma-fingerprint]', 'osnma.host_fingerprint', 'Verified SHA256 host fingerprint used to check the remote server identity.'],
    ['[data-module-action="generator"]', 'generator.availability', 'The operational service has no synthetic I/Q generator in this build.']
  ];
  for (const [selector, key, text] of extra) {
    for (const input of document.querySelectorAll(selector)) parameterHelp(input, key, text);
  }
  const tooltip = document.createElement('span');
  tooltip.className = 'parameter-tooltip';
  tooltip.setAttribute('role', 'tooltip');
  tooltip.hidden = true;
  document.body.append(tooltip);
  let hover, timer;
  const hide = () => { clearTimeout(timer); tooltip.hidden = true; };
  const show = target => {
    if (!target?.isConnected) return;
    tooltip.textContent = target.dataset.parameterHelp;
    tooltip.hidden = false;
    const rect = target.getBoundingClientRect();
    const dialog = target.closest('dialog[open]');
    (dialog || document.body).append(tooltip);
    tooltip.style.left = `${Math.max(8, Math.min(rect.left, innerWidth - tooltip.offsetWidth - 8))}px`;
    const below = rect.bottom + 6;
    tooltip.style.top = `${below + tooltip.offsetHeight < innerHeight ? below : Math.max(8, rect.top - tooltip.offsetHeight - 6)}px`;
  };
  const owner = target => target instanceof Element ? target.closest('[data-parameter-help]') : null;
  document.addEventListener('pointerover', event => {
    const next = owner(event.target);
    if (next === hover) return;
    hover = next;
    hide();
    if (hover) timer = setTimeout(() => show(hover), 450);
  });
  document.addEventListener('pointerout', event => {
    if (hover && owner(event.relatedTarget) !== hover) { hover = null; hide(); }
  });
  document.addEventListener('focusin', event => { hide(); show(owner(event.target)); });
  document.addEventListener('focusout', hide);
  document.addEventListener('keydown', event => { if (event.key === 'Escape') hide(); });
  document.addEventListener('scroll', hide, true);
}


function log(message, error = false) {
  if (serviceRequests.signal.aborted && error) return;
  const item = document.createElement('li'), time = document.createElement('time'), text = document.createElement('span');
  time.textContent = new Date().toLocaleTimeString('en-GB'); text.textContent = message;
  if (error) item.classList.add('error'); item.append(time, text); $('events').prepend(item);
  while ($('events').children.length > 50) $('events').lastChild.remove();
}
function notice(message, error = false, owner = 'action') {
  if (owner === 'receiver' && !error && lastNotice.error && lastNotice.owner !== 'receiver') return;
  lastNotice = {error, owner};
  if ($('notice').textContent !== message) $('notice').textContent = message;
  $('notice').classList.toggle('error', error);
}
/** Keep validation feedback in the form instead of a transient browser tooltip. */
function fieldFeedback(input, message) {
  const feedback = $(`${input.id}_error`);
  if (feedback.textContent !== message) feedback.textContent = message;
  feedback.hidden = !message;
  const invalid = String(Boolean(message));
  if (input.getAttribute('aria-invalid') !== invalid) input.setAttribute('aria-invalid', invalid);
}
function attachFieldFeedback(input, wrapper) {
  const feedback = document.createElement('small');
  feedback.id = `${input.id}_error`; feedback.className = 'field-error'; feedback.hidden = true;
  wrapper.append(feedback);
  const hint = wrapper.querySelector('small:not(.field-error)');
  if (hint) hint.id = `${input.id}_hint`;
  input.setAttribute('aria-describedby', [hint?.id, feedback.id].filter(Boolean).join(' '));
}
function profileSummary() {
  const first = profileErrors.values().next().value;
  const message = first || profileRequestNotice?.message || (dirty ? 'Unsaved EVO profile. Save an INI copy or apply it to the service.' : `Profile r${revision}`);
  const node = $('configMessage');
  if (node.textContent !== message) node.textContent = message;
  node.classList.toggle('error', Boolean(first || profileRequestNotice?.error));
  node.setAttribute('role', 'status'); node.setAttribute('aria-live', 'polite');
}
/** Reading validity never opens the browser bubble; raw integer text follows the INI parser. */
function numericFieldError(input, title, required, integer) {
  if (input.validity.badInput) return `${title}: enter a number.`;
  if (!input.value) return required ? `${title}: enter a value.` : '';
  const number = Number(input.value);
  if (!Number.isFinite(number)) return `${title}: enter a finite number.`;
  if (integer && !Number.isInteger(number)) return `${title}: enter a whole number.`;
  if (integer === 'decimal' && !/^\d+$/.test(input.value)) return `${title}: use decimal digits without a sign or exponent.`;
  if (input.min !== '' && number < Number(input.min)) return `${title}: minimum ${input.min}.`;
  if (input.max !== '' && number > Number(input.max)) return `${title}: maximum ${input.max}.`;
  if (input.validity.stepMismatch) return `${title}: use increments of ${input.step}.`;
  return '';
}
function profileFieldError(input) {
  const source = values['frontend.type'];
  const sourceFields = {'hackrf.':'hackrf', 'rtlsdr.':'rtlsdr', 'bladerf.':'bladerf', 'replay.':'file'};
  for (const [prefix, kind] of Object.entries(sourceFields))
    if (input.name.startsWith(prefix) && source !== kind) return '';
  if (input.name === 'rtlsdr.gain_tenths_db' && values['rtlsdr.auto_gain'] !== 'false') return '';
  if (!moduleForm?.active(input.name, values)) return '';
  if (input.type !== 'number') return moduleForm?.error(input.name, values) || '';
  const title = fields.find(field => field[1] === input.name)?.[2] || input.name;
  const descriptor = moduleForm?.definitions.get(input.name);
  const scaledFrequency = frequencyUnits(input.name);
  const integer = scaledFrequency ? false : descriptor ? (descriptor.integer ? 'decimal' : false) : input.name === 'receiver.run_seconds' ? false : ['rtlsdr.ppm','rtlsdr.transfer_bytes','rtlsdr.transfer_count','bladerf.gain_db'].includes(input.name) ? true : 'decimal';
  const message = numericFieldError(input, title, Object.hasOwn(values, input.name), integer);
  if (message) return message;
  if (scaledFrequency && frequencyToHz(input.name, input.value) === null)
    return `${title}: use decimal notation with a resolution of 1 Hz (${10 ** -scaledFrequency.decimals} ${scaledFrequency.unit}).`;
  const rate = Number(values[input.name]);
  if (input.name === 'frontend.sample_rate_hz' && values['frontend.type'] === 'rtlsdr' && rate > 300000 && rate <= 900000) return 'RTL-SDR sample rate must be (0.225,0.3] or (0.9,3.2] MHz.';
  return moduleForm?.error(input.name, values) || '';
}
function refreshProfileErrors(force = false) {
  if (force) profileValidationRequested = true;
  for (const input of $('configForm').elements) {
    if (!input.name) continue;
    if (profileValidationRequested || profileTouched.has(input.name) || profileErrors.has(input.name)) {
      const message = profileFieldError(input);
      if (message) profileErrors.set(input.name, message); else profileErrors.delete(input.name);
    }
    fieldFeedback(input, profileErrors.get(input.name) || '');
  }
  profileSummary();
  return profileErrors.size === 0;
}
function clearProfileErrors() {
  profileErrors.clear(); profileTouched.clear(); profileValidationRequested = false; profileRequestNotice = null;
}
function connected() { return !quitting && socket?.readyState === WebSocket.OPEN; }
function canSaveProfile() {
  return connected() && ['stopped', 'running', 'error'].includes(status?.state) &&
    !httpBusy && !pendingCommand && !calibrationBusy && !profileConflict;
}
function receiverDraftDirty() {
  return [...(moduleForm?.definitions.keys() || [])].some(key => values[key] !== savedValues[key]);
}
function draftEditable() { return Object.keys(savedValues).length > 0 && !httpBusy; }
function editable() { return connected() && status && ['stopped', 'error'].includes(status.state) && !httpBusy && !pendingCommand && !calibrationBusy; }
function pairs(value) { try { return BigInt(value || '0').toLocaleString('en-US'); } catch { return '—'; } }
function bytes(value) { const n = Number(value); if (n < 1000) return `${n} B`; if (n < 1e6) return `${(n / 1e3).toFixed(1)} kB`; if (n < 1e9) return `${(n / 1e6).toFixed(2)} MB`; return `${(n / 1e9).toFixed(2)} GB`; }
function duration(value) { const n = Math.max(0, Math.floor(value || 0)); return `${Math.floor(n / 3600) ? `${Math.floor(n / 3600)}:` : ''}${String(Math.floor(n / 60) % 60).padStart(2, '0')}:${String(n % 60).padStart(2, '0')}`; }
function parseIni(text) {
  const parsed = {}; let group = '';
  for (const raw of text.split(/\r?\n/)) {
    const line = raw.trim(); if (!line || line.startsWith('#') || line.startsWith(';')) continue;
    if (line.startsWith('[') && line.endsWith(']')) { group = line.slice(1, -1); continue; }
    const position = line.indexOf('=');
    if (!group || position < 1) throw new Error('INI requires sections and key=value lines.');
    const key = `${group}.${line.slice(0, position).trim()}`;
    if (Object.hasOwn(parsed, key)) throw new Error(`Duplicate INI key: ${key}`);
    parsed[key] = line.slice(position + 1).trim();
  }
  const legacyArithmetic = {
    'tracking.fast_carrier':'dsp.tracking_fast_carrier',
    'tracking.square_carrier':'dsp.tracking_square_carrier',
    'tracking.xor_correlation':'dsp.tracking_xor_correlation',
    'tracking.mixer_bits':'dsp.tracking_mixer_bits',
    'acquisition.square_carrier':'dsp.gps_square_carrier',
    'acquisition.xor_correlation':'dsp.gps_xor_correlation',
    'galileo_acquisition.square_carrier':'dsp.galileo_square_carrier',
    'galileo_acquisition.xor_correlation':'dsp.galileo_xor_correlation'
  };
  for (const [oldKey, newKey] of Object.entries(legacyArithmetic)) {
    if (Object.hasOwn(parsed, oldKey)) {
      if (!Object.hasOwn(parsed, newKey)) parsed[newKey] = parsed[oldKey];
      delete parsed[oldKey];
    }
  }
  delete parsed['beidou_acquisition.enabled'];
  if (['hot','hot_local'].includes(parsed['navigation.start_mode'])) parsed['navigation.start_mode'] = 'assisted';
  delete parsed['navigation.assistance_position_m'];
  if (Object.hasOwn(parsed, 'tracking.egnos')) {
    parsed['receiver.egnos'] ??= parsed['tracking.egnos'];
    delete parsed['tracking.egnos'];
  }
  if (Object.hasOwn(parsed, 'tracking.broadcast_ionosphere')) {
    parsed['navigation.broadcast_ionosphere'] ??= parsed['tracking.broadcast_ionosphere'];
    delete parsed['tracking.broadcast_ionosphere'];
  }
  return parsed;
}
function toIni(object) {
  const groups = new Map();
  for (const [key, value] of Object.entries(object)) {
    if(key.startsWith("conditioning.")) continue;
    if (['frontend.serial', 'recording.directory', 'replay.path'].includes(key) && !value) continue;
    const split = key.indexOf('.'), group = key.slice(0, split), name = key.slice(split + 1);
    if (!groups.has(group)) groups.set(group, []);
    groups.get(group).push(`${name}=${value}`);
  }
  return [...groups].map(([group, lines]) => `[${group}]\n${lines.join('\n')}`).join('\n\n') + '\n';
}
function dirtyState(changed) {
  dirty = changed; $('configBadge').textContent = dirty ? 'Unsaved' : `r${revision}`;
  $('configBadge').classList.toggle('dirty', dirty);
  if (changed) profileRequestNotice = null;
  profileSummary();
  $('iniEditor').value = toIni(values); controls();
}
const settingsTopics = {
  source: ['Front end', 'Choose the live SDR or recorded input, sample format, tuning and gains.', 'Before start'],
  rxAdvanced: ['RX session & buffers', 'Set the shared input duration, timeout and queue sizes.', 'Before start'],
  receiver: ['Receiver & signals', 'Configure shared channels and reservations for GPS, Galileo and BeiDou.', 'Before start'],
  acquisition: ['Acquisition', 'Configure the GPS, Galileo and BeiDou searches.', 'Before start'],
  tracking: ['Tracking', 'Configure worker allocation and multi-correlator geometry.', 'Before start'],
  navigation: ['Navigation & PVT', 'Choose the position estimator and navigation corrections.', 'Before start'],
  recording: ['Capture to disk', 'Choose a name, receiver-side folder and pre/post capture point.', 'Before start'],
  profile: ['Profile tools', 'Validate or edit the complete EVO configuration.', 'INI profile']
};
const sharedTopics = new Set(['source', 'rxAdvanced', 'recording', 'profile']);
function openQuickRx(open) {
  const panel = $('quickRxPanel');
  if (panel.hidden === !open) return;
  panel.hidden = !open;
  $('quickRxSettings').setAttribute('aria-expanded', String(open));
  selectSettings(open || activeWorkspaceView === 'source' ? 'source' : 'receiver');
  if (open) $('closeQuickRx').focus();
}
function openProfileSettings(topic) {
  if (!$('quickRxPanel').hidden && sharedTopics.has(topic)) {
    selectSettings(topic);
    return;
  }
  openQuickRx(false);
  selectSettings(topic);
  showView(sharedTopics.has(topic) ? 'source' : 'setup');
}

/** Use one configuration form and one draft across the shared RX and GNSS routes. */
const constellationLabels = {gps:'GPS', galileo:'Galileo', beidou:'BeiDou B1C', egnos:'EGNOS'};
const settingsConstellations = {tracking:null, acquisition:null};

function settingsConstellation(topic, key) {
  if (topic === 'tracking') {
    if (key === 'tracking.spacing_chips') return 'gps';
    return /^tracking\.(gps|galileo|beidou|egnos)_/.exec(key)?.[1];
  }
  if (topic === 'acquisition' && key !== 'acquisition.cpu_budget') {
    if (key.startsWith('acquisition.')) return 'gps';
    return /^(?:dsp\.)?(gps|galileo|beidou)_/.exec(key)?.[1];
  }
}

function renderSettingsSections(topic, sharedGroups = []) {
  const selected = settingsConstellations[topic];
  for (const section of document.querySelectorAll('#fields [data-group]')) {
    const sameTopic = sharedGroups.includes(section.dataset.group) || moduleForm?.groups.get(section.dataset.group)?.topic === topic;
    section.classList.toggle('topic-hidden', !sameTopic ||
      (section.dataset.constellation !== undefined && section.dataset.constellation !== selected));
  }
  const navigation = $('settingsConstellations');
  if (!navigation) return;
  navigation.hidden = !Object.hasOwn(settingsConstellations, topic);
  for (const button of navigation.querySelectorAll('button')) {
    const constellation = button.dataset.settingsConstellation;
    button.hidden = topic === 'acquisition' && constellation === 'egnos';
    button.setAttribute('aria-pressed', String(constellation === selected));
  }
}

function selectSettings(topic) {
  if (!Object.hasOwn(settingsTopics, topic)) return;
  selectedSettings = topic;
  const shared = sharedTopics.has(topic);
  const host = $(shared ? ($('quickRxPanel').hidden ? 'sourceView' : 'quickRxForm') : 'configurationView');
  const shell = $('configurationShell');
  if (shell.parentNode !== host) host.append(shell);
  $('configurationTitle').textContent = !shared ? 'Receiver configuration'
    : host.id === 'quickRxForm' ? 'Shared RX settings' : 'EVO configuration';
  $('configurationDescription').textContent = shared
    ? 'Manage the shared input, session buffers, recording and EVO profile.'
    : 'Configure GNSS signals and processing before starting the receiver.';
  $('applyAndStart').hidden = !shared;
  $('applyAndStartGnss').hidden = !shared;
  for (const button of document.querySelectorAll('[data-settings]')) {
    const active = button.dataset.settings === topic;
    button.hidden = sharedTopics.has(button.dataset.settings) !== shared;
    button.classList.toggle('active', active);
    button.setAttribute('aria-pressed', String(active));
  }
  const [title, hint, mode] = settingsTopics[topic]; $('settingsTitle').textContent = title; $('settingsHint').textContent = hint; $('settingsMode').textContent = mode;
  $('configForm').classList.toggle('hidden', !['source', 'rxAdvanced', 'recording'].includes(topic) && ![...(moduleForm?.groups.values() || [])].some(g => g.topic === topic));
  const groups = {source: ['Frontend', 'HackRF', 'RTL-SDR', 'bladeRF', 'File replay'], rxAdvanced: ['RX session', 'Buffers'], receiver: [], acquisition: [], recording: ['Recording']};
  renderSettingsSections(topic, groups[topic] || []);
  $('sourcePresets').classList.toggle('hidden', topic !== 'source');
  $('calibrationStatus').classList.toggle('hidden', topic !== 'source');
  receiverConfiguration?.select(topic);
  $('navigationDataSettings').classList.toggle('hidden', topic !== 'navigation');
  $('profileSettings').classList.toggle('hidden', topic !== 'profile');
  updateSourceFields();
}
function validateProfileFields() {
  refreshProfileErrors(true);
  const invalid = [...$('configForm').elements].find(input => profileErrors.has(input.name));
  if (!invalid) return true;
  const group = invalid.closest('[data-group]')?.dataset.group;
  const topic = moduleForm?.groups.get(group)?.topic;
  const constellation = settingsConstellation(topic, invalid.name);
  if (constellation) settingsConstellations[topic] = constellation;
  openProfileSettings(topic || (group === 'Recording' ? 'recording' : ['Buffers', 'RX session'].includes(group) ? 'rxAdvanced' : ['GPS acquisition','Acquisition refinement'].includes(group) ? 'acquisition' : group === 'GPS receiver' ? 'receiver' : 'source'));
  invalid.focus(); return false;
}
function buildForm() {
  moduleForm?.defaults(values);
  $('configForm').noValidate = true;
  const holder = $('fields'); holder.replaceChildren();
  const grids = new Map(), constellationSections = [];
  for (const [section, key, label, type, options, unit, hint] of fields) {
    const descriptorGroup = moduleForm?.groups.get(section);
    const constellation = settingsConstellation(descriptorGroup?.topic, key);
    const groupKey = section + ':' + (constellation || '');
    let grid = grids.get(groupKey);
    if (!grid) {
      const fieldset = document.createElement('fieldset'), legend = document.createElement('legend');
      fieldset.className = 'config-group'; fieldset.dataset.group = section;
      if (constellation) fieldset.dataset.constellation = constellation;
      legend.textContent = section === 'Tracking correlators' && constellation ? constellationLabels[constellation] + ' correlators' :
        section === 'GPS acquisition' && !constellation ? 'Shared acquisition scheduling' : section;
      grid = document.createElement('div'); grid.className = 'field-grid'; fieldset.append(legend);
      const description = section === 'Tracking correlators' && constellation ||
        section === 'GPS acquisition' && !constellation ? '' : descriptorGroup?.note;
      if (description) { const p = document.createElement('p'); p.className = 'muted'; p.textContent = description; fieldset.append(p); }
      fieldset.append(grid);
      grids.set(groupKey, grid);
      if (constellation) constellationSections.push(fieldset);
      else holder.append(fieldset);
    }
    const wrapper = document.createElement('label'), title = document.createElement('span'), units = document.createElement('span');
    wrapper.className = `field${['frontend.serial', 'frontend.center_frequency_hz', 'recording.prefix', 'recording.directory', 'recording.point', 'recording.enabled', 'buffer.overflow_policy', 'replay.path'].includes(key) ? ' full' : ''}`;
    const scaledFrequency = frequencyUnits(key);
    title.textContent = label; units.className = 'unit'; units.textContent = scaledFrequency?.unit || unit || ''; title.append(units); wrapper.append(title);
    const nativeBandwidth = key === 'hackrf.bandwidth_hz' && values['frontend.type'] !== 'hackrf';
    const manualTunerGain = key === 'rtlsdr.gain_tenths_db' && !deviceCaps?.tuner_gains_tenths_db?.length;
    const useSelect = type === 'select' && !nativeBandwidth && !manualTunerGain;
    const input = document.createElement(useSelect ? 'select' : 'input'); input.name = key;
    if (useSelect) {
      const choices = key === 'rtlsdr.gain_tenths_db' ? (deviceCaps?.tuner_gains_tenths_db || [values[key] || '0']) : options;
      if (key === 'rtlsdr.gain_tenths_db' && values['rtlsdr.auto_gain'] !== 'false' &&
          !choices.some(option => String(option) === String(values[key]))) {
        const unused = document.createElement('option');
        unused.value = values[key] || '0'; unused.textContent = 'Automatic (manual gain unused)'; input.append(unused);
      }
      for (const option of choices) { const element = document.createElement('option'); element.value = typeof option === 'object' ? option.value : option; element.textContent = typeof option === 'object' ? option.label : option === 'true' ? 'On' : option === 'false' ? 'Off' : option === 'record' ? 'Record only' : option === 'capture' ? 'Capture' : option; element.disabled = option?.disabled === true; input.append(element); }
    }
    else { input.type = nativeBandwidth || manualTunerGain ? 'number' : type; if(input.type==='number'){input.step='any';input.min='0'; if(key==='frontend.sample_rate_hz'){input.min='1';input.max='20000000';input.step='1';} if(key.endsWith('frequency_hz')){input.max='6000000000';input.step='1';} } input.inputMode = type === 'number' ? 'decimal' : 'text'; input.autocomplete = 'off'; }
    const limits = {'buffer.window_samples':[1,1048576], 'buffer.ingress_blocks':[2,4096], 'buffer.ring_blocks':[2,4096], 'recording.queue_blocks':[2,4096], 'receiver.idle_timeout_ms':[100,3600000], 'receiver.run_seconds':[0,31536000], 'rtlsdr.ppm':[-1000,1000], 'rtlsdr.gain_tenths_db':[-1000,1000], 'bladerf.gain_db':[-100,100]};
    if (input.type === 'number') { input.step = key === 'receiver.run_seconds' ? 'any' : '1'; if (limits[key]) [input.min,input.max] = limits[key]; }
    const descriptor = moduleForm?.definitions.get(key);
    if (descriptor && input.type === 'number') {
      input.step = descriptor.integer ? '1' : 'any';
      input.min = descriptor.min ?? ''; input.max = descriptor.max ?? '';
    }
    if (scaledFrequency) {
      input.step = String(10 ** -scaledFrequency.decimals);
      if (input.min !== '') input.min = String(Number(input.min) / scaledFrequency.scale);
      if (input.max !== '') input.max = String(Number(input.max) / scaledFrequency.scale);
    }
    input.id = `config_${key.replaceAll('.', '_')}`;
    const displayed = frequencyFromHz(key, values[key]);
    input.value = input.type === 'number' && input.step === 'any' && /^(?:[+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)$/i.test(displayed) &&
      Number.isFinite(Number(displayed)) ? String(Number(displayed)) : displayed;
    input.addEventListener('input', () => {
      values[key] = frequencyToHz(key, input.value) ?? input.value.trim();
      if (key === 'rtlsdr.auto_gain' && input.value === 'false' && deviceCaps?.source === 'rtlsdr') {
        const gains = deviceCaps.tuner_gains_tenths_db || [];
        if (gains.length && !gains.some(gain => String(gain) === values['rtlsdr.gain_tenths_db'])) {
          values['rtlsdr.gain_tenths_db'] = String(gains[0]);
          buildForm();
        }
      }
      if (key === 'frontend.type') {
        restoreSourceDefaults(values[key]);
        profileTouched.add('frontend.sample_rate_hz');
      }
      dirtyState(true); updateSourceFields(); refreshProfileErrors();
    });
    input.addEventListener('blur', () => { profileTouched.add(key); refreshProfileErrors(); });
    wrapper.append(input); if (hint) { const small = document.createElement('small'); small.textContent = hint; wrapper.append(small); } grid.append(wrapper);
    attachFieldFeedback(input, wrapper);
    parameterHelp(input, key, profileParameterHelp[key] || hint, wrapper);
  }
  if (constellationSections.length) {
    const navigation = document.createElement('nav');
    navigation.id = 'settingsConstellations';
    navigation.className = 'settings-constellations';
    navigation.setAttribute('aria-label', 'Constellation parameters');
    for (const [constellation, label] of Object.entries(constellationLabels)) {
      const button = document.createElement('button');
      button.type = 'button';
      button.dataset.settingsConstellation = constellation;
      button.textContent = label;
      button.addEventListener('click', () => {
        const previous = settingsConstellations[selectedSettings];
        settingsConstellations[selectedSettings] = previous === constellation ? null : constellation;
        renderSettingsSections(selectedSettings);
      });
      navigation.append(button);
    }
    holder.append(navigation, ...constellationSections);
  }
  selectSettings(selectedSettings); controls(); refreshProfileErrors();
}
const sourceDefaults = {
  file: {'frontend.sample_rate_hz':'16000000', 'replay.format':'CI8',
    'replay.spectrum_inverted':'false', 'replay.start_sample':'0',
    'replay.sample_limit':'0', 'replay.realtime':'true', 'replay.loop':'false'},
  hackrf: {'frontend.sample_rate_hz':'4092000', 'hackrf.bandwidth_hz':'3500000',
    'hackrf.lna_gain_db':'16', 'hackrf.vga_gain_db':'20',
    'hackrf.rf_amp':'false', 'hackrf.antenna_power':'false'},
  rtlsdr: {'frontend.sample_rate_hz':'2400000', 'rtlsdr.auto_gain':'true',
    'rtlsdr.gain_tenths_db':'0', 'rtlsdr.if_gain_db':'-1', 'rtlsdr.ppm':'0',
    'rtlsdr.bias_tee':'false'},
  bladerf: {'frontend.sample_rate_hz':'16000000', 'bladerf.gain_db':'30',
    'bladerf.format':'SC16_Q11'},
  pluto: {'frontend.sample_rate_hz':'4092000'},
  sige: {'frontend.sample_rate_hz':'8183800', 'frontend.center_frequency_hz':'1575381500',
    'hackrf.bandwidth_hz':'0', 'buffer.window_samples':'8184'}
};
function restoreSourceDefaults(source) {
  if (!draftEditable() || !Object.hasOwn(sourceDefaults, source)) return;
  deviceCaps = null;
  Object.assign(values, {'frontend.type':source, 'frontend.stream_format':'auto',
    'frontend.serial':'', 'frontend.center_frequency_hz':'1575420000',
    'frontend.signal_frequency_hz':'1575420000', 'buffer.window_samples':'16000'},
    sourceDefaults[source]);
  dirtyState(true);
  buildForm();
}
function updateSourceFields() {
  const canEditSource = draftEditable() && !calibrationBusy;
  const source = values['frontend.type'];
  const caps = deviceCaps && deviceCaps.source === source && deviceCaps.serial === (values['frontend.serial'] || '') && deviceCaps.tuning === values['frontend.center_frequency_hz'] && (source !== 'bladerf' || deviceCaps.precision === values['bladerf.format']) ? deviceCaps : null;
  if (!caps) deviceCaps = null;
  const rate=document.querySelector('[name="frontend.sample_rate_hz"]');
  if(rate) { rate.min=(caps?.sample_rate_min_hz || (source==='hackrf'?2000000:source==='rtlsdr'?225001:1))/1e6; rate.max=(caps?.sample_rate_max_hz || (source==='hackrf'?20000000:source==='rtlsdr'?3200000:61440000))/1e6; }
  const gain=document.querySelector('[name="bladerf.gain_db"]');
  if(gain){
    gain.min=source==='bladerf' && caps ? caps.gain_min_db : -100;
    gain.max=source==='bladerf' && caps ? caps.gain_max_db : 100;
    gain.step=source==='bladerf' && caps ? caps.gain_step_db : 1;
    gain.disabled=!canEditSource||source!=='bladerf';
  }
  const rtlGain=document.querySelector('[name="rtlsdr.gain_tenths_db"]');
  if(rtlGain)rtlGain.disabled=!canEditSource||source!=='rtlsdr'||values['rtlsdr.auto_gain']!=='false';
  const rtlIfGain=document.querySelector('[name="rtlsdr.if_gain_db"]');
  if(rtlIfGain){
    const available = source === 'rtlsdr' && Boolean(caps?.e4000_if_gain_available);
    rtlIfGain.closest('.field').classList.toggle('hidden',!available);
    rtlIfGain.disabled=!canEditSource||!available||values['rtlsdr.auto_gain']!=='false';
  }
  const ppm=document.querySelector('[name="rtlsdr.ppm"]');if(ppm){ppm.min=-1000;ppm.max=1000;ppm.step=1;}
  const tuning=document.querySelector('[name="frontend.center_frequency_hz"]');
  if(tuning){tuning.min=(caps?.frequency_min_hz||0)/frequencyUnits(tuning.name).scale;tuning.max=(caps?.frequency_max_hz||(source==='rtlsdr'?4294967295:6000000000))/frequencyUnits(tuning.name).scale;}
  for(const key of ['frontend.sample_rate_hz','frontend.center_frequency_hz','frontend.signal_frequency_hz','hackrf.bandwidth_hz']) {const input=document.querySelector(`[name="${key}"]`);if(input)input.disabled=!canEditSource||source==='sige';}
  const bandwidth=document.querySelector('[name="hackrf.bandwidth_hz"]');if(bandwidth)bandwidth.closest('.field')?.classList.toggle('hidden',source==='sige');
  $('sigeInfo').classList.toggle('hidden',source!=='sige'||selectedSettings!=='source');
  for (const group of document.querySelectorAll('[data-group]')) {
    const kind = {'HackRF':'hackrf','RTL-SDR':'rtlsdr','bladeRF':'bladerf','File replay':'file'}[group.dataset.group];
    group.classList.toggle('hidden', Boolean(kind && source !== kind));
  }
}

function controls() {
  syncPlotVisibility();
  syncHistogramVisibility();
  syncWaveletVisibility();
  syncWaterfallSnapshot();
  syncScalogramSnapshot();
  const ready = editable(), running = connected() && status?.state === 'running';
  const canEdit = draftEditable();
  const commandPending = httpBusy || pendingCommand !== null;
  const zoomDisabled = !connected() || commandPending || ['starting','stopping'].includes(status?.state);
  $('applyWavelet').disabled = zoomDisabled;
  for (const [id] of waveletFields) $(id).disabled = zoomDisabled || Boolean($(id).closest('label').hidden);
  for (const control of document.querySelectorAll('#resetZoom, #zoomPowerUnits, .plot-reset-zoom')) {
    control.disabled = zoomDisabled;
  }
  for(const id of ['showSpectrum','showWaterfall','showWaterfall3D'])$(id).disabled=commandPending||['starting','stopping'].includes(status?.state);
  for (const field of $('configForm').elements) {
    if (field.name && !moduleForm?.definitions.has(field.name)) {
      const sourceField = /^(frontend|hackrf|rtlsdr|bladerf)\./.test(field.name);
      field.disabled = !canEdit || (sourceField && calibrationBusy);
    }
  }
  $('browseReplay').disabled = !ready;
  $('deviceLimits').disabled = !ready || values['frontend.type'] === 'pluto';
  for (const id of ['filePreset', 'hackrfPreset', 'rtlPreset', 'bladePreset', 'sigePreset', 'plutoPreset', 'loadIni', 'useIni', 'iniEditor']) $(id).disabled = !canEdit || calibrationBusy;
  $('exportIni').disabled = Object.keys(savedValues).length === 0;
  $('reconnect').hidden = !quitting;
  $('calibrateGains').disabled = !ready || ['file','sige','pluto'].includes(values['frontend.type']) || !capabilities?.[values['frontend.type']];
  $('cancelCalibration').classList.toggle('hidden', !calibrationBusy);
  $('cancelCalibration').disabled = !connected() || !calibrationBusy || calibrationStopRequested;
  $('cancelCalibration').textContent = calibrationStopRequested ? 'Stopping…' : 'Stop calibration';
  $('apply').hidden = quitting || !token || !status;
  $('apply').disabled = !canEdit || !canSaveProfile();
  $('applyAndStart').disabled = !ready;
  $('applyAndStartGnss').disabled = !ready;
  updateLiveLogControls();
  updateSourceFields();
  moduleForm?.update($('configForm'), values, canEdit);
  const lock = $('configLockReason');
  const lockReason = profileConflict
    ? 'The EVO profile changed. Save your draft as INI, then reload to review the current profile.'
    : quitting ? 'Edit and save an INI here. Restart NGene and select Reconnect to apply it to the service.'
    : calibrationBusy ? 'Source settings are locked while gain calibration owns the SDR.'
    : status?.state === 'running' ? 'GNSS settings apply on the next GNSS Receiver start. RX settings apply on the next streaming start.'
    : '';
  if (lock.textContent !== lockReason) lock.textContent = lockReason;
  lock.hidden = !lockReason;
  $('validate').disabled = !connected() || httpBusy;
  $('clearNavigationData').disabled = !ready || profileConflict;
  const unavailable = sourceUnavailable();
  const warning = $('sourceUnavailable');
  if (warning.textContent !== unavailable) warning.textContent = unavailable;
  warning.classList.toggle('hidden', !unavailable);
  updateModuleControls(ready, running, commandPending);
  $('recordStart').disabled = !(running || ready && !dirty && sourceConfigured()) || commandPending || status?.recording_state !== 'off';
  $('recordStop').disabled = !running || commandPending || status.recording_state !== 'recording';
  $('exit').disabled = !connected() || httpBusy;
  for (const input of $('analysisForm').elements) input.disabled = !connected() || httpBusy || pendingCommand !== null || ['starting', 'stopping'].includes(status?.state);
  receiverWorkspace?.update({status, capabilities, profile:savedValues, draft:values, revision, dirty, connected:connected(), editable:ready});
}
function sourceUnavailable() {
  const name = savedValues['frontend.type'];
  if (!capabilities || !name || name === 'file' || capabilities[name] !== false) return '';
  const label = {pluto:'ADALM-Pluto', sige:'SiGe', hackrf:'HackRF', rtlsdr:'RTL-SDR', bladerf:'bladeRF'}[name] || name;
  if (name === 'pluto') return 'Build with NGENE_WITH_PLUTO=ON and libiio 0.x to enable ADALM-Pluto.';
  return label + ' support is not compiled into this executable. Build with cmake -DMULTISDR=ON -P build.cmake, then start the executable from the -multisdr directory.';
}
const sourceConfigured = () => !sourceUnavailable() &&
  (savedValues['frontend.type'] === 'file' ? Boolean(savedValues['replay.path']) : Boolean(savedValues['frontend.type']));
const analysisChoices = ['computeSpectrum', 'computeHistogram', 'computeWavelet'];
let lastAppliedMonitorMask;
function selectedAnalyses() {
  return analysisChoices.reduce((mask, id, index) => mask | ($(id).checked ? 1 << index : 0), 0);
}
const monitorCanStart = () => selectedAnalyses() !== 0;
function updateModuleControls(ready, running, pending) {
  const online = connected() && status;
  const startable = online && !pending && !calibrationBusy &&
    (running || ready && !dirty && sourceConfigured());
  const state = status?.state;
  const receiverLive = running && status?.receiver_active;
  const monitorLive = running && status?.monitor_requested && Boolean(status.monitor_active_mask);
  const startLabel = dirty ? 'Apply & start streaming' : 'Start streaming';
  if ($('rxStart').textContent !== startLabel) $('rxStart').textContent = startLabel;
  $('applyAndStart').textContent = 'Apply & start streaming';
  $('rxStart').disabled = !online || pending || calibrationBusy || !ready;
  $('rxStop').disabled = !online || httpBusy ||
    !(state === 'starting' || running && !pending && status.recording_state !== 'stopping');
  const operationalLabel = (requested, active) => {
    if (!online) return 'Disconnected';
    if (state === 'stopping' && (pending || active)) return 'Stopping';
    if (!requested) return active ? 'Stopping' : 'Inactive';
    if (state === 'starting' || running && pending && !active) return 'Starting';
    if (state === 'error') return 'Error';
    return active ? 'Active' : 'Waiting for input';
  };
  const labels = {
    receiver: online && status.receiver_error ? 'Error' : operationalLabel(status?.receiver_requested, receiverLive),
    monitoring: online && status.monitor_requested && !status.monitor_mask ? 'No analyses selected'
      : operationalLabel(status?.monitor_requested, monitorLive)
  };
  for (const [module, label] of Object.entries(labels)) {
    for (const badge of document.querySelectorAll(`[data-module-state="${module}"]`)) {
      if (badge.textContent !== label) badge.textContent = label;
      badge.dataset.state = label.toLowerCase();
    }
    const requested = module === 'receiver' ? status?.receiver_requested : status?.monitor_requested;
    const canActivate = startable && (module !== 'monitoring' || monitorCanStart());
    const canDeactivate = online && !pending && !['starting', 'stopping'].includes(state) && requested;
    const turnOff = Boolean(requested);
    for (const button of document.querySelectorAll(`[data-module-action="${module}"]`)) {
      button.disabled = turnOff ? !canDeactivate : !canActivate;
      if (button.getAttribute('role') === 'switch') {
        button.setAttribute('aria-checked', String(Boolean(requested)));
      }
      const label = button.getAttribute('role') === 'switch'
        ? (turnOff ? 'Deactivate' : 'Activate')
        : (turnOff ? 'Stop monitoring' : 'Start monitoring');
      if (button.textContent !== label) button.textContent = label;
    }
    for (const button of document.querySelectorAll('[data-module-resume="' + module + '"]')) {
      button.hidden = !requested || (running && !(module === 'receiver' && status.receiver_error));
      button.disabled = !canActivate;
    }
    if (module === 'receiver') {
      $('start').disabled = !canActivate || receiverLive;
      $('stop').disabled = !canDeactivate;
    } else {
      $('monitorSelectionState').textContent = monitorLive
        ? 'Selection applied to the live input.' : monitorCanStart() ? 'Selection takes effect when monitoring is active.' : 'Select at least one analysis to start.';
      $('monitorDataState').textContent = monitorLive && !paused ? (analysisSnapshot || waveletFrame ? 'Live signal analysis' : 'Waiting for valid input samples')
        : monitorLive ? 'Plots frozen · last observation' : label;
      for (const id of analysisChoices) $(id).disabled = pending || ['starting', 'stopping'].includes(state);
    }
  }
  const tracking = status?.tracking?.filter(channel => channel.state === 2).length;
  document.querySelector('[data-module-summary="receiver"]').textContent =
    receiverLive && tracking !== undefined ? `${tracking} tracking channels` : '';
  document.querySelector('[data-module-summary="monitoring"]').textContent =
    monitorLive ? ['Spectrum / PSD', 'I/Q statistics', 'Wavelets']
      .filter((_, index) => status.monitor_active_mask & (1 << index)).join(' · ') : '';
  const waveletStatus = !$(analysisChoices[2]).checked ? 'Enable Wavelet transform under Analyses to run.'
    : !monitorLive ? 'Start streaming or start monitoring to compute the scalogram.'
    : paused ? 'Plots paused.' : !hasWavelet() ? 'Show the 2D or 3D scalogram.' : '';
  if ($('waveletStatus').textContent !== waveletStatus) $('waveletStatus').textContent = waveletStatus;
  $('sharedRecording').textContent = online ? `Recording ${status.recording_state}` : 'Recording status unavailable';
}
async function api(path, body) {
  serviceRequests.signal.throwIfAborted();
  const options = body === undefined ? {} : {method: 'POST', headers: {'Content-Type': 'application/json', 'X-NGene-Token': token}, body: JSON.stringify(body)};
  const response = await fetch(`/api/v1/${path==='bootstrap'||path==='shutdown'?'':sessionPrefix()}${path}`, {...options, signal:AbortSignal.any([serviceRequests.signal, AbortSignal.timeout(10000)])});
  const data = await response.json(); if (!response.ok) throw new Error(data.error || `Request failed (${response.status})`); return data;
}
let configRequest;
function loadConfig(force = false) {
  if (force) return readConfig(true);
  if (!configRequest) configRequest = readConfig().finally(() => { configRequest = null; });
  return configRequest;
}
async function readConfig(force = false) {
  const data = await api('config');
  if (httpBusy) return;
  if (!dirty || force) { profileConflict = false; revision = data.revision; analysisConfigRevision=revision; analysisConfig=null; savedValues = parseIni(data.ini); values = {...savedValues}; clearProfileErrors(); buildForm(); if (!analysisDirty) buildAnalysisForm(); dirtyState(false); selectSettings(selectedSettings); syncPlotVisibility(); }
  else {
    profileConflict = toIni(parseIni(data.ini)) !== toIni(savedValues);
    if (!profileConflict) revision = data.revision;
    controls();
  }
}
async function applyConfig(validateOnly = false) {
  if (httpBusy || quitting || (!validateOnly && !canSaveProfile()) || !validateProfileFields()) return;
  httpBusy = true; controls();
  try {
    const result = await api(validateOnly ? 'config/validate' : 'config', {revision, ini: toIni(values)});
    if (!validateOnly) {
      if (status?.state !== 'running') resetAnalysis();
      revision = result.revision;
      analysisConfigRevision = revision;
      analysisConfig = null;
      savedValues = parseIni(result.ini);
      values = {...savedValues};
      clearProfileErrors();
      buildForm();
      if (!analysisDirty) buildAnalysisForm();
      dirtyState(false);
      selectSettings(selectedSettings);
      syncPlotVisibility();
    }
    const message = validateOnly ? 'Configuration is valid. Apply & save to use it.' : `EVO profile r${revision} saved.`;
    profileRequestNotice = {message,error:false}; profileSummary(); notice(message); log(validateOnly ? 'Configuration validated.' : `Configuration r${revision} saved.`);
    return true;
  } catch (error) { profileRequestNotice = {message:error.message,error:true}; profileSummary(); notice(error.message, true); log(error.message, true); }
  finally { httpBusy = false; controls(); }
}
let assistanceLoaded = false;
let assistanceStatusRequest = null;
let assistanceConfigRequest = null;

async function refreshAssistanceStatus() {
  if (assistanceStatusRequest) return assistanceStatusRequest;
  const statusList = $('assistanceStatus');
  assistanceStatusRequest = (async () => {
    try {
      const result = await api('navigation/assistance');
      statusList.replaceChildren();
      function line(message) {
        const item = document.createElement('li');
        item.textContent = message;
        statusList.append(item);
      }
      const aid = status?.assistance;
      if (aid && status.receiver_active) {
        line('Active start mode ' + aid.mode + (aid.utc_measured_unix_s ?
          ' \u00b7 UTC corrected \u00b1' + aid.utc_uncertainty_s.toFixed(4) + ' s \u00b7 ' +
          new Date(aid.utc_measured_unix_s * 1000).toLocaleString() : ' \u00b7 host clock'));
        if (aid.telemetry_ready === false) {
          line('Waiting for the first receiver navigation epoch.');
        } else if (aid.mode === 'assisted' || aid.mode === 'warm') {
          if (aid.doppler_bound_hz === 0)
            line('Startup Doppler uncertainty is 0 Hz. The Doppler search uses its full grid.');
          if (!aid.bounded_position)
            line('A valid position and a positive radius are required for restricted Doppler and for a provisional fix at startup.');
          if (!['GPS','Galileo'].some(name => aid[name]?.valid_orbits > 0))
            line('No valid GPS or Galileo broadcast orbits available for startup assistance.');
        }
        for (const name of ['GPS','Galileo','BeiDou']) {
          const data = aid[name];
          if (!data) continue;
          const list = values => values.join(', ') || 'none';
          line(name + ' \u00b7 ' + data.valid_orbits + ' reusable orbits \u00b7 predicted PRNs ' + list(data.predicted) +
            ' \u00b7 Doppler restricted ' + list(data.doppler) + ' (' + data.rows_saved + ' rows skipped)' +
            ' \u00b7 code restricted ' + list(data.code) + ' \u00b7 assisted confirmations ' + list(data.confirmed));
        }
      }
      if (result.configuration_error) line(result.configuration_error);
      if (result.in_progress) line(result.in_progress.name + ' \u00b7 ' + result.in_progress.operation +
        ' started ' + new Date(result.in_progress.started_unix_s * 1000).toLocaleTimeString());
      if (!result.providers?.length && !result.in_progress) line('No active provider status.');
      if (result.updated_unix_s && (!status?.receiver_active || aid?.mode === 'cold' ||
          Date.now() / 1000 - result.updated_unix_s > 15))
        line('Last saved provider status');
      for (const provider of result.providers || []) {
        const details = [provider.protocol, provider.state];
        if (provider.last_attempt_unix_s) {
          details.push(new Date(provider.last_attempt_unix_s * 1000).toLocaleString());
          if (!provider.local) details.push(provider.last_response ? 'server replied' : 'no validated reply');
          if (provider.http_status) details.push('HTTP ' + provider.http_status);
          if (provider.protocol !== 'sntp') details.push(provider.bytes + ' bytes', provider.updates + ' record updates');
          if (provider.protocol === 'ntrip') details.push(provider.rtcm_frames + ' RTCM frames');
          if (provider.next_attempt_unix_s) details.push('next ' + new Date(provider.next_attempt_unix_s * 1000).toLocaleTimeString());
        }
        if (provider.mountpoint) details.push(provider.mountpoint);
        if (provider.cache_reused) details.push("reused cached download");
        if (provider.error) details.push(provider.error);
        if (provider.last_attempt_unix_s && Number.isFinite(provider.latency_ms)) details.push(Math.round(provider.latency_ms) + ' ms');
        if (provider.last_success_unix_s) details.push("last success " + new Date(provider.last_success_unix_s * 1000).toLocaleTimeString());
        if (provider.time_reference) details.push('UTC ±' + provider.time_reference.uncertainty_s.toFixed(3) + ' s');
        line(provider.name + ' · ' + details.join(' · '));
      }
      if (result.valid_orbits)
        line(Object.entries(result.valid_orbits).map(([system, count]) => system + ' ' + count).join(' · ') + ' valid provider ephemerides');
    } catch (error) {
      statusList.textContent = error.message;
    }
  })().finally(() => { assistanceStatusRequest = null; });
  return assistanceStatusRequest;
}
async function loadAssistanceProviders() {
  if (assistanceLoaded || assistanceConfigRequest) return;
  const button = $('saveAssistanceProviders');
  assistanceConfigRequest = api('navigation/providers');
  try {
    $('assistanceProviders').value = JSON.stringify(await assistanceConfigRequest, null, 2);
    assistanceLoaded = true;
    button.disabled = false;
  } catch (error) {
    $('assistanceNotice').textContent = error.message;
  } finally { assistanceConfigRequest = null; }
}
async function saveAssistanceProviders() {
  const button = $('saveAssistanceProviders');
  button.disabled = true;
  try {
    const providers = JSON.parse($('assistanceProviders').value);
    await api('navigation/providers', providers);
    $('assistanceNotice').textContent = 'Provider configuration saved.';
    await refreshAssistanceStatus();
  } catch (error) {
    $('assistanceNotice').textContent = error.message;
  } finally { button.disabled = false; }
}

async function clearNavigationData() {
  if (!editable() || profileConflict ||
      !window.confirm('Clear saved startup navigation data for this receiver profile?')) return;
  httpBusy = true;
  controls();
  try {
    await api('navigation/clear', {revision});
    $('navigationDataNotice').textContent = 'Saved startup navigation data cleared.';
  } catch (error) {
    $('navigationDataNotice').textContent = error.message;
  } finally {
    httpBusy = false;
    controls();
  }
}
async function command(path) {
  httpBusy = true; controls();
  try { const result = await api(path, {revision}); pendingCommand = result.command_id; notice('Command accepted. Waiting for NGene…'); requestStatus(); return true; }
  catch (error) { notice(error.message, true); log(error.message, true); return false; }
  finally { httpBusy = false; controls(); }
}
function requestStatus() {
  // Space requests after receiving the previous reply, even if that request was delayed.
  // Retain explicit requests across this pacing guard so disabling a plot does not wait
  // for the selected display refresh interval before notifying the receiver.
  statusRequestPending=true;
  const now = performance.now();
  if (document.hidden || !connected() || waiting || now-lastRequest < 34 || now-lastResponse < 34) return;
  statusRequestPending=false;waiting = true; lastRequest = performance.now(); socket.send(`status:${diagnosticInterest()}`);
}
function renderStatus(next) {
  status = next;
  recordLiveStatus(next);
  if (pendingCommand && BigInt(next.completed_command_id) >= BigInt(pendingCommand)) pendingCommand = null;
  if (next.monitor_requested && next.monitor_mask !== lastAppliedMonitorMask) {
    lastAppliedMonitorMask = next.monitor_mask;
    analysisChoices.forEach((id, index) => { $(id).checked = Boolean(next.monitor_mask & (1 << index)); });
    resetAnalysis(next.analysis?.config);
  }
  if (!next.monitor_requested) lastAppliedMonitorMask = undefined;
  if (lastRun !== next.run_id) { lastSample = null; lastRun = next.run_id; resetAnalysis(); }
  $('runState').textContent = next.input_ended ? 'End of input' : ({stopped:'Idle', starting:'Starting', running:'Streaming', stopping:'Stopping', error:'Error'})[next.state];
  $('runState').dataset.state = next.state;
  $('runState').className = `state ${next.state}`;
  $('revision').textContent = next.active_revision === '0' ? 'Not started yet' : `RX profile r${next.active_revision}`;
  const source = savedValues['frontend.type'] || '—', fs = Number(savedValues['frontend.sample_rate_hz'] || 0), rf = Number(savedValues['frontend.center_frequency_hz'] || 0);
  const live = next.state === 'running';
  const hardware = live ? next.hardware_frequency_hz || rf : rf;
  const actual = live ? next.actual_sample_rate_hz || fs : fs;
  const replayName = savedValues['replay.path']?.split(/[\\/]/).at(-1);
  const sourceName = source === 'file' && replayName ? 'Recorded I/Q · ' + replayName :
    ({hackrf:'HackRF', rtlsdr:'RTL-SDR', bladerf:'bladeRF', sige:'SiGe', pluto:'ADALM-Pluto', file:'Recorded I/Q'})[source] || source;
  $('streamDescription').textContent = `${sourceName} · RF ${(hardware / 1e9).toFixed(9)} GHz · ${(actual / 1e6).toFixed(6)} MHz${live ? '' : ' (configured)'}`;
  $('processed').textContent = pairs(next.processed_samples); $('windows').textContent = `${pairs(next.windows)} common windows`;
  let rate = null;
  if (lastSample && next.wall_seconds > lastSample.time) rate = Number(BigInt(next.received_samples) - lastSample.samples) / (next.wall_seconds - lastSample.time);
  if (!lastSample || next.wall_seconds !== lastSample.time) lastSample = {samples:BigInt(next.received_samples), time:next.wall_seconds};
  $('rate').textContent = next.state !== 'running' ? '—' : rate === null ? $('rate').textContent : `${(Math.max(0, rate) / 1e6).toFixed(3)} Msps`;
  $('elapsed').textContent = `Elapsed ${duration(next.wall_seconds)}`;
  $('written').textContent = bytes(BigInt(next.written_samples) * (['SC16_Q11','CI16'].includes(next.sample_format)?4n:2n));
  $('recordState').textContent = next.recording_state === 'recording' ? 'Recording active' : `Recording ${next.recording_state}`;
  $('dropped').textContent = pairs(next.known_dropped_samples); $('gaps').textContent = `${pairs(next.gap_events)} gap events`;
  $('inputQueue').textContent = `${pairs(next.input_queued_samples)} pairs`; $('recordQueue').textContent = `${pairs(next.recording_queued_samples)} pairs`;
  $('inputProgress').value = next.ingress_available ? Number(next.ingress_occupancy_percent) : 0;
  $('recordProgress').value = 100 * Number(next.recording_queued_samples) / (Number(savedValues['recording.queue_blocks']) * Number(savedValues['buffer.window_samples']) || 1);
  $('bandwidth').textContent = next.actual_bandwidth_hz ? `${(next.actual_bandwidth_hz / 1e6).toFixed(2)} MHz` : 'Not applicable / not started';
  $('ringHigh').textContent = `${next.ring_high_water} blocks`; $('discarded').textContent = pairs(next.input_discarded_on_stop);
  const queueStatus = (name, queue) => queue
    ? `${name} queue ${queue.used_blocks}/${queue.capacity_blocks} blocks · peak ${queue.high_water_blocks} · drops ${pairs(queue.dropped_samples)} pairs · overflows ${pairs(queue.overflow_events)}`
    : `${name} queue unavailable`;
  $('ingressStatus').textContent = next.common_ingress
    ? [queueStatus('Native', next.native_ingress), queueStatus('Common', next.common_ingress),
      `Transport errors ${pairs(next.transport_errors)}`].join(' · ')
    : next.ingress_available ?
    `${next.ingress_used_blocks}/${next.ingress_capacity_blocks} blocks · ${Number(next.ingress_occupancy_percent).toFixed(1)}% · high-water ${next.ingress_high_water_blocks} · free buffering ${Number(next.ingress_available_ms).toFixed(2)} ms · overflow events ${pairs(next.ingress_overflow_events)} · transport errors ${pairs(next.transport_errors)}` : 'No ingress queue for file replay / receiver stopped.';
  $('deviceIntegrity').textContent=`Device continuity: ${next.device_continuity_state}${next.device_continuity_state==='valid'?` · gaps ${pairs(next.device_gap_events)} · timestamp-derived missing pairs ${pairs(next.device_missing_samples)}`:''}. Hardware-only loss: ${next.hardware_loss_state}. Native format: ${next.native_format}.`;
  $('health').textContent = next.state === 'running' ? (next.known_dropped_samples !== '0' ? 'Losses detected' : 'Streaming') : next.state;
  $('recordBadge').textContent = next.recording_state; $('sessionName').textContent = next.recording_name || 'No recording yet';
  $('sessionSamples').textContent = pairs(next.session_written_samples); $('segments').textContent = next.recording_segments;
  $('outputDirectory').textContent = next.output_directory;
  if (next.message !== lastMessage) { lastMessage = next.message; notice(next.message, !next.command_ok || next.state === 'error', 'receiver'); log(next.message, !next.command_ok || next.state === 'error'); }
  if (next.completed_command_id !== lastCommand) { lastCommand = next.completed_command_id; refreshFiles(); }

  if (!monitoringLanes() && (analysisSnapshot || waveletFrame || waterfallHistory.length)) {
    resetAnalysis(next.analysis?.config);
  }
  if (next.revision !== revision && !dirty && !httpBusy) loadConfig().catch(error => log(error.message, true));
  if (performance.now() - lastFileRefresh > 4000) refreshFiles();
  controls();
  renderAnalysis(next.analysis,next.revision);
}
async function refreshFiles() {
  if (fileBusy || !connected()) return; const fileSession = selectedSession; fileBusy = true; lastFileRefresh = performance.now();
  try {
    const result = await api('files'); if (fileSession !== selectedSession) return; $('files').replaceChildren();
    result.files.sort((a, b) => b.name.localeCompare(a.name));
    for (const file of result.files) {
      const row = document.createElement('tr');
      for (const content of [file.name, bytes(file.bytes), file.closed ? 'Closed' : 'Writing']) { const cell = document.createElement('td'); cell.textContent = content; row.append(cell); }
      const cell = document.createElement('td');
      if (file.closed) { const link = document.createElement('a'); link.textContent = 'Transfer ↓'; link.title = 'Download to the computer running this browser'; link.href = `/api/v1/${sessionPrefix()}files/${encodeURIComponent(file.name)}`; link.download = file.name; cell.append(link); }
      else cell.textContent = '—'; row.append(cell);
      const replayCell = document.createElement('td');
      if (['.cs8','.cu8','.sc16q11','.ci16'].some(ext=>file.name.endsWith(ext))) {
        const play = document.createElement('button'); play.textContent = 'Replay';
        play.disabled = !file.closed || BigInt(file.bytes) === 0n;
        play.title = 'Select this file as the receiver input; stop reception first';
        play.addEventListener('click', async () => {
          try {
            if (!editable()) throw new Error('Stop the receiver before choosing a recorded file.');
            await openReplayPicker(result.directory, `${result.directory}/${file.name}`);
          } catch (error) { notice(error.message, true); }
        }); replayCell.append(play);
      } else replayCell.textContent = '—';
      row.append(replayCell);
      const manage = document.createElement('td'), remove = document.createElement('button');
      remove.className = 'danger delete-file'; remove.textContent = 'Delete'; remove.dataset.filename = file.name;
      remove.disabled = !file.closed || deletingFile; remove.title = file.closed ? 'Delete this file on the receiver' : 'Stop recording before deleting this file';
      remove.addEventListener('click', () => deleteFile(file.name, result.directory, result.revision)); manage.append(remove); row.append(manage); $('files').append(row);
    }
    if (!result.files.length) { const row = document.createElement('tr'), cell = document.createElement('td'); cell.colSpan = 6; cell.className = 'empty-table'; cell.textContent = 'No recordings yet. Start the receiver, then start recording.'; row.append(cell); $('files').append(row); }
    $('fileNote').textContent = result.truncated ? 'Showing at most 200 files. All recordings remain on the receiver disk.' : 'Closed means no longer being written. Check capture metadata for completion and gap information.';
  } catch (error) { log(`File list: ${error.message}`, true); }
  finally { fileBusy = false; }
}
/** Delete the explicitly confirmed closed file; server validates directory revision and active recording. */
async function deleteFile(name, directory, fileRevision) {
  if (deletingFile) return;
  const dialog = $('deleteFileDialog'); $('deleteFileName').textContent = name; $('deleteFileDirectory').textContent = directory;
  deletingFile = true;
  // Resolve the user's action synchronously; a queued close event from an earlier
  // dialog must not cancel a newly opened confirmation.
  const choice = await new Promise(resolve => {
    const finish = value => {
      dialog.removeEventListener('submit', submit);
      dialog.removeEventListener('cancel', cancel);
      dialog.close(value); resolve(value);
    };
    const submit = event => { event.preventDefault(); finish(event.submitter?.value || 'cancel'); };
    const cancel = event => { event.preventDefault(); finish('cancel'); };
    dialog.addEventListener('submit', submit); dialog.addEventListener('cancel', cancel);
    dialog.showModal();
  });
  if (choice !== 'delete') { deletingFile = false; return; }
  document.querySelectorAll('.delete-file').forEach(button => button.disabled = true);
  try { await api('files/delete', {name, revision: fileRevision}); notice(`Deleted ${name} from the receiver.`); log(`File deleted: ${name}`); }
  catch (error) { notice(error.message, true); log(`Delete: ${error.message}`, true); }
  finally { deletingFile = false; await refreshFiles(); }
}
/** Sample the existing browser status stream without starting radio, disk or analysis work. */
const liveStatusKeys = [
  'run_id', 'revision', 'active_revision', 'receiver_generation', 'completed_command_id',
  'state', 'input_ended', 'receiver_active', 'receiver_error', 'monitor_active_mask',
  'recording_state', 'recording_name', 'message', 'wall_seconds', 'hardware_frequency_hz',
  'signal_frequency_hz', 'digital_if_hz', 'actual_sample_rate_hz', 'actual_bandwidth_hz',
  'sample_format', 'native_format', 'adc_bits', 'first_transfer_samples', 'first_transfer_seconds',
  'received_samples', 'processed_samples', 'gap_events', 'known_dropped_samples',
  'input_queued_samples', 'input_discarded_on_stop', 'ring_high_water', 'native_ingress',
  'common_ingress', 'ingress_overflow_events', 'transport_errors', 'device_continuity_state',
  'device_gap_events', 'device_missing_samples', 'hardware_loss_state', 'hardware_lost_samples',
  'session_written_samples', 'recording_queued_samples', 'recording_segments'
];
const liveChannelKeys = [
  'channel_id', 'prn', 'constellation', 'gps_signal', 'state', 'pll', 'tow_valid',
  'ephemeris_valid', 'epoch', 'end_sample', 'cn0_db_hz', 'doppler_hz', 'code_delay_chips'
];
const livePvtKeys = [
  'state', 'current', 'code_qualified', 'locked', 'timed', 'satellites',
  'sample', 'submitted_sample', 'motion_inconsistent'
];

function liveFields(source, keys) {
  return Object.fromEntries(keys.filter(key => Object.hasOwn(source, key)).map(key => [key, source[key]]));
}

function updateLiveLogControls() {
  const count = liveLog?.timeline.length ?? 0;
  $('toggleLiveLog').disabled = !liveLogActive && (!connected() || !status || count >= liveLogLimit);
  $('toggleLiveLog').textContent = liveLogActive ? 'Stop live log' : count ? 'Resume live log' : 'Start live log';
  $('downloadLiveLog').disabled = count === 0;
  const message = count >= liveLogLimit ? 'Log capacity reached. Download the JSON before reloading.'
    : liveLogActive ? `Logging in this tab · ${count} entries. Keep the tab visible.`
    : count ? `${count} entries ready to download.` : 'Start before starting RX. Keep this tab visible during the test.';
  if ($('liveLogStatus').textContent !== message) $('liveLogStatus').textContent = message;
}

function appendLiveLog(entry) {
  if (!liveLogActive) return;
  liveLog.timeline.push({utc: new Date().toISOString(), service: logService, ...entry});
  if (liveLog.timeline.length >= liveLogLimit) liveLogActive = false;
  updateLiveLogControls();
}

function recordLiveStatus(snapshot) {
  if (!liveLogActive) return;
  const now = performance.now();
  const state = [snapshot.run_id, snapshot.revision, snapshot.state, snapshot.completed_command_id,
    snapshot.receiver_active, snapshot.receiver_error, snapshot.monitor_active_mask,
    snapshot.recording_state, snapshot.message].join('|');
  if (now - lastLiveSample < 1000 && state === lastLiveState) return;
  lastLiveSample = now;
  lastLiveState = state;
  if (!liveLog.services.some(service => service.id === logService)) {
    liveLog.services.push({id: logService, ...liveFields(capabilities, [
      'version', 'os', 'architecture', 'fft_backend', 'hackrf_rx_backend', 'hackrf_usb_queue_depth'
    ])});
  }
  if (snapshot.revision === revision && !liveLog.profiles.some(profile =>
    profile.service === logService && profile.revision === revision)) {
    liveLog.profiles.push({service: logService, revision, ini: toIni(savedValues)});
  }
  const sample = liveFields(snapshot, liveStatusKeys);
  sample.tracking = (snapshot.tracking ?? []).filter(channel => channel.active || channel.prn)
    .map(channel => liveFields(channel, liveChannelKeys));
  sample.pvt = liveFields(snapshot.pvt ?? {}, livePvtKeys);
  appendLiveLog({sample});
}

function quiesceConsole() {
  serviceRequests.abort();
  pendingTelemetry = null;
  $('files').inert = true;
  waiting = false;
  statusRequestPending = false;
  pendingCommand = null;
  $('connection').classList.remove('online');
  controls();
}
function suspendForTerminalShutdown() {
  terminalShutdown = true;
  quitting = true;
  quiesceConsole();
  $('connection').textContent = 'Suspended';
  $('connection').classList.remove('online');
  notice('Receiver closed from the terminal. This console is suspended. Restart NGene and select Reconnect.', false, 'connection');
  log('Receiver announced terminal shutdown.');
  socket?.close(1000, 'service stopping');
}
let connecting = false;
let reconnectTimer = null;

/** A transient telemetry disconnect keeps the profile and command session alive. */
function retryConnection() {
  if (quitting || document.hidden || reconnectTimer !== null) return;
  reconnectTimer = setTimeout(() => {
    reconnectTimer = null;
    connect();
  }, 1000);
}
async function connect() {
  if (quitting || document.hidden || connecting || socket) return;
  connecting = true;
  try {
    capabilities = await api('bootstrap');
    if (token !== capabilities.token) {
      if (token) pendingCommand = null;
      ++logService;
      lastLiveState = '';
    }
    token = capabilities.token;
    if (quitting || document.hidden) return;
    $('platform').textContent = `${capabilities.os} / ${capabilities.architecture}`;
    $('version').textContent = `v${capabilities.version}`;
    if (!moduleForm) {
      moduleForm = moduleParameters(await api('module-schema'));
      fields.push(...moduleForm.fields);
      receiverConfiguration = createReceiverConfiguration($('gnssSettings'), moduleForm.references);
    }
    await loadConfig();
    if (quitting || document.hidden) return;
    const link = new WebSocket(`${location.protocol === 'https:' ? 'wss:' : 'ws:'}//${location.host}/api/v1/events?token=${encodeURIComponent(token)}`);
    status = null;
    socket = link;
    const handshake = setTimeout(() => link.close(), 4000);
    link.onopen = () => {
      clearTimeout(handshake);
      if (socket !== link || quitting) return;
      lastRequest = lastResponse = -Infinity;
      waiting = false;
      terminalShutdown = false;
      $('connection').textContent = 'Connected';
      $('connection').classList.add('online');
      $('files').inert = false;
      notice('Connected to NGene.', false, 'connection');
      log('Connected to NGene.');
      appendLiveLog({event:'telemetry_connected'});
      controls();
      requestStatus();
      refreshFiles();
    };
    link.onmessage = event => {
      if (socket !== link || quitting) return;
      waiting = false;
      lastResponse = performance.now();
      try {
        const message = JSON.parse(event.data);
        if (message?.event === 'service_stopping' && message.source === 'terminal') {
          suspendForTerminalShutdown();
          return;
        }
        pendingTelemetry = message;
        if (!renderPending) {
          renderPending = true;
          requestAnimationFrame(() => {
            renderPending = false;
            const latest = pendingTelemetry;
            pendingTelemetry = null;
            if (latest && connected()) renderStatus(latest);
          });
        }
      } catch (error) {
        log(`Invalid telemetry: ${error.message}`, true);
      }
    };
    link.onclose = () => {
      clearTimeout(handshake);
      if (socket !== link) return;
      socket = null;
      waiting = false;
      pendingTelemetry = null;
      $('connection').classList.remove('online');
      $('connection').textContent = terminalShutdown ? 'Suspended' : quitting ? 'Service closed' : 'Disconnected';
      appendLiveLog({event: terminalShutdown ? 'service_stopped' : 'telemetry_disconnected'});
      controls();
      if (!quitting) {
        notice('Telemetry connection interrupted. Reconnecting?', false, 'connection');
        retryConnection();
      }
    };
    link.onerror = () => link.close();
  } catch (error) {
    if (terminalShutdown) {
      suspendForTerminalShutdown();
      notice(error.message + ' Restart NGene and select Reconnect.', true, 'connection');
    } else if (!quitting) {
      $('connection').textContent = 'Disconnected';
      notice(error.message, true, 'connection');
      controls();
      retryConnection();
    }
  } finally {
    connecting = false;
  }
}

/** Resume an idle or interrupted connection without refreshing the profile page. */
function resumeTelemetry() {
  if (quitting || document.hidden) return;
  if (!socket) {
    connect();
  } else if (waiting && performance.now() - lastRequest > 4000) {
    socket.close();
  } else {
    requestStatus();
  }
}
const analysisFields = [
  ['spectrum_enabled','Spectrum enabled',['true','false']],
  ['histogram_enabled','Histogram enabled',['true','false']],
  ['fft_mode','Spectrum FFT arithmetic',['float','integer_precise','integer_scaled']],
  ['fft_size','FFT size',[256,512,1024,2048,4096,8192,16384,32768,65536]],
  ['window','Window',['rectangular','hann','hamming','blackman','blackman_harris']],
  ['overlap_percent','FFT overlap (%)',null,0,99,1],
  ['averages','Welch segments',null,1,64,1],
  ['update_hz','Spectrum rate limit (Hz)',null,0.1,30,0.1],
  ['units','Spectrum units',['dbfs_bin','dbfs_hz']],
  ['temporal','Temporal power averaging',['none','mean','ema']],
  ['temporal_frames','Temporal mean frames',null,1,16,1],
  ['smoothing_alpha','EMA newest-frame coefficient',null,0.001,1,0.001],
  ['histogram_update_hz','Histogram rate limit (Hz)',null,0.1,30,0.1],
  ['histogram_pairs','Pairs per histogram',null,1024,262144,1],
  ['histogram_bins','Histogram bins',[16,32,64,128,256]]
];
let analysisDirty=false, analysisSnapshot=null, analysisSequence='0', analysisRevision='', waterfallHistory=[];
let waterfallTime=-Infinity, skippedDisplay=0, rejectedFrames=0, histogramSequence='', analysisConfig=null;
let waterfallAnimationFrame=0;
const waterfallScrollDuration=180;
const waterfallScroll=createWaterfallScroll(waterfallScrollDuration);
let initialDisplayFit=false, displayRangeTouched=false;
let analysisConfigRevision='0', plotConfigBusy=false, lastSpectrumComputation=null;
const plotIds=['spectrum','waterfall','waterfall3D'];
const waveletIds=['scalogram','scalogram3D'];
const waveletToggle=id=>$('show'+id[0].toUpperCase()+id.slice(1));
const hasWavelet=()=>waveletIds.some(id=>waveletToggle(id).checked);
let waveletFrame=null,waveletIdentity='';
const waveletBitmap=document.createElement('canvas');
const waveletRelief={bitmap:document.createElement('canvas'),renderer:null};
const scalogramSnapshotRelief={bitmap:document.createElement('canvas'),renderer:null};

function acceptWavelet(frame,revision){
  if(!frame?.dbfs?.length||!(frame.sample_rate_hz>0))return;
  const identity=[status.run_id,revision,frame.epoch,frame.sequence].join(':');
  const updateLive=!paused && (diagnosticMask()&4) && identity!==waveletIdentity;
  const takeSnapshot=scalogramCapture?.after != null && BigInt(frame.sequence)>scalogramCapture.after;
  if(!updateLive && !takeSnapshot)return;
  // The relief renderer uses the first and last column's identity to invalidate its cached mesh.
  const columns=frame.dbfs.map(values=>({values,sequence:identity})),rate=frame.sample_rate_hz;
  const times=columns.map((_,index)=>Math.round(frame.first_offset+
    index*(frame.last_offset-frame.first_offset)/(columns.length-1)));
  const half=columns[0].values.length/2;
  const frequencies=columns[0].values.map((_,scale)=>{
    const band=scale>=half?scale-half:half-1-scale;
    const low = (frame.low_percent ?? 1.5625) / 100;
    const high = (frame.high_percent ?? 25) / 100;
    return (scale>=half?1:-1)*rate*low*(high/low)**(band/(half-1));
  });
  const result={columns,times,rate,frequencies,family:frame.family || 'morlet',
    order:frame.order,gamma:frame.gamma,firstSample:frame.first_sample,sequence:frame.sequence};
  if(takeSnapshot) publishScalogramSnapshot(result);
  if(updateLive){
    waveletFrame=result;
    waveletIdentity=identity;
    drawWavelets();
  }
}

function drawWaveletPlot(id, frame, lo, hi, relief){
  const area=surface(id);
  if(!area)return false;
  const {ctx,left,top,bottom}=area,right=area.right-42;
  if(!frame){
    delete $(id).dataset.wavelet;
    ctx.fillStyle='#8fa6ba';ctx.fillText('Waiting for I/Q',left,top+20);
    return false;
  }
  const {columns,times,rate,frequencies}=frame;
  const width=right-left,height=bottom-top;
  if(width<=0 || height<=0)return false;
  let projection;
  if(relief){
    try{
      relief.renderer??=createWaterfallSurface(relief.bitmap);
      const geometry=relief.renderer.draw([...columns].reverse(),frequencies.length,columns.length,
        lo,hi,Math.max(1,Math.round(width)),Math.max(1,Math.round(height)));
      projection=geometry.projection;
      ctx.drawImage(relief.bitmap,left,top,width,height);
    }catch(error){
      delete $(id).dataset.wavelet;
      ctx.fillStyle='#ffb4b8';ctx.fillText(error.message,left,top+20);
      return false;
    }
  }else{
    waveletBitmap.width=columns.length;waveletBitmap.height=frequencies.length;
    const bitmap=waveletBitmap.getContext('2d'),image=bitmap.createImageData(columns.length,frequencies.length);
    for(let col=0;col<columns.length;col++)for(let row=0;row<frequencies.length;row++){
      const level=Math.max(0,Math.min(255,Math.round(255*(columns[col].values[row]-lo)/(hi-lo))));
      const offset=4*((frequencies.length-1-row)*columns.length+col);
      image.data.set(waterfallPalette[level],offset);
      image.data[offset+3]=255;
    }
    bitmap.putImageData(image,0,0);
    ctx.imageSmoothingEnabled=false;
    ctx.drawImage(waveletBitmap,left,top,width,height);
  }
  $(id).dataset.wavelet=frame.family;
  drawColourBar({...area,right},projection?reliefPalette:waterfallPalette,lo,hi,true);
  ctx.fillStyle='#a5bbce';
  ctx.textAlign='left';
  ctx.fillText('I/Q kHz',left,top-4);
  ctx.textAlign='right';
  const half = frequencies.length / 2;
  const middle = Math.floor((half - 1) / 2);
  for(const index of [0,middle,half-1,half,frequencies.length-1-middle,frequencies.length-1]){
    const axis=2*index/(frequencies.length-1)-1;
    const y=projection
      ? top+(1-projectSurfacePoint(axis,0,1,{matrix:projection}).y)*height/2
      : bottom-(index+0.5)/frequencies.length*height;
    const khz=frequencies[index]/1000;
    ctx.fillText(khz.toFixed(Math.abs(khz)>=100?0:Math.abs(khz)>=1?1:2),left-7,y+4);
  }
  const milliseconds=times.at(-1)/rate>=0.001;
  const ticks=width<360?2:4;
  for(let i=0;i<=ticks;i++){
    const column=Math.round(i*(times.length-1)/ticks);
    const position=projection?column/(times.length-1):(column+0.5)/times.length;
    const time=times[column]*(milliseconds?1e3:1e6)/rate;
    ctx.textAlign=i===0?'left':i===ticks?'right':'center';
    ctx.fillText(time.toFixed(milliseconds?2:1)+(milliseconds?' ms':' µs'),left+position*width,bottom+18);
  }
  return true;
}

function drawWavelets(){
  if(!(diagnosticMask()&4))return;
  const lo = waveletDbMin.valueAsNumber, hi = waveletDbMax.valueAsNumber;
  if (!(lo < hi)) return;
  const family = waveletFrame?.family ?? analysisConfig?.wavelet_family ?? 'morlet';
  const order = waveletFrame?.order ?? analysisConfig?.wavelet_order ?? 4;
  for(const id of waveletIds){
    if(!waveletToggle(id).checked)continue;
    $(id+'Body').querySelector('[data-wavelet-family]').textContent = waveletLabel(family, order,
      waveletFrame?.gamma ?? analysisConfig?.wavelet_morse_gamma);
    drawWaveletPlot(id, waveletFrame, lo, hi, id==='scalogram3D' ? waveletRelief : null);
  }
}
const plotToggle=id=>$(id==='spectrum'?'showSpectrum':id==='waterfall'?'showWaterfall':'showWaterfall3D');
const plotSelection=()=>Object.fromEntries(plotIds.map(id=>[id,plotToggle(id).checked]));
const anyPlotEnabled=()=>plotIds.some(id=>plotToggle(id).checked);
let previousPlotSelection=plotSelection();
const plotWork={spectrum:0,waterfall:0,waterfall3D:0};
let waterfall3DRender={mode:'3d',style:'mesh',rows:0,columns:0};
function diagnosticVisibility(){return document.hidden||activeWorkspaceView!=='rf'?0:(anyPlotEnabled()?1:0)|($('showHistogram').checked?2:0)|(hasWavelet()?4:0);}
const usesWorkspaceLanes = () => !status || status.modular || status.run_id === '0';
function diagnosticEnabled(name){if(usesWorkspaceLanes())return true;const value=analysisConfig?.[name]??savedValues[analysisProfileKey(name)];return value!==false&&value!=='false';}
function plotEnabled(id){return diagnosticEnabled('spectrum_enabled')&&plotToggle(id).checked;}
function syncPlotVisibility(){
  const computation=diagnosticEnabled('spectrum_enabled');
  if(!plotConfigBusy&&computation!==lastSpectrumComputation){
    if(!computation){
      if(anyPlotEnabled())previousPlotSelection=plotSelection();
      for(const id of plotIds)plotToggle(id).checked=false;
    }else if(lastSpectrumComputation===false&&!anyPlotEnabled()){
      for(const id of plotIds)plotToggle(id).checked=previousPlotSelection[id];
    }
    lastSpectrumComputation=computation;
  }
  const lanes = monitoringLanes();
  for(const id of ['spectrum','waterfall','waterfall3D']){
    const enabled=Boolean(lanes & 1) && plotEnabled(id),message=$(`${id}Disabled`);
    $(`${id}Body`).classList.toggle('hidden',!enabled);
    message.classList.toggle('hidden',enabled);
    const text = !lanes ? 'Signal monitoring is off.'
      : !(lanes & 1) ? 'Enable Spectrum / PSD under Analyses to run.'
      : computation ? `${id==='spectrum'?'Spectrum':'Waterfall'} disabled.`
      : 'Enable Spectrum / PSD in Analysis settings to make spectral data available.';
    if(message.textContent!==text)message.textContent=text;
  }
}
function monitoringLanes() {
  if (!connected() || status?.state !== 'running') return 0;
  return status.modular ? (status.monitor_requested ? status.monitor_active_mask : 0) : 7;
}

function diagnosticMask(){
  const visible=diagnosticVisibility() & monitoringLanes();
  return (visible&1&&diagnosticEnabled('spectrum_enabled')?1:0)|(visible&2&&diagnosticEnabled('histogram_enabled')?2:0)|(visible&4);
}
function diagnosticInterest(){
  const snapshotInterest = scalogramCapture?.after != null && scalogramSnapshotEnabled() ? 4 : 0;
  return (paused ? 0 : diagnosticMask()) | snapshotInterest;
}
/** Apply current server settings without replacing unrelated profile or diagnostic drafts. */
function analysisProfileKey(name){return name==='fft_mode'?'dsp.spectrum_fft':`analysis.${name}`;}
function acceptAnalysisConfig(result){
  const iniDraft=$('iniEditor').value,customIni=iniDraft!==toIni(values);
  revision=result.revision;analysisConfigRevision=revision;
  for(const [name,value] of Object.entries(result.analysis)){
    const key=analysisProfileKey(name),previous=savedValues[key],next=String(value),input=$(`analysis_${name}`);
    if(name==='spectrum_enabled'||values[key]===previous)values[key]=next;
    if(input&&(name==='spectrum_enabled'||input.value===previous))input.value=next;
    savedValues[key]=next;
  }
  analysisDirty=analysisFields.some(([name])=>$(`analysis_${name}`)?.value!==savedValues[analysisProfileKey(name)]);
  analysisErrors.delete('spectrum_enabled');fieldFeedback($('analysis_spectrum_enabled'),'');
  dirtyState(true);if(customIni)$('iniEditor').value=iniDraft;resetAnalysis(result.analysis);
}
async function changePlotEnabled(event){
  const id=plotIds.find(id=>plotToggle(id)===event.target),selection=plotSelection();
  const before={...selection,[id]:!event.target.checked};
  const previousSelection={...previousPlotSelection},enabled=Object.values(selection).some(Boolean);
  if(enabled)previousPlotSelection={...selection};
  $('plotNotice').classList.add('hidden');
  syncPlotVisibility();schedulePlotDraw();requestStatus();
  if(!status || status.run_id === '0' || status.modular || enabled === diagnosticEnabled('spectrum_enabled'))return;
  plotConfigBusy=true;httpBusy=true;controls();
  try{
    // The endpoint accepts a complete analysis configuration. Use applied server
    // settings rather than sending any unsaved form fields with this one toggle.
    const current=await api('analysis/config');
    const result=current.analysis.spectrum_enabled===enabled?current:await api('analysis/config',{revision:current.revision,...current.analysis,spectrum_enabled:enabled});
    acceptAnalysisConfig(result);
    log(`Spectrum FFT computation ${enabled?'enabled':'disabled'} for this session.`);
  }catch(error){
    for(const id of plotIds)plotToggle(id).checked=before[id];previousPlotSelection=previousSelection;
    $('plotNotice').textContent=`Cannot change FFT computation: ${error.message}`;$('plotNotice').classList.remove('hidden');
    log(error.message,true);
  }finally{plotConfigBusy=false;httpBusy=false;syncPlotVisibility();controls();requestStatus();}
}
function buildAnalysisForm() {
  syncZoomControls();
  syncWaveletControls();
  $('analysisForm').noValidate = true;
  analysisErrors.clear(); analysisTouched.clear(); analysisValidationRequested = false;
  setAnalysisNotice(analysisHelp);
  $('analysisFields').replaceChildren();
  for (const [name,title,options,min,max,step] of analysisFields) {
    const label=document.createElement('label');label.className='field';
    const span=document.createElement('span');span.textContent=title;label.append(span);
    const input=document.createElement(options?'select':'input');input.id=`analysis_${name}`;input.name=name;
    if(options)for(const value of options){const option=document.createElement('option');option.value=String(value);option.textContent=String(value);input.append(option);}
    else {input.type='number';input.min=min;input.max=max;input.step=step;}
    input.value=savedValues[analysisProfileKey(name)] ?? '';input.addEventListener('input',()=>{analysisDirty=true;setAnalysisNotice(analysisHelp);refreshAnalysisErrors();});
    input.addEventListener('blur',()=>{analysisTouched.add(name);refreshAnalysisErrors();});label.append(input);attachFieldFeedback(input,label);
    parameterHelp(input, analysisProfileKey(name), analysisParameterHelp[name], label);
    $('analysisFields').append(label);
  }
  syncPlotVisibility();controls();
}
function setAnalysisNotice(message, error = false) {
  const node = $('analysisNotice');
  if (node.textContent !== message) node.textContent = message;
  node.classList.toggle('error', error); node.setAttribute('role', 'status'); node.setAttribute('aria-live', 'polite');
}
function refreshAnalysisErrors(force = false) {
  if (force) analysisValidationRequested = true;
  for (const [name,title,options] of analysisFields) {
    const input = $(`analysis_${name}`);
    if (analysisValidationRequested || analysisTouched.has(name)) {
      const message = options ? (input.value ? '' : `${title}: choose a value.`) : numericFieldError(input,title,true,input.step==='1');
      if (message) analysisErrors.set(name,message); else analysisErrors.delete(name);
    }
    fieldFeedback(input,analysisErrors.get(name)||'');
  }
  const first = analysisErrors.values().next().value;
  if (first) setAnalysisNotice(first,true);
  return analysisErrors.size===0;
}
function showView(configuration) {
  receiverWorkspace?.setView(typeof configuration === 'string' ? configuration : configuration ? 'setup' : 'rf');
}
$('analysisForm').addEventListener('submit',async event=>{
  event.preventDefault();
  if(!refreshAnalysisErrors(true)){ $(`analysis_${analysisErrors.keys().next().value}`).focus();return; }
  const body={revision,
    zoom_factor:Number(savedValues['analysis.zoom_factor'] ?? 1),
    zoom_offset_hz:Number(savedValues['analysis.zoom_offset_hz'] ?? 0),
    ...waveletParameters(false)};
  for (const name of ['spectrum_source','histogram_source']) {
    if (savedValues[analysisProfileKey(name)]) body[name]=savedValues[analysisProfileKey(name)];
  }
  for(const [name] of analysisFields){const value=$(`analysis_${name}`).value;body[name]=name.endsWith('_enabled')?value==='true':['fft_mode','window','temporal','units','spectrum_source','histogram_source'].includes(name)?value:Number(value);}
  const requestedAverages = body.averages;
  if (body.zoom_factor > 1) body.averages = fitSpectrumAverages(body, body.zoom_factor);
  httpBusy=true;controls();
  try {
    const result=await api('analysis/config',body);revision=result.revision;
    $('analysis_averages').value = result.analysis.averages;analysisConfigRevision=revision;
    for(const [name,value] of Object.entries(result.analysis)){savedValues[analysisProfileKey(name)]=String(value);values[analysisProfileKey(name)]=String(value);}
    analysisDirty=false;syncZoomControls();dirtyState(true);resetAnalysis(result.analysis);
    const adjusted = body.averages < requestedAverages ? 'Welch segments adjusted to ' + body.averages + ' for this zoom. ' : '';
    setAnalysisNotice(adjusted + 'Applied to this session. Use Apply & save in Receiver configuration while stopped to persist the full profile.');
    log('Analysis parameters applied without restarting the receiver.');requestStatus();
  } catch(error){setAnalysisNotice(error.message,true);log(error.message,true);}
  finally{httpBusy=false;controls();}
});
function resetAnalysis(config=null){waveletFrame=null;waveletIdentity='';analysisSnapshot=null;analysisConfig=config;analysisSequence='0';histogramSequence='';analysisRevision='';waterfallHistory=[];waterfallTime=-Infinity;waterfallScroll.reset();skippedDisplay=0;rejectedFrames=0;$('spectrumInfo').textContent='Waiting for an analysis burst';$('spectrumPeak').textContent='';syncPlotVisibility();drawAnalysis();}
function psdIntegrity(a){
  if(!Array.isArray(a.dbfs)||a.dbfs.length>1024||a.dbfs.length!==Math.min(a.fft_size,1024))return false;
  let hash=2166136261,sum=0,min=Infinity,max=-Infinity;
  for(const x of a.dbfs){
    if(!Number.isFinite(x)||x < -1000||x > 1000)return false;
    sum+=x;min=Math.min(min,x);max=Math.max(max,x);
    let word=Math.floor(x*1000+0.5)>>>0;
    for(let j=0;j<4;j++){hash=Math.imul(hash^(word&255),16777619)>>>0;word>>>=8;}
  }
  return a.integrity_ok&&a.nan_count===0&&a.inf_count===0&&hash===a.checksum&&hash===a.telemetry_checksum&&
    Math.abs(min-a.min)<0.00001&&Math.abs(max-a.max)<0.00001&&Math.abs(sum/a.dbfs.length-a.mean)<0.00001;
}
function renderAnalysis(a,configRevision=null){
  if(!a||plotConfigBusy||configRevision!==null&&BigInt(configRevision)<BigInt(analysisConfigRevision))return;
  if(configRevision!==null)analysisConfigRevision=configRevision;
  analysisConfig=a.config;
  syncPlotVisibility();
  for (const id of ['analysis_spectrum_enabled', 'analysis_histogram_enabled']) {
    $(id)?.closest('.field')?.classList.toggle('hidden', usesWorkspaceLanes());
  }
  acceptWavelet(a.wavelet,a.revision);
  if(paused || status?.modular && (!status.monitor_requested || status.state !== 'running'))return;
  const mask=diagnosticMask();
  if(!mask)return;
  if(a.sequence==='0'){if(analysisSequence!=='0')resetAnalysis(a.config);return;}
  if(a.revision!==analysisRevision){waterfallHistory=[];waterfallTime=-Infinity;waterfallScroll.reset();analysisSequence='0';histogramSequence='';analysisRevision=a.revision;}
  const incoming=a.sequence_id||'0';
  const spectrumChanged=Boolean(mask&1)&&incoming!==analysisSequence&&a.dbfs.length>0;
  const histogramIncoming=a.histogram_sequence??`${a.histogram_first_sample}:${a.histogram_count}`;
  const histogramChanged=Boolean(mask&2)&&histogramIncoming!==histogramSequence;
  let waterfallChanged=false,waterfall3DChanged=false;
  if(spectrumChanged){
    if(BigInt(incoming)<BigInt(analysisSequence)||!psdIntegrity(a)){
      rejectedFrames++;$('frameIntegrity').textContent=`Rejected invalid/stale PSD: ${rejectedFrames}`;return;
    }
    if(!initialDisplayFit&&!displayRangeTouched){
      const sorted=[...a.dbfs].sort((x,y)=>x-y),middle=sorted[Math.floor(sorted.length/2)];
      const centre=Math.floor(middle/5)*5,half=Math.max(20,Math.ceil((a.max-centre+5)/5)*5);
      for(const id of ['dbMin','colourMin'])$(id).value=Math.max(-250,centre-half);
      for(const id of ['dbMax','colourMax'])$(id).value=Math.min(100,centre+half);
      initialDisplayFit=true;
    }
  }
  if(!spectrumChanged&&!histogramChanged)return;
  if(spectrumChanged){
    if(analysisSequence!=='0')skippedDisplay+=Number(BigInt(incoming)-BigInt(analysisSequence)-1n);
    analysisSequence=incoming;
    if((plotEnabled('waterfall')||plotEnabled('waterfall3D'))&&a.produced_seconds-waterfallTime>=1/Math.max(0.1,Math.min(30,Number($('waterfallRate').value)))){
      waterfallHistory.unshift({values:Object.freeze([...a.dbfs]),first:a.first_sample,epoch:a.epoch,sequence:incoming,produced:a.produced_seconds});
      waterfallHistory.length=Math.min(waterfallHistory.length,historyRows());waterfallTime=a.produced_seconds;
      waterfallScroll.push(performance.now());
      waterfallChanged=true;waterfall3DChanged=true;
    }
  }

  analysisSnapshot={...a,dbfs:spectrumChanged?[...a.dbfs]:(analysisSnapshot?.dbfs||[]),
    histogram_i:histogramChanged?a.histogram_i:(analysisSnapshot?.histogram_i||[]),histogram_q:histogramChanged?a.histogram_q:(analysisSnapshot?.histogram_q||[])};
  const unit=a.config.units==='dbfs_hz'?'dBFS/Hz':'dBFS/bin';
  if(spectrumChanged){
    const mode = a.config?.fft_mode || 'integer_scaled';
    const backend = mode === 'integer_scaled' ? ' ? ' + (a.backend || 'Q14') : '';
    const zoomLabel = a.config?.zoom_factor > 1 ? ' ? Zoom ?' + a.config.zoom_factor : '';
    $('fftBackend').textContent = mode + backend + zoomLabel;
    if (a.config.zoom_factor > 1) {
      const usableKHz = (0.8 * a.sample_rate_hz / a.config.zoom_factor / 1000).toFixed(2);
      zoomStatus.textContent = 'Usable span ' + usableKHz + ' kHz. Shaded edges show the filter transition.' +
        (a.config.units === 'dbfs_bin' ? ' Compare noise levels in dBFS/Hz.' : '');
    }
    if(plotEnabled('spectrum')){
    $('spectrumInfo').textContent=`${a.fft_size}-point FFT · Δf ${a.bin_hz.toFixed(2)} Hz · ENBW ${a.enbw_hz.toFixed(2)} Hz · ${a.config.window} · ${a.config.averages} Welch segments · after fixed DC removal`;
    const zoomFactor = a.config.zoom_factor || 1;
    const transitionPeak = zoomFactor > 1 && Math.abs(a.peak_hz - a.config.zoom_offset_hz) > 0.4 * a.sample_rate_hz / zoomFactor;
    $('spectrumPeak').textContent=`${transitionPeak ? 'Transition peak (alias possible)' : 'Peak'} ${displayFrequency(a.peak_hz).toFixed(4)} ${frequencyUnit()} · ${a.peak_dbfs.toFixed(1)} ${unit}`;
    }
    $('frameIntegrity').textContent=`PSD #${incoming} · produced ${a.produced_seconds.toFixed(3)} s · min/max/mean ${a.min.toFixed(2)} / ${a.max.toFixed(2)} / ${a.mean.toFixed(2)} · NaN/Inf ${a.nan_count}/${a.inf_count} · hash ${a.checksum.toString(16)} · rejected ${rejectedFrames}`;
    const offset=waterfallScroll.offset(performance.now());
    drawSpectrum();if(waterfallChanged)drawWaterfall(offset);if(waterfall3DChanged)drawWaterfall3D(offset);if(waterfallChanged||waterfall3DChanged)animateWaterfallScroll();
  }
  if(histogramChanged){
    histogramSequence=histogramIncoming;
    $('histogramInfo').textContent=a.histogram_count?`${pairs(a.histogram_count)} pairs · ${a.histogram_i.length} bins · after fixed DC removal`:'Histogram disabled / waiting';
    for(const [id,t] of [['statsI',a.stats_i],['statsQ',a.stats_q]]){
      const dl=document.createElement('dl');
      for(const [label,value] of [['Mean',t.mean],['Std',t.std],['RMS',t.rms],['Min',t.min],['Max',t.max],['Clipping / rail count',t.clipping_count],['Zero count',t.zero_count]]){
        const div=document.createElement('div'),dt=document.createElement('dt'),dd=document.createElement('dd');dt.textContent=label;dd.textContent=Number.isInteger(value)?pairs(value):value.toFixed(4);div.append(dt,dd);dl.append(div);
      }$(id).replaceChildren(dl);
    }
    $('dcMagnitude').textContent=`Fixed DC offset: I ${a.removed_dc_i ?? 0}, Q ${a.removed_dc_q ?? 0} counts · estimated from ${pairs(a.dc_estimate_pairs ?? 0)} pairs · residual DC ${a.dc_magnitude.toFixed(4)} counts · histogram sample ${a.histogram_first_sample} · age ${a.histogram_age_seconds.toFixed(2)} s`;
    $('histogramRails').textContent=`Input stream rail counts, before DC removal: I ${pairs(a.clipped_i)} · Q ${pairs(a.clipped_q)}`;
    drawHistogram('histogramI',analysisSnapshot.histogram_i,'#39d5b0');drawHistogram('histogramQ',analysisSnapshot.histogram_q,'#62a6ff');
  }
  $('analysisCost').textContent=`Worker ${a.compute_ms.toFixed(2)} ms · ${a.sample_backend} · skipped bursts ${a.skipped_bursts} · contended blocks ${a.contention_blocks}`;
}
function historyRows(){return Math.max(32,Math.min(2048,Math.floor(Number($('waterfallRows').value)||128)));}
function frequencyUnit(){return $('frequencyReference').value==='rf'?'MHz':'kHz';}
function displayFrequency(bin){const ref=$('frequencyReference').value,hardware=status?.hardware_frequency_hz||Number(savedValues['frontend.center_frequency_hz'])||0,di=status?.digital_if_hz||0;return ref==='rf'?(hardware+bin)/1e6:ref==='signal'?(bin-di)/1000:bin/1000;}
function spectrumBand() {
  const fs = analysisSnapshot?.sample_rate_hz || inputRate();
  const config = analysisSnapshot?.config || analysisConfig;
  const factor = config?.zoom_factor || 1;
  const center = factor > 1 ? (config.zoom_offset_hz || 0) : 0;
  return {center, span:fs / factor, factor};
}
function inputRate() {
  return status?.actual_sample_rate_hz || Number(savedValues['frontend.sample_rate_hz']) || 100000;
}
function frequencyRange() {
  const {center, span} = spectrumBand();
  return [displayFrequency(center - span / 2), displayFrequency(center + span / 2)];
}
function waveletLabel(family, order, gamma = 3) {
  if (family === 'morse') return `Morse (beta ${order}, gamma ${gamma})`;
  if (family === 'paul') return `Paul (order ${order})`;
  return family === 'shannon' ? 'Shannon' : 'Morlet';
}

const waveletFields = [
  ['waveletFamily', 'wavelet_family', 'morlet'],
  ['waveletOrder', 'wavelet_order', 4],
  ['waveletPairs', 'wavelet_pairs', 1024],
  ['waveletFftMode', 'wavelet_fft_mode', 'float'],
  ['waveletScales', 'wavelet_scales', 32],
  ['waveletTimes', 'wavelet_times', 96],
  ['waveletLow', 'wavelet_low_percent', 1.5625],
  ['waveletHigh', 'wavelet_high_percent', 25],
  ['waveletRate', 'wavelet_rate_hz', 4],
  ['waveletShape', 'wavelet_morlet_shape', 6],
  ['waveletGamma', 'wavelet_morse_gamma', 3]
];

function waveletParameters(readForm) {
  return Object.fromEntries(waveletFields.map(([id, key, fallback]) => {
    const value = readForm ? $(id).value : savedValues[`analysis.${key}`] ?? fallback;
    return [key, typeof fallback === 'number' ? Number(value) : value];
  }));
}

function syncWaveletOrder() {
  const family = $('waveletFamily').value;
  const visibility = [
    ['waveletOrderField', family === 'morse' || family === 'paul'],
    ['waveletShapeField', family === 'morlet'],
    ['waveletGammaField', family === 'morse']
  ];
  for (const [id, visible] of visibility) {
    $(id).hidden = !visible;
    $(id).classList.toggle('hidden', !visible);
    $(id).querySelector('input').disabled = !visible || $('waveletFamily').disabled;
  }
  $('waveletOrderLabel').textContent = family === 'morse' ? 'Morse beta' : 'Paul order';
}

function syncWaveletControls() {
  const settings = waveletParameters(false);
  for (const [id, key] of waveletFields) $(id).value = settings[key];
  syncWaveletOrder();
}

parameterHelp($('waveletFamily'), 'analysis.wavelet_family',
  'Choose the transform used by both scalograms. Morlet uses the original filter bank.');
parameterHelp($('waveletOrder'), 'analysis.wavelet_order',
  'Morse beta or Paul order. Higher values narrow the relative bandwidth.');
$('waveletFamily').addEventListener('change', syncWaveletOrder);
$('scalogramForm').addEventListener('submit', async event => {
  event.preventDefault();
  if ($('applyWavelet').disabled) return;
  const settings = waveletParameters(true);
  const message = $('waveletSettingsStatus');
  httpBusy = true; controls();
  try {
    const current = await api('analysis/config');
    const result = await api('analysis/config', {revision:current.revision, ...current.analysis,
      ...settings});
    acceptAnalysisConfig(result);
    syncWaveletControls();
    message.textContent = `${waveletLabel(result.analysis.wavelet_family, result.analysis.wavelet_order, result.analysis.wavelet_morse_gamma)} applied.`;
  } catch (error) {
    message.textContent = error.message;
  } finally { httpBusy = false; controls(); requestStatus(); }
});

const zoomStatus = $('zoomFftStatus');
parameterHelp($('zoomCenter'), 'analysis.zoom_offset_hz',
  'Center relative to the hardware I/Q center in kHz. A positive offset selects higher frequencies.');
parameterHelp($('zoomFactor'), 'analysis.zoom_factor',
  'Anti-alias filter decimation. Each factor narrows the span and FFT bin spacing by the same amount, and needs a longer capture.');
function syncZoomControls() {
  $('zoomCenter').value = Number(savedValues['analysis.zoom_offset_hz'] || 0) / 1000;
  $('zoomFactor').value = savedValues['analysis.zoom_factor'] || '1';
  $('zoomPowerUnits').value = savedValues['analysis.units'] || 'dbfs_bin';
}
// Mirror the native burst budget, including the FIR's extra 24 * factor + 1 taps.
function fitSpectrumAverages(config, factor) {
  const limit = factor > 1 ? (65536 + 23) * 32 + 1 : 262144;
  const retained = factor > 1 ? Math.floor((limit - 1) / factor) - 23 : limit;
  const hop = Math.floor(config.fft_size * (100 - config.overlap_percent) / 100);
  return Math.min(config.averages, 1 + Math.floor((retained - config.fft_size) / hop));
}
async function applyZoom(center, factor, units) {
  if (httpBusy) return;
  if (!Number.isFinite(center) || (factor > 1 && Math.abs(center) + inputRate() * 0.4 / factor > inputRate() / 2)) {
    zoomStatus.textContent = 'The Zoom FFT passband must fit inside the input band.';
    return;
  }
  httpBusy = true; controls();
  try {
    const current = await api('analysis/config');
    const result = await api('analysis/config', {revision:current.revision, ...current.analysis,
      zoom_factor:factor, zoom_offset_hz:factor > 1 ? center : 0,
      averages:fitSpectrumAverages(current.analysis, factor),
      units:units || current.analysis.units});
    revision = analysisConfigRevision = result.revision;
    const averages = $('analysis_averages');
    if (Number(averages.value) === current.analysis.averages) averages.value = result.analysis.averages;
    for (const key of ['zoom_factor','zoom_offset_hz','units','averages']) {
      savedValues[analysisProfileKey(key)] = values[analysisProfileKey(key)] = String(result.analysis[key]);
    }
    if (units && units !== current.analysis.units && analysisSnapshot?.enbw_hz > 0) {
      const shift = (units === 'dbfs_hz' ? -10 : 10) * Math.log10(analysisSnapshot.enbw_hz);
      for (const id of ['dbMin','dbMax','colourMin','colourMax']) {
        const field = $(id);
        field.value = Math.max(Number(field.min), Math.min(Number(field.max), Math.round(Number(field.value) + shift)));
      }
    }
    $('analysis_units').value = result.analysis.units;
    syncZoomControls(); resetAnalysis(result.analysis); dirtyState(true);
    zoomStatus.textContent = factor > 1 ?
      'Waiting for a Zoom FFT observation. Shaded edges mark the filter transition.' :
      'Drag across the spectrum to select a band. Use dBFS/Hz to compare noise levels across resolutions.';
  } catch (error) {
    syncZoomControls();
    zoomStatus.textContent = error.message;
  } finally { httpBusy = false; controls(); requestStatus(); }
}
$('zoomFftForm').addEventListener('submit', event => {
  event.preventDefault();
  if ($('zoomCenter').value !== '') applyZoom(Number($('zoomCenter').value) * 1000, Number($('zoomFactor').value));
});
$('resetZoom').addEventListener('click', () => applyZoom(0, 1));
parameterHelp($('zoomPowerUnits'), 'analysis.units',
  'dBFS/Hz normalizes by equivalent noise bandwidth for comparisons across zoom levels. dBFS/bin shows power in one resolution bandwidth.');
$('zoomPowerUnits').addEventListener('change', event => {
  applyZoom(Number(savedValues['analysis.zoom_offset_hz'] || 0),
    Number(savedValues['analysis.zoom_factor'] || 1), event.target.value);
});
$('zoomFftArithmetic').addEventListener('click', () => {
  $('monitorSettings').open = true;
  $('analysis_fft_mode').focus();
});
const spectrumCanvas = $('spectrum');
const spectrumMargins = {left:52, right:18, top:24, bottom:46};
const selection = document.createElement('span');
selection.className = 'zoom-selection'; selection.hidden = true;
spectrumCanvas.parentElement.append(selection);
let zoomDrag;
function plotFraction(event) {
  const rect = spectrumCanvas.getBoundingClientRect();
  return Math.max(0, Math.min(1, (event.clientX - rect.left - spectrumMargins.left) /
    (rect.width - spectrumMargins.left - spectrumMargins.right)));
}
spectrumCanvas.addEventListener('pointerdown', event => {
  if (!analysisSnapshot?.dbfs.length || event.button !== 0 || !event.isPrimary) return;
  zoomDrag = plotFraction(event);
  spectrumCanvas.setPointerCapture(event.pointerId);
});
spectrumCanvas.addEventListener('pointermove', event => {
  if (zoomDrag === undefined) return;
  const rect = spectrumCanvas.getBoundingClientRect();
  const point = plotFraction(event), width = rect.width - spectrumMargins.left - spectrumMargins.right;
  selection.style.left = (spectrumCanvas.offsetLeft + spectrumMargins.left + Math.min(point, zoomDrag) * width) + 'px';
  selection.style.width = (Math.abs(point - zoomDrag) * width) + 'px';
  selection.style.top = (spectrumCanvas.offsetTop + spectrumMargins.top) + 'px';
  selection.style.height = (rect.height - spectrumMargins.top - spectrumMargins.bottom) + 'px';
  selection.hidden = false;
});
function cancelZoomDrag() { zoomDrag = undefined; selection.hidden = true; }
spectrumCanvas.addEventListener('pointercancel', cancelZoomDrag);
spectrumCanvas.addEventListener('lostpointercapture', cancelZoomDrag);
spectrumCanvas.addEventListener('pointerup', event => {
  if (zoomDrag === undefined) return;
  const first = zoomDrag, last = plotFraction(event);
  cancelZoomDrag();
  const fraction = Math.abs(last - first);
  if (fraction < 0.01) return;
  const {center, span} = spectrumBand(), fs = inputRate();
  const factor = [32,16,8,4,2].find(value => 0.8 * fs / value >= fraction * span);
  if (!factor) { zoomStatus.textContent = 'Select a narrower band.'; return; }
  const limit = fs / 2 - 0.4 * fs / factor;
  applyZoom(Math.max(-limit, Math.min(limit, center + ((first + last) / 2 - 0.5) * span)), factor);
});
function surface(id){
  const canvas=$(id),rect=canvas.getBoundingClientRect(),w=rect.width,h=rect.height;
  if(w<5||h<5)return null;
  const d=Math.min(devicePixelRatio||1,2);canvas.width=Math.round(w*d);canvas.height=Math.round(h*d);
  const ctx=canvas.getContext('2d');ctx.scale(d,d);ctx.fillStyle='#0c1520';ctx.fillRect(0,0,w,h);ctx.font='11px system-ui';
  const margins = id === 'spectrum' ? spectrumMargins : {left:52, right:18, top:16, bottom:32};
  return {ctx,w,h,left:margins.left,right:w-margins.right,top:margins.top,bottom:h-margins.bottom};
}
function range(colour=false){
  const lo=Math.max(-250,Number($(colour?'colourMin':'dbMin').value)),hi=Math.min(100,Number($(colour?'colourMax':'dbMax').value));
  if(!Number.isFinite(lo)||!Number.isFinite(hi)||lo>=hi)return [-100,0];
  return [lo,hi];
}
function frequencyAxes({ctx,left,right,bottom}) {
  const [low, high] = frequencyRange(), span = high - low;
  const digits = Math.max($('frequencyReference').value === 'rf' ? 3 : 1,
    Math.min(7, 1 - Math.floor(Math.log10(span / 4))));
  const endpoints = [low, high].map(value => value.toFixed(digits));
  const maxWidth = Math.max(...endpoints.map(label => ctx.measureText(label).width));
  const intervals = right - left > 4 * (maxWidth + 18) ? 4 : 2;
  ctx.fillStyle = '#8fa6ba';
  for (let tick = 0; tick <= intervals; ++tick) {
    ctx.textAlign = tick === 0 ? 'left' : tick === intervals ? 'right' : 'center';
    const fraction = tick / intervals;
    ctx.fillText((low + fraction * span).toFixed(digits), left + fraction * (right - left), bottom + 16);
  }
  ctx.textAlign = 'center';
  ctx.fillText(frequencyUnit(), (left + right) / 2, bottom + 34);
  ctx.textAlign = 'left';
}
function drawSpectrum(){
  if(!(diagnosticMask()&1)||!plotEnabled('spectrum'))return;
  const s=surface('spectrum');if(!s)return;++plotWork.spectrum;const [lo,hi]=range(),a=analysisSnapshot;
  const {ctx,left,right,top,bottom}=s,[flo,fhi]=frequencyRange();
  ctx.fillStyle='#8fa6ba';ctx.fillText(a?.config.units==='dbfs_hz'?'dBFS/Hz':'dBFS/bin',6,11);
  for(let j=0;j<=4;j++){const y=top+j*(bottom-top)/4;ctx.strokeStyle='#233446';ctx.beginPath();ctx.moveTo(left,y);ctx.lineTo(right,y);ctx.stroke();ctx.fillText((hi-j*(hi-lo)/4).toFixed(0),6,y+4);}
  frequencyAxes(s);if(!a?.dbfs.length){ctx.fillText('Waiting for a complete spectrum burst',left+20,top+35);return;}
  ctx.save();ctx.beginPath();ctx.rect(left,top,right-left,bottom-top);ctx.clip();ctx.strokeStyle='#27b6ff';ctx.lineWidth=1.2;ctx.beginPath();
  const {center, span, factor} = spectrumBand();
  a.dbfs.forEach((v,k)=>{const f=displayFrequency(center+(k/a.dbfs.length-0.5)*span),x=left+(f-flo)/(fhi-flo)*(right-left),y=bottom-Math.max(0,Math.min(1,(v-lo)/(hi-lo)))*(bottom-top);if(k)ctx.lineTo(x,y);else ctx.moveTo(x,y);});ctx.stroke();ctx.lineTo(right,bottom);ctx.lineTo(left,bottom);ctx.closePath();const fill=ctx.createLinearGradient(0,top,0,bottom);fill.addColorStop(0,'#2aaaffcc');fill.addColorStop(0.6,'#0062ffbb');fill.addColorStop(1,'#06145800');ctx.fillStyle=fill;ctx.fill();
  if (factor > 1) {
    ctx.fillStyle = '#0c152099';
    const transition = (right - left) * 0.1;
    ctx.fillRect(left, top, transition, bottom - top);
    ctx.fillRect(right - transition, top, transition, bottom - top);
  }
  ctx.restore();
}
const waterfallBitmap=document.createElement('canvas');
const waterfallPalette=Array.from({length:256},(_,n)=>{
  const stops=[[0,16,100],[0,105,238],[0,205,175],[15,227,67],[239,237,45],[255,55,24]];
  const x=n/255*(stops.length-1),i=Math.min(stops.length-2,Math.floor(x)),f=x-i;
  return stops[i].map((c,k)=>Math.round(c+(stops[i+1][k]-c)*f));
});
const waterfall3DBitmap=document.createElement('canvas');
let waterfallSurface=null;
let waterfallRender={mode:'2d',rows:0,columns:0};
function drawColourBar(s,palette,lo,hi,graduated=false){
  const {ctx,top,bottom,right}=s,x=right+4,width=8,height=bottom-top;
  const pixelRows = Math.max(1, Math.ceil(height));
  for (let row = 0; row < pixelRows; ++row) {
    const colour = palette[Math.round((palette.length - 1) * (1 - row / Math.max(1,pixelRows - 1)))];
    ctx.fillStyle = `rgb(${colour.join(',')})`;
    ctx.fillRect(x, top + row, width, Math.min(1, height - row));
  }
  ctx.fillStyle='#9eb6c9';
  if(graduated){
    ctx.fillText('dBFS',x,top-5);
    for(let step=0;step<=4;step++){
      const label=hi-(hi-lo)*step/4;
      ctx.fillText(String(label),x+width+4,top+4+step*(height-4)/4);
    }
  }else{
    ctx.fillText(String(hi),right-30,top-4);ctx.fillText(String(lo),right-65,top-4);
  }
}
function waterfallAxes(s,frequencyScale=1){
  const {ctx,left,right,top,bottom}=s,[lo,hi]=frequencyRange();
  const duration=(historyRows()-1)/Math.max(0.1,Math.min(30,Number($("waterfallRate").value)));
  ctx.fillStyle="#8fa6ba";ctx.textAlign="right";
  for(let j=0;j<=4;j++){
    const y=(top+bottom)/2+(0.5-j/4)*(bottom-top)*frequencyScale;
    ctx.fillText((lo+j*(hi-lo)/4).toFixed($("frequencyReference").value==="rf"?3:1),left-4,y+3);
    const x=left+j*(right-left)/4;
    ctx.fillText(j===4?"0 s":"-"+(duration*(1-j/4)).toFixed(1)+" s",Math.max(left+32,x),bottom+18);
  }
  ctx.textAlign="left";ctx.fillText(frequencyUnit(),left,top-4);
}
function drawWaterfall(rowOffset=waterfallScroll.offset(performance.now())){
  if(!(diagnosticMask()&1)||!plotEnabled('waterfall'))return;
  $('waterfallInfo').textContent='Newest at right · '+waterfallHistory.length+' snapshots';
  const [lo,hi]=range(true);
  $('colourLegend').textContent=`Global colours ${lo} … ${hi} ${analysisSnapshot?.config.units==='dbfs_hz'?'dBFS/Hz':'dBFS/bin'}`;
  const s=surface('waterfall');if(!s)return;
  waterfallRender={mode:'2d',rows:0,columns:0};++plotWork.waterfall;
  const {ctx,left,right,top,bottom}=s;
  const rows=historyRows(),available=Math.min(rows,waterfallHistory.length),columns=analysisSnapshot?.dbfs.length||1024;
  waterfallBitmap.width=rows;waterfallBitmap.height=columns;
  const bitmap=waterfallBitmap.getContext('2d'),pixels=bitmap.createImageData(rows,columns);
  for(let j=0;j<rows&&available;j++){
    const row=waterfallHistory[Math.min(j,available-1)];
    for(let k=0;k<columns;k++){
      const level=Math.max(0,Math.min(255,Math.round(255*(row.values[k]-lo)/(hi-lo))));
      const colour=waterfallPalette[level],offset=4*((columns-1-k)*rows+rows-1-j);
      pixels.data[offset]=colour[0];pixels.data[offset+1]=colour[1];pixels.data[offset+2]=colour[2];pixels.data[offset+3]=255;
    }
  }
  bitmap.putImageData(pixels,0,0);ctx.imageSmoothingEnabled=false;
  const step=(right-left)/(rows-1),shift=Math.min(rows-1,rowOffset)*step;
  ctx.save();ctx.beginPath();ctx.rect(left,top,right-left,bottom-top);ctx.clip();
  ctx.drawImage(waterfallBitmap,left-step/2+shift,top,rows*step,bottom-top);
  if(shift>step/2)ctx.drawImage(waterfallBitmap,0,0,1,columns,left,top,shift-step/2,bottom-top);
  ctx.restore();drawColourBar(s,waterfallPalette,lo,hi);waterfallAxes(s);
  waterfallRender={mode:'2d',rows:available,gridRows:rows,rowOffset,columns,newest:waterfallHistory[0]?.sequence??null,oldest:waterfallHistory.at(-1)?.sequence??null};
}
/** Project the shared history as a solid frequency/time/power surface. */
function drawWaterfall3D(rowOffset=waterfallScroll.offset(performance.now())){
  if(!(diagnosticMask()&1)||!plotEnabled('waterfall3D'))return;
  const s=surface('waterfall3D');if(!s)return;++plotWork.waterfall3D;
  const {ctx,left,right,top,bottom}=s,[lo,hi]=range(true);
  const rows=historyRows(),columns=analysisSnapshot?.dbfs.length||1024;
  const imageColumns=Math.max(2,Math.round(right-left));
  const imageRows=Math.max(2,Math.round(bottom-top));
  let geometry;
  try{
    waterfallSurface??=createWaterfallSurface(waterfall3DBitmap);
    geometry=waterfallSurface.draw(waterfallHistory,columns,rows,lo,hi,imageColumns,imageRows,rowOffset);
  }catch(error){$('waterfall3DInfo').textContent=error.message;ctx.fillStyle='#ffb4b8';ctx.fillText(error.message,left+15,top+25);return;}
  const floor=ctx.createLinearGradient(0,top,0,bottom);floor.addColorStop(0,'#071b42');floor.addColorStop(1,'#031344');
  ctx.fillStyle=floor;ctx.fillRect(left,top,right-left,bottom-top);ctx.imageSmoothingEnabled=true;
  ctx.strokeStyle='#233446';ctx.lineWidth=1;
  for(let j=0;j<=4;j++){
    const y=top+j*(bottom-top)/4,x=left+j*(right-left)/4;
    ctx.beginPath();ctx.moveTo(left,y);ctx.lineTo(right,y);ctx.stroke();
    ctx.beginPath();ctx.moveTo(x,top);ctx.lineTo(x,bottom);ctx.stroke();
  }
  ctx.drawImage(waterfall3DBitmap,left,top,right-left,bottom-top);
  drawColourBar(s,reliefPalette,lo,hi);waterfallAxes(s,geometry.projection[1]);
  $('waterfall3DInfo').textContent='3D power surface | '+waterfallHistory.length+' snapshots | live scroll | synchronized with 2D';
  waterfall3DRender={mode:'3d',...geometry,newest:waterfallHistory[0]?.sequence??null,oldest:waterfallHistory.at(-1)?.sequence??null};
}
let snapshotArmedRun = null, snapshotArmPending = false, snapshotCapturePending = false;
let snapshotArmFailedRun = null, snapshotReliefRenderer, frozenWaterfall;
let snapshotRepeat = null, snapshotTimer;
const snapshotButton = $('captureWaterfallSnapshot');
const snapshotRepeatTime = $('snapshotRepeat');
const snapshotDuration = $('snapshotDuration');
const snapshotFft = $('snapshotFft');
const snapshotOverlap = $('snapshotOverlap');
const snapshotReliefBitmap = document.createElement('canvas');
const snapshotToggle = $('showWaterfallSnapshot');
const snapshotMessage = $('waterfallSnapshotStatus');
const snapshotApi = 'analysis/waterfall-snapshot';

function snapshotMonitorRun() {
  return monitoringLanes() ? status.run_id : null;
}

function stopSnapshotRepeat() {
  clearTimeout(snapshotTimer);
  snapshotRepeat = null;
}

function syncSnapshotFft() {
  const pairs = Math.floor(inputRate() * snapshotDuration.valueAsNumber / 1e6);
  const overlap = Number(snapshotOverlap.value);
  const selected = Number(snapshotFft.value);
  const available = [];
  for (const option of snapshotFft.options) {
    const size = Number(option.value);
    const hop = Math.max(1, Math.floor(size * (100 - overlap) / 100));
    option.disabled = !(pairs >= size + hop && 1 + Math.floor((pairs - size) / hop) <= 1024);
    if (!option.disabled) available.push(size);
  }
  if (available.length && !available.includes(selected)) {
    snapshotFft.value = available.find(size => size >= selected) ?? available.at(-1);
  }
  return available.length > 0;
}
const shortSnapshot = 'Window too short for two FFT frames. Increase duration or overlap.';
function syncWaterfallSnapshot() {
  const run = snapshotMonitorRun();
  const enabled = snapshotToggle.checked && activeWorkspaceView === 'rf' && !document.hidden;
  if (snapshotRepeat && (!enabled || snapshotRepeat.run !== run)) stopSnapshotRepeat();
  const durationValid = snapshotDuration.validity.valid;
  const fftFits = durationValid && syncSnapshotFft();
  snapshotButton.textContent = snapshotRepeat ? 'Stop' : 'Start';
  snapshotRepeatTime.disabled = Boolean(snapshotRepeat);
  snapshotButton.disabled = !snapshotRepeat && (!run || snapshotArmedRun !== run ||
    !enabled || !fftFits || snapshotArmPending || snapshotCapturePending);
  if (enabled && run && durationValid && !fftFits && !snapshotCapturePending) {
    snapshotMessage.textContent = shortSnapshot;
  } else if (fftFits && snapshotMessage.textContent === shortSnapshot) {
    snapshotMessage.textContent = 'Ready to capture the latest contiguous samples.';
  }
  if (frozenWaterfall && frozenWaterfall.frame.run_id !== run) {
    frozenWaterfall = null;
    $('waterfallSnapshotPlots').hidden = true;
  }
  if (!run) {
    snapshotArmedRun = null;
    snapshotArmFailedRun = null;
    if (enabled) snapshotMessage.textContent = 'Start signal monitoring to capture a snapshot.';
    return;
  }
  if (snapshotArmPending || snapshotArmFailedRun === run || enabled === (snapshotArmedRun === run)) return;
  snapshotArmPending = true;
  api(snapshotApi, {run_id:run, enabled}).then(() => {
    snapshotArmedRun = enabled && snapshotMonitorRun() === run ? run : null;
    if (snapshotArmedRun) snapshotMessage.textContent = 'Ready to capture the latest contiguous samples.';
  }).catch(error => {
    if (snapshotMonitorRun() === run) {
      snapshotArmFailedRun = run;
      snapshotMessage.textContent = error.message;
    }
  }).finally(() => {
    snapshotArmPending = false;
    syncWaterfallSnapshot();
  });
}

snapshotDuration.addEventListener('change', syncWaterfallSnapshot);
snapshotOverlap.addEventListener('change', syncWaterfallSnapshot);
snapshotToggle.addEventListener('change', () => {
  snapshotArmFailedRun = null;
  $('waterfallSnapshotBody').hidden = !snapshotToggle.checked;
  if (snapshotToggle.checked) drawFrozenWaterfall();
  syncWaterfallSnapshot();
});

function snapshotAxes(plot, frame, lo, hi, palette, projection) {
  const {ctx,left,right,top,bottom} = plot;
  const timeUs = 1e6 * (frame.frames - 1) * frame.hop / frame.sample_rate_hz;
  const halfWindowUs = 5e5 * frame.fft_size / frame.sample_rate_hz;
  ctx.fillStyle = '#9eb6c9';
  const timeTicks = right - left < 360 ? 2 : 4;
  for (let tick = 0; tick <= 4; tick++) {
    const fraction = tick / 4;
    const y = Number.isFinite(projection) ? (top + bottom) / 2 + (0.5 - fraction) * (bottom - top) * projection :
      bottom - fraction * (bottom - top);
    ctx.textAlign = 'right';
    ctx.fillText(((fraction - 0.5) * frame.sample_rate_hz / 1000).toFixed(0), left - 6, y + 3);
    if (tick % (4 / timeTicks) === 0) {
      const x = left + fraction * (right - left);
      ctx.textAlign = tick === 0 ? 'left' : tick === 4 ? 'right' : 'center';
      ctx.fillText((-halfWindowUs - timeUs * (1 - fraction)).toFixed(2) + ' \u00b5s', x, bottom + 17);
    }
  }
  ctx.textAlign = 'left';
  ctx.fillText('I/Q kHz', left, top - 4);
  drawColourBar(plot, palette, Math.round(lo), Math.round(hi), false);
}

function prepareWaterfallSnapshot(frame) {
  const {bins, frames, levels_hex:hex} = frame;
  if (!Number.isInteger(bins) || !Number.isInteger(frames) || bins < 2 || bins > 512 ||
      frames < 2 || frames > 1024 || typeof hex !== 'string' || hex.length !== bins * frames * 2 ||
      /[^0-9a-f]/.test(hex)) throw new Error('Invalid snapshot data.');

  const rows = new Array(frames);
  const distribution = new Uint32Array(256);
  const bitmap = document.createElement('canvas');
  bitmap.width = frames; bitmap.height = bins;
  const bitmapContext = bitmap.getContext('2d');
  const pixels = bitmapContext.createImageData(frames, bins);
  for (let time = 0; time < frames; time++) {
    const values = new Float32Array(bins);
    for (let bin = 0; bin < bins; bin++) {
      const index = 2 * (time * bins + bin);
      const level = Number.parseInt(hex.slice(index, index + 2), 16);
      distribution[level]++;
      values[bin] = -160 + level * (160 / 255);
    }
    rows[frames - 1 - time] = {values};
  }
  let cumulative = 0, lower = 0, upper = 0;
  distribution.forEach((count, level) => {
    cumulative += count;
    if (cumulative < bins * frames * 0.5) lower = level + 1;
    if (count) upper = level;
  });
  const hi = -160 + upper * (160 / 255);
  const lo = Math.min(hi - 15, -160 + lower * (160 / 255));
  for (let time = 0; time < frames; time++) {
    for (let bin = 0; bin < bins; bin++) {
      const value = rows[frames - 1 - time].values[bin];
      const index = 4 * ((bins - 1 - bin) * frames + time);
      const colour = waterfallPalette[Math.max(0, Math.min(255, Math.round(255 * (value - lo) / (hi - lo))))];
      pixels.data.set(colour, index);
      pixels.data[index + 3] = 255;
    }
  }
  bitmapContext.putImageData(pixels, 0, 0);
  for (const [index, row] of rows.entries()) row.sequence = frame.run_id + ':' + frame.first_sample + ':' + frame.fft_size + ':' + frame.hop + ':' + index;
  return {frame, rows, bitmap, lo, hi};
}

function drawFrozenWaterfall() {
  if (!frozenWaterfall || !snapshotToggle.checked || activeWorkspaceView !== 'rf') return;
  const {frame, rows, bitmap, lo, hi} = frozenWaterfall;
  const map = surface('waterfallSnapshot');
  const relief = surface('waterfallSnapshot3D');
  if (!map || !relief) return;
  map.ctx.imageSmoothingEnabled = false;
  map.ctx.drawImage(bitmap, map.left, map.top, map.right - map.left, map.bottom - map.top);
  snapshotAxes(map, frame, lo, hi, waterfallPalette);
  try {
    snapshotReliefRenderer ??= createWaterfallSurface(snapshotReliefBitmap);
    const width = relief.right - relief.left, height = relief.bottom - relief.top;
    const geometry = snapshotReliefRenderer.draw(rows, frame.bins, frame.frames, lo, hi,
      Math.round(width), Math.round(height), 0);
    relief.ctx.drawImage(snapshotReliefBitmap, relief.left, relief.top, width, height);
    snapshotAxes(relief, frame, lo, hi, reliefPalette, geometry.projection[1]);
  } catch (error) {
    snapshotMessage.textContent = error.message;
  }
}

async function captureWaterfallSnapshot(run, repeat) {
  const started = performance.now();
  snapshotCapturePending = true;
  snapshotMessage.textContent = 'Calculating 2D and 3D from one frozen interval...';
  syncWaterfallSnapshot();
  try {
    const frame = await api(snapshotApi, {run_id:run, duration_us:snapshotDuration.valueAsNumber,
      fft_size:Number(snapshotFft.value), overlap_percent:Number(snapshotOverlap.value)});
    if (run !== snapshotMonitorRun() || activeWorkspaceView !== 'rf' || !snapshotToggle.checked) return;
    if (repeat && repeat !== snapshotRepeat) return;
    frozenWaterfall = prepareWaterfallSnapshot(frame);
    $('waterfallSnapshotPlots').hidden = false;
    const us = samples => (1e6 * samples / frame.sample_rate_hz).toFixed(2);
    const group = frame.bins < frame.fft_size ? ' · display ' + (frame.sample_rate_hz / frame.bins / 1000).toFixed(2) + ' kHz/group' : '';
    snapshotMessage.textContent = `${us(frame.pairs)} \u00b5s captured · ${frame.frames} frames · Hann ${us(frame.fft_size)} \u00b5s · step ${us(frame.hop)} \u00b5s · Δf ${(frame.sample_rate_hz / frame.fft_size).toFixed(1)} Hz${group} · dBFS/bin · run ${frame.run_id} / sample ${frame.first_sample}`;
    drawFrozenWaterfall();
  } catch (error) {
    if (run === snapshotMonitorRun() && (!repeat || repeat === snapshotRepeat)) {
      snapshotMessage.textContent = error.message;
      stopSnapshotRepeat();
    }
  } finally {
    snapshotCapturePending = false;
    syncWaterfallSnapshot();
    if (repeat && repeat === snapshotRepeat) {
      const elapsed = performance.now() - started;
      snapshotTimer = setTimeout(() => captureWaterfallSnapshot(run, repeat),
        Math.max(0, repeat.interval - elapsed));
    }
  }
}

$('waterfallSnapshotForm').addEventListener('submit', event => {
  event.preventDefault();
  if (snapshotRepeat) {
    stopSnapshotRepeat();
    snapshotMessage.textContent = 'Repeated capture stopped.';
    syncWaterfallSnapshot();
    return;
  }
  if (snapshotButton.disabled) return;
  const run = snapshotArmedRun;
  const interval = snapshotRepeatTime.valueAsNumber * 1000;
  if (interval > 0) snapshotRepeat = {run, interval};
  captureWaterfallSnapshot(run, snapshotRepeat);
});

let scalogramCapture = null, frozenScalogram = null, scalogramNotice = '';
const scalogramSnapshotToggle = $('showScalogramSnapshot');
const scalogramSnapshotButton = $('captureScalogramSnapshot');
const scalogramSnapshotRepeat = $('scalogramSnapshotRepeat');
const scalogramSnapshotPlots = $('scalogramSnapshotPlots');

function scalogramSnapshotEnabled() {
  return scalogramSnapshotToggle.checked && activeWorkspaceView === 'rf' && !document.hidden;
}

function cancelScalogramCapture() {
  clearTimeout(scalogramCapture?.timer);
  scalogramCapture = null;
}

function syncScalogramSnapshot() {
  const run = snapshotMonitorRun();
  const active = Boolean(monitoringLanes() & 4);
  const enabled = scalogramSnapshotEnabled();
  if (!run || (frozenScalogram && frozenScalogram.run !== run)) {
    frozenScalogram = null;
    scalogramNotice = '';
  }
  if (scalogramCapture && (!active || !enabled || scalogramCapture.run !== run)) {
    cancelScalogramCapture();
    scalogramNotice = '';
  }
  scalogramSnapshotPlots.hidden = !frozenScalogram;
  scalogramSnapshotButton.disabled = !active || !enabled;
  scalogramSnapshotButton.textContent = scalogramCapture ? 'Stop' : 'Start';
  scalogramSnapshotRepeat.disabled = Boolean(scalogramCapture);
  const message = !run ? 'Start signal monitoring to capture a snapshot.'
    : !active ? 'Enable Wavelet transform under Analyses to run.'
    : scalogramNotice || frozenScalogram?.description || 'Ready to capture the next wavelet frame.';
  const label = $('scalogramSnapshotStatus');
  if (label.textContent !== message) label.textContent = message;
}

function drawFrozenScalogram() {
  if (!frozenScalogram || !scalogramSnapshotEnabled()) return;
  const {frame, lo, hi} = frozenScalogram;
  for (const [id, relief] of [['scalogramSnapshot', null], ['scalogramSnapshot3D', scalogramSnapshotRelief]]) {
    if (drawWaveletPlot(id, frame, lo, hi, relief)) $(id).dataset.waveletSequence = frame.sequence;
    else delete $(id).dataset.waveletSequence;
  }
}

/** Subscribe to the next published wavelet observation after the current analysis sequence. */
function waitForScalogram(capture) {
  if (capture !== scalogramCapture) return;
  capture.after = BigInt(status.analysis?.sequence ?? '0');
  capture.started = performance.now();
  scalogramNotice = 'Waiting for a new wavelet frame…';
  const rate = status.analysis?.config?.wavelet_rate_hz ?? 4;
  capture.timer = setTimeout(() => {
    cancelScalogramCapture();
    scalogramNotice = 'No new wavelet frame arrived. Check the input and wavelet settings.';
    syncScalogramSnapshot();
    requestStatus();
  }, Math.max(15000, 3000 + 2000 / rate));
  syncScalogramSnapshot();
  requestStatus();
}

function publishScalogramSnapshot(frame) {
  const capture = scalogramCapture;
  clearTimeout(capture.timer);
  capture.after = null;
  const name = waveletLabel(frame.family, frame.order, frame.gamma);
  const pairs = frame.times[0] + frame.times.at(-1) + 1;
  frozenScalogram = {frame, run:capture.run, lo:capture.lo, hi:capture.hi,
    description:name + ' · ' + pairs + ' I/Q pairs · sample ' + frame.firstSample};
  scalogramNotice = '';
  if (capture.interval > 0) {
    capture.timer = setTimeout(() => waitForScalogram(capture),
      Math.max(0, capture.interval - (performance.now() - capture.started)));
  } else {
    cancelScalogramCapture();
  }
  syncScalogramSnapshot();
  drawFrozenScalogram();
  requestStatus();
}

scalogramSnapshotToggle.addEventListener('change', () => {
  $('scalogramSnapshotBody').hidden = !scalogramSnapshotToggle.checked;
  syncScalogramSnapshot();
  drawFrozenScalogram();
  requestStatus();
});
$('scalogramSnapshotForm').addEventListener('submit', event => {
  event.preventDefault();
  if (scalogramCapture) {
    cancelScalogramCapture();
    scalogramNotice = frozenScalogram ? '' : 'Capture stopped.';
    syncScalogramSnapshot();
    requestStatus();
    return;
  }
  if (scalogramSnapshotButton.disabled) return;
  const lo = waveletDbMin.valueAsNumber, hi = waveletDbMax.valueAsNumber;
  if (!(lo < hi)) {
    scalogramNotice = 'Set the scalogram minimum below the maximum in Display settings.';
    syncScalogramSnapshot();
    return;
  }
  scalogramCapture = {run:snapshotMonitorRun(), interval:scalogramSnapshotRepeat.valueAsNumber * 1000, lo, hi};
  waitForScalogram(scalogramCapture);
});

function animateWaterfallScroll(){
  if(waterfallAnimationFrame||waterfallHistory.length<2||paused||!(plotEnabled('waterfall')||plotEnabled('waterfall3D')))return;
  let last=0;
  const tick=now=>{
    waterfallAnimationFrame=0;
    if(paused||!(diagnosticMask()&1)||!(plotEnabled('waterfall')||plotEnabled('waterfall3D'))||waterfallHistory.length<2)return;
    const offset=waterfallScroll.offset(now),moving=offset>0;
    if(now-last>=32||!moving){drawWaterfall(offset);drawWaterfall3D(offset);last=now;}
    if(moving)waterfallAnimationFrame=requestAnimationFrame(tick);
  };
  waterfallAnimationFrame=requestAnimationFrame(tick);
}
function drawHistogram(id,data,color){
  if(!(diagnosticMask()&2))return;
  const s=surface(id);if(!s)return;const {ctx,w,h,left,right,top,bottom}=s;const percent=$('histScale').value==='percent',count=analysisSnapshot?.histogram_count||1;
  const values=(data||[]).map(v=>percent?100*v/count:v);
  const peak=Math.max(0,...(analysisSnapshot?.histogram_i||[]),...(analysisSnapshot?.histogram_q||[]),...(data||[]));
  const max=Number($('histMax').value)>0?Number($('histMax').value):Math.max(1,Math.ceil(1.15*peak)*(percent?100/count:1));
  ctx.fillStyle='#8fa6ba';ctx.fillText(percent?'%':'count',4,11);
  for(let j=0;j<=2;j++){const y=top+j*(bottom-top)/2;ctx.strokeStyle='#233446';ctx.beginPath();ctx.moveTo(left,y);ctx.lineTo(right,y);ctx.stroke();ctx.fillText((max*(1-j/2)).toFixed(percent?1:0),4,y+4);}
  const dw=(right-left)/(values.length||1);ctx.fillStyle=color;
  values.forEach((v,k)=>{const bh=(bottom-top)*Math.min(1,v/max);ctx.fillRect(left+k*dw,bottom-bh,Math.max(1,dw-1),bh);});
  const minimum=analysisSnapshot?.histogram_min??-128,maximum=analysisSnapshot?.histogram_max??127,span=maximum-minimum+1;
  const amplitudeX=value=>left+(value-minimum+0.5)/span*(right-left);
  ctx.save();ctx.fillStyle='#8fa6ba';ctx.textAlign='center';
  for(let j=0;j<=4;j++){
    const value=j===4?maximum:Math.round(minimum+j*span/4);
    ctx.fillText(String(value),amplitudeX(value),h-10);
  }
  if(minimum<=0&&maximum>=0){
    ctx.strokeStyle='#b3c3d0';ctx.setLineDash([3,3]);ctx.beginPath();ctx.moveTo(amplitudeX(0),top);ctx.lineTo(amplitudeX(0),bottom);ctx.stroke();ctx.setLineDash([]);
  }
  const mean=analysisSnapshot?.[id==='histogramI'?'stats_i':'stats_q']?.mean;
  if(Number.isFinite(mean)){
    ctx.strokeStyle=color;ctx.beginPath();ctx.moveTo(amplitudeX(mean),top);ctx.lineTo(amplitudeX(mean),bottom);ctx.stroke();
    const countsPerBin=Number((span/(values.length||1)).toFixed(2));
    ctx.textAlign='right';ctx.fillStyle=color;ctx.fillText(`Mean ${mean.toFixed(4)} · ${countsPerBin} counts/bin`,right,11);
  }
  if(values.some(v=>v>max)){
    ctx.textAlign='left';ctx.fillStyle='#f1ba72';ctx.fillText('Above Y maximum',left+6,top+14);
  }
  ctx.restore();
}
function drawAnalysis(){const offset=waterfallScroll.offset(performance.now());drawWavelets();drawSpectrum();drawWaterfall(offset);drawWaterfall3D(offset);drawHistogram('histogramI',analysisSnapshot?.histogram_i,'#39d5b0');drawHistogram('histogramQ',analysisSnapshot?.histogram_q,'#62a6ff');}
let plotDrawPending=false;
function schedulePlotDraw(){if(plotDrawPending||!diagnosticMask())return;plotDrawPending=true;requestAnimationFrame(()=>{plotDrawPending=false;drawAnalysis();});}
function clearWaterfallHistory(){waterfallHistory=[];waterfallTime=-Infinity;waterfallScroll.reset();drawWaterfall();drawWaterfall3D();}
$('clearWaterfall').addEventListener('click',clearWaterfallHistory);
$('clearWaterfall3D').addEventListener('click',clearWaterfallHistory);
$('waterfallRows').addEventListener('change',()=>{waterfallHistory.length=Math.min(waterfallHistory.length,historyRows());waterfallScroll.reset();drawAnalysis();});
for (const id of ['waveletDbMin', 'waveletDbMax']) $(id).addEventListener('change', () => {
  const minimum = $('waveletDbMin'), maximum = $('waveletDbMax');
  maximum.setCustomValidity(minimum.valueAsNumber < maximum.valueAsNumber
    ? '' : 'Scalogram maximum must be greater than minimum.');
  if (minimum.reportValidity() && maximum.reportValidity()) drawWavelets();
});
for(const id of ['dbMin','dbMax','colourMin','colourMax','waterfallRate','histScale','histMax'])$(id).addEventListener('change',()=>{if(['dbMin','dbMax','colourMin','colourMax'].includes(id))displayRangeTouched=true;drawAnalysis();});
$('configForm').addEventListener('submit', event => event.preventDefault());
$('clearNavigationData').addEventListener('click', clearNavigationData);
$('assistanceSettings').addEventListener('toggle', () => {
  if (!$('assistanceSettings').open) return;
  loadAssistanceProviders();
  refreshAssistanceStatus();
});
$('saveAssistanceProviders').addEventListener('click', saveAssistanceProviders);
setInterval(() => {
  if (connected() && !document.hidden && $('assistanceSettings').open) refreshAssistanceStatus();
}, 2000);
$('refreshAssistanceStatus').addEventListener('click', refreshAssistanceStatus);
$('apply').addEventListener('click', () => applyConfig()); $('validate').addEventListener('click', () => applyConfig(true));
async function startRx(module) {
  if (httpBusy || pendingCommand || !status) return;
  if (module === 'monitoring' && !monitorCanStart()) {
    notice('Select an analysis under Analyses to run.', true);
    return;
  }
  if (module === 'receiver' && status.state === 'running' && receiverDraftDirty()) {
    if (!await applyConfig()) return;
  }
  if (status.state !== 'running') {
    if (dirty && !await applyConfig()) return;
    if (!sourceConfigured()) {
      openQuickRx(true);
      notice(sourceUnavailable() || 'Choose a recorded I/Q file or SDR in RX settings, then apply and start.', true);
      return;
    }
  }
  const mask = selectedAnalyses();
  const route = module === 'stream' ? 'stream/start/0' :
    module === 'receiver' ? 'modules/receiver/on' : 'modules/monitoring/' + mask;
  if (await command(route)) {
    openQuickRx(false);
  }
}
for (const button of document.querySelectorAll('[data-plot-section]')) {
  button.addEventListener('click', () => $(button.dataset.plotSection).scrollIntoView({block:'start'}));
}
$('quickRxSettings').addEventListener('click', () => openQuickRx($('quickRxPanel').hidden));
$('closeQuickRx').addEventListener('click', () => { openQuickRx(false); $('quickRxSettings').focus(); });
$('rxStart').addEventListener('click', () => startRx('stream'));
$('applyAndStart').addEventListener('click', () => startRx('stream'));
$('applyAndStartGnss').addEventListener('click', () => startRx('receiver'));
$('rxStop').addEventListener('click', () => command('receiver/stop'));
$('start').addEventListener('click', () => startRx('receiver'));
$('stop').addEventListener('click', () => command('modules/receiver/off'));
document.addEventListener('click', event => {
  const resume = event.target.closest('[data-module-resume]')?.dataset.moduleResume;
  const module = resume || event.target.closest('[data-module-action]')?.dataset.moduleAction;
  if (module === 'receiver') {
    if (!resume && status.receiver_requested) command('modules/receiver/off');
    else startRx('receiver');
  }
  if (module === 'monitoring') {
    if (!resume && status.monitor_requested) command('modules/monitoring/off');
    else startRx('monitoring');
  }
});
for (const id of analysisChoices) $(id).addEventListener('change', () => {
  if (status?.monitor_requested && status.state === 'running') {
    command(`modules/monitoring/${selectedAnalyses()}`).then(applied => {
      if (!applied) analysisChoices.forEach((choice, index) => {
        $(choice).checked = Boolean(status.monitor_mask & (1 << index));
      });
    });
  } else controls();
});
$('recordStart').addEventListener('click', () => command('recording/start')); $('recordStop').addEventListener('click', () => command('recording/stop'));

let scheduleBusy = false;
let scheduleLoading = false;
let scheduleRendered = '';
const scheduleLabels = {waiting: 'Scheduled', starting: 'Starting', recording: 'Recording',
  finishing: 'Finishing', completed: 'Completed', missed: 'Missed', interrupted: 'Interrupted',
  failed: 'Failed to start'};
const scheduleDate = new Intl.DateTimeFormat(undefined, {dateStyle: 'medium', timeStyle: 'short'});
const scheduleMessage = $('scheduleMessage');
$('scheduleTimezone').textContent =
  'Times use ' + scheduleDate.resolvedOptions().timeZone + '. The service runs the schedule with the browser closed.';
function renderRecordingSchedule(data) {
  $('scheduleAdd').disabled = data.storage_error;
  if (data.storage_error) scheduleMessage.textContent = 'The receiver could not read or write the schedule.';
  const signature = JSON.stringify(data);
  if (signature === scheduleRendered) return;
  scheduleRendered = signature;
  const rows = document.createDocumentFragment();
  for (const entry of data.entries.slice().sort((a, b) => a.start_unix - b.start_unix)) {
    const row = document.createElement('tr');
    for (const value of [scheduleDate.format(entry.start_unix * 1000),
      scheduleDate.format(entry.end_unix * 1000), scheduleLabels[entry.state]]) {
      row.insertCell().textContent = value;
    }
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'secondary';
    button.textContent = entry.state === 'waiting' ? 'Cancel' : 'Remove';
    button.disabled = data.storage_error || ['starting', 'recording', 'finishing'].includes(entry.state);
    button.addEventListener('click', () => editRecordingSchedule('recording/schedule/remove', {id: entry.id}));
    row.insertCell().append(button);
    rows.append(row);
  }
  if (!rows.childNodes.length) {
    const row = document.createElement('tr');
    const cell = row.insertCell();
    cell.colSpan = 4;
    cell.textContent = 'No scheduled recordings.';
    rows.append(row);
  }
  $('recordScheduleEntries').replaceChildren(rows);
}
async function refreshRecordingSchedule() {
  if (activeWorkspaceView !== 'record' || !connected() || scheduleBusy || scheduleLoading) return;
  scheduleLoading = true;
  try {
    const data = await api('recording/schedule');
    if (!scheduleBusy) renderRecordingSchedule(data);
  } catch (error) {
    scheduleMessage.textContent = error.message;
  } finally {
    scheduleLoading = false;
  }
}
async function editRecordingSchedule(route, body) {
  if (scheduleBusy || !connected()) return;
  scheduleBusy = true;
  $('scheduleAdd').disabled = true;
  scheduleMessage.textContent = '';
  try {
    renderRecordingSchedule(await api(route, body));
  } catch (error) {
    scheduleMessage.textContent = error.message;
    $('scheduleAdd').disabled = false;
  } finally {
    scheduleBusy = false;
  }
}
$('scheduleMode').addEventListener('change', () => {
  const duration = $('scheduleMode').value === 'duration';
  $('scheduleDurationField').hidden = !duration;
  $('scheduleDuration').disabled = !duration;
  $('scheduleEndField').hidden = duration;
  $('scheduleEnd').disabled = duration;
});
$('recordScheduleForm').addEventListener('submit', event => {
  event.preventDefault();
  const start = Date.parse($('scheduleStart').value) / 1000;
  const end = $('scheduleMode').value === 'duration'
    ? start + Math.round(Number($('scheduleDuration').value) * 60)
    : Date.parse($('scheduleEnd').value) / 1000;
  if (!Number.isFinite(start) || !Number.isFinite(end) || end <= start) {
    scheduleMessage.textContent = 'Choose a start and an end after it.';
    return;
  }
  editRecordingSchedule('recording/schedule', {start_unix: start, end_unix: end});
});
setInterval(refreshRecordingSchedule, 1000);

$('reloadFiles').addEventListener('click', refreshFiles);
$('clearLog').addEventListener('click', () => $('events').replaceChildren());
$('toggleLiveLog').addEventListener('click', () => {
  if (liveLogActive) {
    appendLiveLog({event:'log_paused'});
    liveLogActive = false;
  } else {
    liveLog ??= {version: 1, services: [], profiles: [], timeline: []};
    liveLogActive = true;
    lastLiveState = '';
    recordLiveStatus(status);
  }
  updateLiveLogControls();
});
$('downloadLiveLog').addEventListener('click', () => {
  const link = document.createElement('a');
  const url = URL.createObjectURL(new Blob([JSON.stringify(liveLog, null, 2)], {type:'application/json'}));
  link.href = url;
  link.download = 'ngene-live-' + new Date().toISOString().replaceAll(':', '-') + '.json';
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
});
$('pausePlot').addEventListener('click', () => { paused = !paused; if(paused)waterfallScroll.pause(performance.now());else waterfallScroll.resume(performance.now());$('pausePlot').textContent = paused ? 'Resume plots' : 'Pause plots'; if (!paused && status)renderAnalysis(status.analysis,status.revision);if(!paused)animateWaterfallScroll();requestStatus(); });
function useProfileIni(ini) {
  values = parseIni(ini);
  buildForm();
  dirtyState(true);
}
$('useIni').addEventListener('click', () => {
  try { useProfileIni($('iniEditor').value); } catch (error) { notice(error.message, true); }
});
$('loadIni').addEventListener('click', () => $('importIni').click());
$('importIni').addEventListener('change', async event => {
  const input = event.target;
  const file = input.files[0];
  if (!file) return;
  try {
    if (file.size > 12000) throw new Error('INI file exceeds 12 kB.');
    const ini = await file.text();
    if (!draftEditable()) return;
    useProfileIni(ini);
    openQuickRx(false);
    openProfileSettings('profile');
    const message = 'INI loaded into the EVO draft. Apply & save to use this profile.';
    profileRequestNotice = {message, error:false};
    profileSummary();
    notice(message);
  } catch (error) {
    notice(error.message, true);
  } finally {
    input.value = '';
  }
});
$('exportIni').addEventListener('click', () => {
  const url = URL.createObjectURL(new Blob([toIni(values)], {type:'text/plain'}));
  const link = document.createElement('a');
  link.href = url;
  link.download = 'ngene-evo-' + new Date().toISOString().replaceAll(':', '-') + '.ini';
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
});
for (const [id, source] of Object.entries({
  filePreset:'file', hackrfPreset:'hackrf', rtlPreset:'rtlsdr',
  bladePreset:'bladerf', sigePreset:'sige', plutoPreset:'pluto'
})) {
  $(id).addEventListener('click', () => restoreSourceDefaults(source));
}
let capabilityRequestId = 0;
function calibrationDetails(result) {
  return `${result.device_model ? result.device_model+' · '+result.gain_policy+' · ' : ''}RMS ${(result.rms_fraction * 100).toFixed(1)}% of ADC range · DC ${(result.dc_fraction * 100).toFixed(2)}% · near clipping ${(result.clipped_fraction * 100).toFixed(3)}% · distribution error ${Number(result.gaussian_error).toFixed(2)} · I/Q imbalance ${(result.iq_imbalance * 100).toFixed(1)}%`;
}
function renderCalibration(result) {
  const job = BigInt(result.job_id || '0');
  if (job < calibrationSeenJob) return;
  calibrationSeenJob = job;
  if (!calibrationBusy && result.state === 'running') notice('Gain calibration running. You can cancel it, view the console or exit the service.');
  calibrationBusy = result.state === 'running';
  calibrationStopRequested = calibrationBusy && (calibrationStopRequested || result.cancel_requested);
  if (calibrationBusy) {
    const gains = values['frontend.type'] === 'hackrf' ?
      ` · testing LNA ${result.current_lna_gain_db} dB, VGA ${result.current_vga_gain_db} dB, RF amp ${result.current_rf_amp ? 'on' : 'off'}` :
      values['frontend.type'] === 'rtlsdr' ? ` · testing RF ${result.current_rtl_gain_tenths_db / 10} dB${result.e4000_if_gain_available ? ', IF '+result.current_rtl_if_gain_db+' dB' : ''}` : '';
    $('calibrationStatus').textContent = `${result.cancel_requested ? 'Cancelling; releasing the SDR' : 'Calibrating'}${result.device_model ? ' · '+result.device_model : ''} · ${result.tested / 3} settings measured · ${result.skipped_continuity ?? 0} skipped for I/Q continuity · ${Math.floor(result.elapsed_seconds)} s${gains}`;
    $('cancelCalibration').dataset.jobId = result.job_id;
    controls();
    return;
  }
  controls();
  if (result.state === 'idle' || calibrationTerminal === `${result.job_id}:${result.state}`) return;
  calibrationTerminal = `${result.job_id}:${result.state}`;
  if (result.state === 'failed' || result.state === 'cancelled') {
    const message = result.state === 'cancelled' ? 'Calibration cancelled. Existing gains were kept.' :
      `Calibration failed: ${result.error || 'SDR measurement failed'}. Existing gains were kept.`;
    $('calibrationStatus').textContent = message;
    notice(message, result.state === 'failed');
  } else if (!result.accepted) {
    const message = `No setting passed all three windows. Gains were kept. I/Q continuity skips ${result.skipped_continuity ?? 0}. Rejected settings (reasons can overlap): weak ${result.rejected_weak}, overload ${result.rejected_overload}, non-Gaussian ${result.rejected_distribution}, I/Q imbalance ${result.rejected_imbalance}. Best measured: ${calibrationDetails(result)}.`;
    $('calibrationStatus').textContent = message;
    notice('Gain calibration finished without an accepted setting. See the measurement details.', true);
  } else if (calibrationJobId === result.job_id && calibrationRequest) {
    if (result.revision !== revision || calibrationRequest.revision !== revision || toIni(values) !== calibrationRequest.ini) {
      $('calibrationStatus').textContent = 'Calibration completed, but the profile changed. Suggestion was not applied.';
    } else {
      const source = calibrationRequest.source;
      if (source === 'hackrf') Object.assign(values, {'hackrf.lna_gain_db':String(result.lna_gain_db), 'hackrf.vga_gain_db':String(result.vga_gain_db), 'hackrf.rf_amp':String(result.rf_amp)});
      if (source === 'rtlsdr') Object.assign(values, {'rtlsdr.auto_gain':String(result.rtl_auto_gain), 'rtlsdr.gain_tenths_db':String(result.rtl_gain_tenths_db), 'rtlsdr.if_gain_db':String(result.rtl_if_gain_db)});
      if (source === 'bladerf') values['bladerf.gain_db'] = String(result.blade_gain_db);
      deviceCaps = source === 'hackrf' ? null : {...result, source, serial:values['frontend.serial'] || '', tuning:values['frontend.center_frequency_hz'], precision:values['bladerf.format']};
      buildForm(); dirtyState(true);
      $('calibrationStatus').textContent = `Suggested ADC loading from ${result.tested / 3} settings. I/Q continuity skips ${result.skipped_continuity ?? 0}. ${calibrationDetails(result)}. GNSS sensitivity is not measured. Review before Apply & save.`;
      notice('Gain calibration completed. Review and save the suggested gains.');
    }
  } else {
    $('calibrationStatus').textContent = `Calibration completed in another page. No draft changes were applied here. ${calibrationDetails(result)}.`;
  }
  calibrationJobId = null; calibrationRequest = null;
}
async function pollCalibration() {
  if (!connected() || calibrationPolling || httpBusy) return;
  calibrationPolling = true;
  try { const result = await api('frontend/calibrate'); if (!httpBusy) renderCalibration(result); }
  catch (error) { if (calibrationBusy) $('calibrationStatus').textContent = `Calibration status unavailable: ${error.message}. Reconnecting does not cancel the SDR job.`; }
  finally { calibrationPolling = false; }
}
$('cancelCalibration').addEventListener('click', async () => {
  calibrationStopRequested = true; controls();
  try { renderCalibration(await api('frontend/calibrate/cancel', {job_id:$('cancelCalibration').dataset.jobId})); }
  catch (error) { calibrationStopRequested = false; controls(); notice(error.message, true); }
});
setInterval(pollCalibration, 750);
$('calibrateGains').addEventListener('click', async () => {
  if (!editable() || ['file','sige'].includes(values['frontend.type']) || !validateProfileFields()) return;
  const requested = {revision, ini:toIni(values), source:values['frontend.type']};
  httpBusy = true; controls();
  $('calibrationStatus').textContent = 'Starting gain calibration…';
  try {
    const result = await api('frontend/calibrate', {revision:requested.revision, ini:requested.ini});
    calibrationJobId = result.job_id; calibrationRequest = requested;
    renderCalibration(result);
  } catch (error) {
    $('calibrationStatus').textContent = error.message;
    notice(error.message, true);
  } finally { httpBusy = false; controls(); }
});
$('deviceLimits').addEventListener('click', async () => {
  if (!editable() || !validateProfileFields()) return;
  const requestId = ++capabilityRequestId;
  const keys = ['frontend.type','frontend.serial','frontend.center_frequency_hz','bladerf.format'];
  const requested = keys.map(key => values[key] || '');
  const current = () => requestId === capabilityRequestId && keys.every((key,index) => (values[key] || '') === requested[index]);
  try {
    const result = await api('frontend/capabilities', {ini: toIni(values)});
    if (!current() || !editable()) return;
    deviceCaps = { ...result, source: requested[0], serial: requested[1], tuning: requested[2], precision: requested[3] };
    buildForm(); notice(`Native device limits loaded · ${result.format}`);
  } catch(error) { if (current()) { profileRequestNotice = {message:error.message,error:true}; profileSummary(); notice(error.message, true); } }
});
$('frequencyReference').addEventListener('change',drawAnalysis);
$('autoScale').addEventListener('click',()=>{if(!(diagnosticMask()&1)||!analysisSnapshot?.dbfs.length)return;const lo=Math.floor(Math.min(...analysisSnapshot.dbfs)/10)*10,hi=Math.ceil(Math.max(...analysisSnapshot.dbfs)/10)*10+10;for(const id of ['dbMin','colourMin'])$(id).value=lo;for(const id of ['dbMax','colourMax'])$(id).value=hi;drawAnalysis();});
for(const id of ['showSpectrum','showWaterfall','showWaterfall3D'])$(id).addEventListener('change',changePlotEnabled);
$('histogramPanel').querySelector('.panel-heading').append($('showHistogram').parentElement);
$('showHistogram').parentElement.classList.add('plot-toggle');
$('showHistogram').parentElement.lastChild.textContent=' Enable';
const histogramOff=document.createElement('p');
histogramOff.className='plot-disabled muted hidden';histogramOff.textContent='I/Q histograms disabled.';
$('histogramPanel').append(histogramOff);
function syncHistogramVisibility(){
  const enabled=Boolean(monitoringLanes() & 2) && $('showHistogram').checked &&
    diagnosticEnabled('histogram_enabled');
  if(!enabled)$('histogramInfo').textContent='Off';
  for(const selector of ['.histogram-grid','.stats-grid','.table-note','.plot-footer'])
    $('histogramPanel').querySelector(selector)?.classList.toggle('hidden',!enabled);
  histogramOff.classList.toggle('hidden',enabled);
}
$('showHistogram').addEventListener('change',()=>{syncHistogramVisibility();
  if($('showHistogram').checked&&!paused&&status)renderAnalysis(status.analysis,status.revision);
  requestStatus();});
syncHistogramVisibility();
function syncWaveletVisibility() {
  const active = Boolean(monitoringLanes() & 4);
  for (const id of waveletIds) $(id+'Body').classList.toggle('hidden', !active || !waveletToggle(id).checked);
}
for(const id of waveletIds){
  waveletToggle(id).addEventListener('change',()=>{
    syncWaveletVisibility();
    if(!hasWavelet()){waveletFrame=null;waveletIdentity='';}
    drawWavelets();
    requestStatus();
  });
}
document.addEventListener('visibilitychange', () => {
  appendLiveLog({event: document.hidden ? 'tab_hidden' : 'tab_visible'});
  syncWaterfallSnapshot();
  syncScalogramSnapshot();
  resumeTelemetry();
});
window.addEventListener('focus', resumeTelemetry);
window.addEventListener('pageshow', resumeTelemetry);
$('reconnect').addEventListener('click', () => {
  terminalShutdown = true;
  quitting = false;
  status = null;
  calibrationBusy = false;
  serviceRequests = new AbortController();
  $('connection').textContent = 'Connecting';
  controls();
  connect();
});
$('exit').addEventListener('click', async () => { if (!confirm('Stop the receiver, finish recording and close the local NGene service?')) return; try { await api('shutdown', {}); quitting = true; notice('NGene is closing. Restart ngene --web to reconnect.'); } catch (error) { notice(error.message, true); } });
setInterval(() => { if (document.hidden || quitting) return; if (waiting && performance.now() - lastRequest > 4000) socket?.close(); else if (statusRequestPending||performance.now() - lastRequest >= Number($('refresh').value)) requestStatus(); }, 10);

const plotResizeObserver=new ResizeObserver(schedulePlotDraw);
for(const id of ['spectrum','waterfall','waterfall3D','histogramI','histogramQ',...waveletIds])plotResizeObserver.observe($(id));
function drawFrozenSnapshots() {
  drawFrozenWaterfall();
  drawFrozenScalogram();
}
const snapshotResizeObserver = new ResizeObserver(() => requestAnimationFrame(drawFrozenSnapshots));
for (const id of ['waterfallSnapshot','waterfallSnapshot3D','scalogramSnapshot','scalogramSnapshot3D']) {
  snapshotResizeObserver.observe($(id));
}
let observedChannelId=0,observedSent=0,observedPending=false;
receiverWorkspace = createReceiverWorkspace({
  async onOsnmaAccess(action, credentials) {
    serviceRequests.signal.throwIfAborted();
    const response = await fetch('/api/v1/osnma/' + action, {
      method: 'POST',
      headers: {'Content-Type': 'application/json', 'X-NGene-Token': token},
      cache: 'no-store',
      body: JSON.stringify(credentials), signal:serviceRequests.signal
    });
    if (!response.ok) {
      const detail = await response.json().catch(() => null);
      throw new Error(detail?.error || 'GSC request failed.');
    }
    if (action === 'download') {
      const url = URL.createObjectURL(await response.blob());
      const anchor = document.createElement('a');
      anchor.href = url;
      anchor.download = 'galileo-osnma-applicable.tar';
      anchor.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    }
  },
  onChannelInterest(id) {
    if(!connected()||observedPending||id===observedChannelId&&(!id||performance.now()-observedSent<800))return;
    observedChannelId=id;observedSent=performance.now();observedPending=true;
    api('channels/observe',{channel_id:id}).catch(()=>{}).finally(()=>{observedPending=false;});
  },
  onViewChange(view) {
    const leavingMonitor = activeWorkspaceView === 'rf' && view !== 'rf';
    activeWorkspaceView = view;
    if (leavingMonitor) {
      for (const id of plotIds) plotToggle(id).checked = false;
      for (const id of waveletIds) waveletToggle(id).checked = false;
      $('showHistogram').checked = false;
      snapshotToggle.checked = scalogramSnapshotToggle.checked = false;
      $('waterfallSnapshotBody').hidden = $('scalogramSnapshotBody').hidden = true;
      previousPlotSelection = plotSelection();
      syncPlotVisibility();
      syncHistogramVisibility();
      syncWaveletVisibility();
    }
    if (view === 'record') refreshRecordingSchedule();
    openQuickRx(false);
    if (view === 'source' && !sharedTopics.has(selectedSettings)) selectSettings('source');
    if (view === 'setup' && sharedTopics.has(selectedSettings)) selectSettings('receiver');
    requestStatus();
    if (view === 'rf') requestAnimationFrame(() => { drawAnalysis(); drawFrozenSnapshots(); });
    if (receiverWorkspace) controls();
  },
  onOpenSettings(topic) {
    if (topic === 'analysis' || topic === 'display') {
      showView('rf');
      const panel = $(topic === 'analysis' ? 'monitorSettings' : 'plotSettings');
      panel.open = true;
      panel.querySelector('summary').focus();
    } else {
      openProfileSettings(topic);
      document.querySelector(`[data-settings="${topic}"]`)?.focus();
    }
  },
  onPlotInterestChange() { requestStatus(); },
  onBrowseReplay() {
    if (!editable()) { notice('Stop the receiver before choosing another input file.', true); return; }
    openProfileSettings('source'); $('browseReplay').click();
  }
});
installParameterHelp();
connect();

/* Read-only inspection for frame troubleshooting and browser regression tests. */
export function diagnosticSnapshot(){return {sequence:analysisSequence,skipped:skippedDisplay,rejected:rejectedFrames,work:{...plotWork},waterfall:{...waterfallRender},waterfall3D:{...waterfall3DRender,history:waterfallHistory.length},history:waterfallHistory.map(row=>({...row,values:[...row.values]}))};}
export {psdIntegrity, renderAnalysis, displayFrequency};

document.querySelectorAll('[data-settings]').forEach(button => button.addEventListener('click', () => selectSettings(button.dataset.settings)));

let pickerListing = null, replaySelection = null, pickerBusy = false, pickerSession = null, pickerRequestId = 0, pickerFilterTimer = null;
/** Join paths for the receiver OS without using the browser's local filesystem. */
function pickerPath(directory, name) { return directory ? `${directory.replace(/[\\/]$/, '')}/${name}` : name; }
/** Inspect one closed CI8 selection. This request never changes or starts a receiver. */
async function inspectReplaySelection(path) {
  const requestId = ++pickerRequestId;
  replaySelection = null; $('pickerUse').disabled = true; $('pickerMetadata').replaceChildren();
  $('pickerSelection').textContent = path; $('pickerNotice').textContent = 'Reading capture metadata…';
  const result = await api('replay-files/inspect', {path});
  if (requestId !== pickerRequestId || pickerSession !== selectedSession || !$('replayFileDialog').open) return;
  replaySelection = result;
  const settings = parseIni(result.ini);
  const lines = [['Samples', pairs(result.samples)], ['Format', 'Signed int8 · I,Q interleaved']];
  if (result.metadata_available) {
    lines.push(['Metadata', result.metadata_path], ['Sample rate', `${frequencyFromHz('frontend.sample_rate_hz', settings['frontend.sample_rate_hz'])} MHz (nominal)`],
      ['SDR tuning', `${frequencyFromHz('frontend.center_frequency_hz', settings['frontend.center_frequency_hz'])} GHz`], ['Signal centre', `${frequencyFromHz('frontend.signal_frequency_hz', settings['frontend.signal_frequency_hz'])} GHz`],
      ['Digital IF', `${(Number(settings['frontend.signal_frequency_hz']) - Number(settings['frontend.center_frequency_hz'])) / 1e6} MHz`],
      ['Saved samples', result.recording_point], ['Recorded stream processing', result.recorded_conditioning],
      ['Completion', result.complete ? 'Complete' : 'Incomplete / interrupted'], ['Stream gaps', result.has_gaps ? 'Present — see sample index' : 'See session sample index'],
      ['Replay samples', 'Saved sample values are preserved']);
  } else lines.push(['Metadata', 'Not found — set sampling rate and RF parameters manually']);
  for (const [label, value] of lines) {
    const dt = document.createElement('dt'), dd = document.createElement('dd'); dt.textContent = label; dd.textContent = value; $('pickerMetadata').append(dt, dd);
  }
  $('pickerNotice').textContent = result.metadata_available ? (result.complete ? 'Metadata loaded. Review the settings before starting.' : 'Capture is marked incomplete. Review the capture/index before playback.') : 'This file has no sidecar; its stream parameters cannot be inferred from raw bytes.';
  $('pickerUse').disabled = false;
}
/** Render a bounded, filterable receiver-side directory listing using text-only names. */
function renderPickerEntries() {
  $('pickerEntries').replaceChildren();
  if (!pickerListing) return;
  const filter = $('pickerFilter').value.toLowerCase();
  const entries = pickerListing.entries.filter(entry => entry.directory || entry.name.toLowerCase().includes(filter));
  entries.sort((a,b) => Number(b.directory)-Number(a.directory) || a.name.localeCompare(b.name));
  for (const entry of entries) {
    const row = document.createElement('tr'), name = document.createElement('td'), size = document.createElement('td'), action = document.createElement('td'), button = document.createElement('button');
    name.textContent = entry.name; size.textContent = entry.directory ? 'Folder' : bytes(entry.bytes);
    button.textContent = entry.directory ? 'Open folder' : 'Select'; button.disabled = pickerBusy || !entry.selectable;
    button.title = entry.selectable ? '' : 'File is empty, incomplete as I/Q pairs, too long or currently being written';
    button.addEventListener('click', async () => {
      if (pickerBusy) return; pickerBusy = true; renderPickerEntries();
      try { const path = pickerPath(pickerListing.directory, entry.name); if (entry.directory) await browseReplayDirectory(path); else await inspectReplaySelection(path); }
      catch (error) { $('pickerNotice').textContent = error.message; }
      finally { pickerBusy = false; renderPickerEntries(); }
    }); action.append(button); row.append(name, size, action); $('pickerEntries').append(row);
  }
  if (!entries.length) { const row = document.createElement('tr'), cell = document.createElement('td'); cell.colSpan = 3; cell.textContent = 'No matching CI8 files or folders.'; row.append(cell); $('pickerEntries').append(row); }
}
/** Browse one existing receiver folder; navigation performs no filesystem writes. */
async function browseReplayDirectory(path) {
  const requestId = ++pickerRequestId;
  replaySelection = null; $('pickerUse').disabled = true;
  $('pickerSelection').textContent = 'No file selected.'; $('pickerMetadata').replaceChildren();
  $('pickerNotice').textContent = 'Reading receiver folder…';
  const body = {filter:$('pickerFilter').value}; if (path !== undefined) body.path = path;
  const result = await api('replay-files/browse', body);
  if (requestId !== pickerRequestId || pickerSession !== selectedSession || !$('replayFileDialog').open) return;
  pickerListing = result; replaySelection = null; $('pickerUse').disabled = true;
  $('pickerSelection').textContent = 'No file selected.'; $('pickerMetadata').replaceChildren();
  $('pickerDirectory').value = result.directory;
  $('pickerNotice').textContent = result.truncated ? 'Showing at most 500 entries; refine the filename filter or open a subfolder.' : 'Choose a closed .cs8, .cu8 or .sc16q11 file. Its adjacent metadata is loaded automatically.';
  renderPickerEntries();
}
/** Open selection for the currently stopped session; a table Replay action chooses replay first. */
async function openReplayPicker(directory, selectedPath) {
  if (!editable()) throw new Error('Stop the receiver before choosing another input file.');
  pickerSession = selectedSession; replaySelection = null; $('pickerFilter').value = '';
  $('replayFileDialog').showModal();
  try { await browseReplayDirectory(directory); if (selectedPath) await inspectReplaySelection(selectedPath); }
  catch (error) { $('pickerNotice').textContent = error.message; }
}
$('browseReplay').addEventListener('click', () => openReplayPicker().catch(error => notice(error.message, true)));
$('pickerClose').addEventListener('click', () => $('replayFileDialog').close());
$('replayFileDialog').addEventListener('close', () => { ++pickerRequestId; clearTimeout(pickerFilterTimer); replaySelection = null; });
$('pickerRoots').addEventListener('click', () => browseReplayDirectory('').catch(error => $('pickerNotice').textContent = error.message));
$('pickerParent').addEventListener('click', () => browseReplayDirectory(pickerListing?.parent || '').catch(error => $('pickerNotice').textContent = error.message));
$('pickerNavigation').addEventListener('submit', event => { event.preventDefault(); browseReplayDirectory($('pickerDirectory').value.trim()).catch(error => $('pickerNotice').textContent = error.message); });
$('pickerFilter').addEventListener('input', () => {
  renderPickerEntries(); clearTimeout(pickerFilterTimer);
  pickerFilterTimer = setTimeout(() => browseReplayDirectory(pickerListing?.directory).catch(error => $('pickerNotice').textContent = error.message), 180);
});
$('pickerUse').addEventListener('click', () => {
  if (!replaySelection || pickerSession !== selectedSession || !editable()) return;
  if (replaySelection.revision !== revision) { $('pickerNotice').textContent = 'The profile changed. Select the file again.'; return; }
  const draft = parseIni(replaySelection.ini);
  const keys = ['frontend.type','replay.format','replay.path','replay.start_sample','replay.sample_limit','receiver.run_seconds','receiver.mode','recording.enabled'];
  if (replaySelection.metadata_available) keys.push('frontend.sample_rate_hz','frontend.center_frequency_hz','frontend.signal_frequency_hz','hackrf.bandwidth_hz','buffer.window_samples','replay.spectrum_inverted');
  for (const key of keys) values[key] = draft[key];
  buildForm(); dirtyState(true); openProfileSettings('source');
  notice(replaySelection.metadata_available ? 'Replay metadata loaded into the draft. Review, Apply & save, then Start receiver.' : 'File selected. Set sampling rate and RF parameters, then Apply & save.');
  $('replayFileDialog').close();
});

/** Fullscreen keeps the original plot mounted so live updates and controls retain their state. */
function addPlotFullscreen() {
  const plots = document.querySelectorAll(
    '.plot-wrap canvas, .histogram-grid canvas, .caf-view canvas, .tracking-panel > svg, [data-pvt-sky], [data-pvt-map]'
  );
  let expanded = null;
  const update = () => {
    for (const button of document.querySelectorAll('.plot-fullscreen-toggle')) {
      const panel = button.closest('.plot-fullscreen');
      const active = panel === document.fullscreenElement || panel === expanded;
      button.setAttribute('aria-pressed', String(active));
      button.title = button.getAttribute('aria-label').replace(/^(?:Exit fullscreen|Fullscreen)/, active ? 'Exit fullscreen' : 'Fullscreen');
      button.setAttribute('aria-label', button.title);
      const scatter = panel.querySelector('[data-tracking-scatter]');
      if (scatter) scatter.setAttribute('viewBox', active ? '185 0 270 260' : '0 0 640 260');
    }
  };
  document.addEventListener('fullscreenchange', update);
  document.addEventListener('keydown', event => {
    if (event.key === 'Escape' && expanded) {
      const button = expanded.querySelector('.plot-fullscreen-toggle');
      expanded.classList.remove('plot-expanded');
      expanded = null;
      update();
      button.focus();
    }
  });
  for (const plot of plots) {
    const panel = plot.matches('[data-pvt-map]') ? plot : plot.parentElement;
    if (panel.classList.contains('plot-fullscreen')) continue;
    panel.classList.add('plot-fullscreen');
    let actions = panel;
    if (plot instanceof HTMLCanvasElement) {
      actions = document.createElement('div');
      actions.className = 'plot-actions';
      plot.before(actions);
      if (plotIds.includes(plot.id)) {
        const reset = document.createElement('button');
        reset.type = 'button';
        if (plot.id === 'spectrum') reset.id = 'resetPlotZoom';
        reset.className = 'plot-reset-zoom';
        reset.textContent = 'Reset zoom';
        reset.addEventListener('click', () => applyZoom(0, 1));
        actions.append(reset);
      }
      const capture = document.createElement('button');
      capture.type = 'button';
      capture.className = 'plot-snapshot';
      capture.textContent = 'PNG';
      capture.title = 'Save plot as PNG';
      capture.addEventListener('click', () => plot.toBlob(blob => {
        if (!blob) return notice('Plot export failed', true);
        const link = document.createElement('a');
        link.href = URL.createObjectURL(blob);
        link.download = (plot.id || 'ngene-plot') + '-' + Date.now() + '.png';
        link.click();
        setTimeout(() => URL.revokeObjectURL(link.href), 1000);
      }));
      actions.append(capture);
    }
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'plot-fullscreen-toggle';
    const icon = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    icon.setAttribute('viewBox', '0 0 24 24');
    icon.setAttribute('aria-hidden', 'true');
    for (const [state, shape] of [['enter','M9 4H4V9 M15 4H20V9 M4 15V20H9 M20 15V20H15'],
                                  ['exit','M4 9H9V4 M20 9H15V4 M9 20V15H4 M15 20V15H20']]) {
      const path = document.createElementNS(icon.namespaceURI, 'path');
      path.setAttribute('d', shape);
      path.setAttribute('class', 'fullscreen-' + state);
      icon.append(path);
    }
    button.append(icon);
    button.setAttribute('aria-label', 'Fullscreen ' + (plot.getAttribute('aria-label') ||
      (plot.matches('[data-pvt-map]') ? 'position map' : 'sky plot')));
    button.addEventListener('click', async () => {
      if (document.fullscreenElement === panel) {
        await document.exitFullscreen();
      } else if (expanded === panel) {
        panel.classList.remove('plot-expanded');
        expanded = null;
      } else {
        try {
          await panel.requestFullscreen();
        } catch {
          expanded?.classList.remove('plot-expanded');
          expanded = panel;
          panel.classList.add('plot-expanded');
        }
      }
      update();
    });
    actions.append(button);
  }
  update();
}
addPlotFullscreen();
