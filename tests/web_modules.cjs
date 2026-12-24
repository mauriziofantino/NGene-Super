/* Embedded service regression with paced GPS C/A replay and real browser controls. */
const assert = require('node:assert/strict');
const {spawn, execFileSync} = require('node:child_process');
const fs = require('node:fs');
const net = require('node:net');
const os = require('node:os');
const path = require('node:path');
const {chromium} = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));

async function until(read, label, timeout = 12000) {
  const end = Date.now() + timeout;
  while (Date.now() < end) {
    const value = await read();
    if (value) return value;
    await delay(50);
  }
  throw new Error('Timed out: ' + label);
}

function writeGps(file) {
  const code = [], iq = Buffer.alloc(2 * 2400000 * 4);
  let g1 = 1023, g2 = 1023, random = 177;
  for (let chip = 0; chip < 1023; chip++) {
    code.push(((g1 >> 9) ^ g2 ^ (g2 >> 7)) & 1 ? 1 : -1);
    const f1 = ((g1 >> 2) ^ (g1 >> 9)) & 1;
    const f2 = ((g2 >> 1) ^ (g2 >> 2) ^ (g2 >> 5) ^ (g2 >> 7) ^ (g2 >> 8) ^ (g2 >> 9)) & 1;
    g1 = ((g1 << 1) | f1) & 1023;
    g2 = ((g2 << 1) | f2) & 1023;
  }
  const noise = () => {
    random = (Math.imul(random, 1664525) + 1013904223) >>> 0;
    return 20 * (random / 4294967296 - 0.5);
  };
  for (let pair = 0; pair < iq.length / 2; pair++) {
    const seconds = pair / 2400000;
    const chip = code[Math.floor((231.3 + seconds * 1023000 * (1 + 1234 / 1575420000)) % 1023)];
    const phase = 2 * Math.PI * 1234 * seconds;
    iq.writeInt8(Math.round(5 * chip * Math.cos(phase) + noise()), 2 * pair);
    iq.writeInt8(Math.round(5 * chip * Math.sin(phase) + noise()), 2 * pair + 1);
  }
  fs.writeFileSync(file, iq);
}

(async () => {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'ngene-modules-'));
  const input = path.join(root, 'gps.cs8');
  const alternate = path.join(root, 'short.cs8');
  writeGps(input);
  fs.writeFileSync(alternate, Buffer.alloc(48000));
  const probe = net.createServer();
  await new Promise((resolve, reject) => {
    probe.once('error', reject);
    probe.listen(0, '127.0.0.1', resolve);
  });
  const {port} = probe.address();
  await new Promise(resolve => probe.close(resolve));
  const base = 'http://127.0.0.1:' + port;
  const executable = path.resolve(process.env.NGENE_EXECUTABLE || 'build/ngene');
  const child = spawn(executable, ['--web', '--port', String(port), '--output-dir', root], {stdio:'ignore'});
  const exited = new Promise(resolve => child.once('exit', resolve));
  let browser, token;
  const get = async route => (await fetch(base + '/api/v1/' + route)).json();
  const post = async (route, body) => {
    const response = await fetch(base + '/api/v1/' + route, {
      method:'POST', headers:{'Content-Type':'application/json','X-NGene-Token':token},
      body:JSON.stringify(body)
    });
    const data = await response.json();
    assert(response.ok, route + ' ' + JSON.stringify(data));
    return data;
  };
  const status = () => get('status');
  const wait = (predicate, label) => until(async () => {
    const sample = await status();
    return predicate(sample) && sample;
  }, label);
  const lifecycle = async route => {
    const {command_id:id} = await post(route, {revision:(await status()).revision});
    const result = await wait(sample => BigInt(sample.completed_command_id) >= BigInt(id), route);
    assert(result.command_ok, result.message);
    return result;
  };
  const configure = async (file, loop) => post('config', {
    revision:(await get('config')).revision,
    ini:`[receiver]
mode=capture
channels=4
run_seconds=0
[frontend]
type=file
sample_rate_hz=2400000
center_frequency_hz=1575420000
signal_frequency_hz=1575420000
[replay]
format=CI8
path=${file.replaceAll('\\', '/')}
realtime=true
loop=${loop}
[buffer]
window_samples=2400
ingress_blocks=128
ring_blocks=16
overflow_policy=stop
[recording]
enabled=false
directory=${root.replaceAll('\\', '/')}
prefix=modules
queue_blocks=128
[acquisition]
first_prn=7
last_prn=7
[galileo_acquisition]
first_prn=7
last_prn=7
[beidou_acquisition]
first_prn=63
last_prn=63
[analysis]
spectrum_enabled=false
histogram_enabled=true
fft_size=512
averages=1
update_hz=12
histogram_pairs=2048
histogram_bins=32
histogram_update_hz=12
`});
  const noGnss = sample => {
    assert.equal(sample.receiver_active, false);
    assert.equal(sample.acquisition.searches, '0');
    assert(!sample.tracking?.some(channel => BigInt(channel.integrations || 0)));
    assert.equal(sample.pvt.available, false);
  };
  const count = (sample, name) => BigInt(sample.analysis[name]);
  const processSample = () => {
    if (!process.env.NGENE_TEST_CPU || process.platform !== 'win32') return null;
    const output = execFileSync('powershell.exe', ['-NoProfile', '-Command',
      `Get-Process -Id ${child.pid} | ForEach-Object { '{0},{1}' -f $_.TotalProcessorTime.TotalMilliseconds,$_.WorkingSet64 }`],
    {encoding:'utf8'}).trim().split(',');
    return {cpuMs:Number(output[0]), memoryBytes:Number(output[1]), time:Date.now()};
  };
  const measure = async (name, interval = 850) => {
    if (!process.env.NGENE_TEST_CPU) return;
    const first = processSample(), source = await status();
    await delay(interval);
    const next = await status(), last = processSample();
    if (first && last) console.log(JSON.stringify({name, cpuPercentOfOneCore:
      100*(last.cpuMs-first.cpuMs)/(last.time-first.time), memoryBytes:last.memoryBytes,
      blocks:Number(BigInt(next.windows)-BigInt(source.windows)), gaps:next.gap_events,
      drops:next.known_dropped_samples}));
  };
  try {
    token = await until(async () => {
      try { return (await get('bootstrap')).token; } catch { return ''; }
    }, 'service ready');
    await configure(input, true);
    browser = await chromium.launch({headless:true,
      ...(process.env.BROWSER_EXECUTABLE ? {executablePath:process.env.BROWSER_EXECUTABLE} : {}),
      args:['--no-sandbox', ...(process.platform==='linux' ? ['--use-angle=swiftshader','--enable-unsafe-swiftshader'] : [])]});
    const page = await browser.newPage({viewport:{width:1440,height:1000}});
    const errors = [], writes = [], waves = [];
    page.on('pageerror', error => errors.push(error.message));
    page.on('request', request => { if (request.method() === 'POST') writes.push(request.url()); });
    page.on('websocket', socket => socket.on('framereceived', ({payload}) => {
      const sample = JSON.parse(String(payload));
      if (sample.analysis?.wavelet?.dbfs?.length) waves.push(sample.analysis.wavelet.sequence);
    }));
    const navigate = key => page.locator(`[data-view="${key}"]`).first().click();
    await page.goto(base);
    await until(async () => await page.locator('#connection').textContent() === 'Connected', 'browser connected');
    assert(await page.locator('#journeyView').isVisible());
    assert(await page.locator('#workspaceOverview #processed').isVisible());
    assert.equal(await page.locator('.workspace-sidebar').count(), 0);
    assert.equal(await page.locator('#workspaceOverview .module-icon').count(), 3);
    const monitorSwitch = page.getByRole('switch', {name:'Signal Monitoring enabled'});
    assert.equal(await monitorSwitch.getAttribute('aria-checked'), 'false');
    await measure('all inactive');
    await navigate('generator');
    assert.equal(await page.locator('#generatorView [data-module-action]').getAttribute('aria-disabled'), 'true');
    assert(await page.getByRole('heading', {name:'TX configuration'}).isVisible());
    assert(await page.locator('#rxStop').isVisible(), 'Shared RX controls stay accessible from TX');
    await navigate('rf');
    await page.locator('[data-open-settings="analysis"]').first().click();
    await page.getByRole('heading', {name:'Signal Monitoring', exact:true, level:1}).hover();
    await page.locator('#analysis_fft_size').focus();
    assert.match(await page.getByRole('tooltip').textContent(), /frequency-bin spacing/);
    await page.locator('#analysis_fft_size').hover();
    await page.waitForTimeout(500);
    assert(await page.getByRole('tooltip').isVisible());
    await page.getByRole('heading', {name:'Signal Monitoring', exact:true, level:1}).hover();
    assert.equal(await page.getByRole('tooltip').count(), 0, 'Tooltip hides after pointer leaves');
    assert(await page.locator('#processed').isVisible());
    await page.locator('#quickRxSettings').click();
    assert(await page.locator('#quickRxPanel').isVisible());
    assert(await page.locator('#observationView').isVisible());
    assert(!await page.locator('#configurationView').isVisible());
    assert(!await page.locator('[data-settings="receiver"]').isVisible());
    const editableField = page.locator('[name="frontend.sample_rate_hz"]');
    assert(await editableField.isEnabled());
    assert.match(await editableField.getAttribute('aria-description'), /pairs per second/);
    const missingHelp = await page.locator('#configForm, #analysisForm, #displaySettings').evaluateAll(forms =>
      forms.flatMap(form => [...form.querySelectorAll('input, select, textarea')]
        .filter(field => !field.dataset.parameter || !field.getAttribute('aria-description'))
        .map(field => field.name || field.id)));
    assert.deepEqual(missingHelp, []);
    const positionEstimator = page.locator('[name="navigation.pvt_method"]');
    assert.deepEqual(await positionEstimator.locator('option').evaluateAll(options => options.map(o => o.value)),
      ['lms', 'weighted_lms', 'kalman_static', 'kalman_dynamic', 'factor_graph']);

    await page.locator('[data-settings="rxAdvanced"]').click();
    await page.locator('[name="receiver.idle_timeout_ms"]').fill('4500');
    assert.deepEqual(writes, [], 'Navigation and an inactive configuration draft issue no commands');
    assert.equal((await status()).processed_samples, '0');
    assert.equal(await page.locator('#rxStart').textContent(), 'Apply & start streaming');
    await navigate('journey');
    await page.locator('#rxStart').click();
    await until(async () => /idle_timeout_ms=4500/.test((await get('config')).ini), 'apply settings before start');
    const sourceOnly = await wait(s => s.state === 'running' && BigInt(s.processed_samples) > 0n, 'stream without modules');
    assert(!sourceOnly.receiver_requested && !sourceOnly.monitor_requested);
    assert.equal(sourceOnly.assistance.mode, 'inactive');
    assert.equal(sourceOnly.assistance.telemetry_ready, false);
    assert(await page.locator('#journeyView').isVisible(), 'Start streaming keeps Home open');
    assert.equal(count(sourceOnly, 'sequence_id'), 0n);
    await navigate('rf');
    if (process.env.NGENE_TEST_CPU) {
      await measure('same RX, monitoring off before', 2000);
      await lifecycle('modules/monitoring/7');
      await measure('same RX, monitoring armed with no open plots', 2000);
      await page.locator('#showSpectrum').check();
      await page.locator('#showHistogram').check();
      await page.locator('#showScalogram').check();
      await wait(sample => count(sample, 'histogram_sequence') > 0n, 'all monitoring lanes warm');
      await post('analysis/waterfall-snapshot', {run_id:sourceOnly.run_id, enabled:true});
      await measure('same RX, all monitoring lanes and snapshot history on', 2000);
      await lifecycle('modules/monitoring/off');
      await measure('same RX, monitoring off after', 2000);
      assert.equal((await status()).run_id, sourceOnly.run_id);
      await page.locator('#showSpectrum').uncheck();
      await page.locator('#showHistogram').uncheck();
      await page.locator('#showScalogram').uncheck();
    }
    await page.locator('#observationView [data-module-action="monitoring"]').click();
    const activeWithoutPlots = await wait(s => s.monitor_active_mask === 7, 'monitoring armed');
    await delay(400);
    const idlePlots = await status();
    assert(BigInt(idlePlots.processed_samples) > BigInt(activeWithoutPlots.processed_samples));
    assert.equal(count(idlePlots,'sequence'), count(activeWithoutPlots,'sequence'),
      'armed Monitoring with every plot closed must do no work');
    await navigate('setup');
    await page.locator('#start').click();
    await navigate('rf');
    const combined = await wait(s => s.receiver_active && s.monitor_active_mask === 7 &&
      s.tracking?.some(channel => channel.active && BigInt(channel.integrations) > 0n), 'independent modules and GPS tracking');
    assert.equal(combined.run_id, sourceOnly.run_id);
    assert.equal(combined.assistance.mode, 'replay');
    assert.equal(combined.assistance.configured_mode, 'cold');
    assert(await page.locator('#scalogramBody').isHidden(), 'Opening Monitoring keeps the scalogram closed');
    await page.locator('#showScalogram').check();
    await until(() => new Set(waves).size >= 2, 'live scalogram frames with tracking active');
    await navigate('setup');
    assert(await page.locator('#gnssNavigation').isVisible());
    assert(!await page.locator('#monitorNavigation').isVisible());
    assert.equal(await page.locator('#gnssNavigation [data-view=acquisition]').count(), 0);
    await navigate('tracking');
    const tracked = combined.tracking.find(channel => channel.active && channel.prn === 7);
    assert(tracked.acquisition_seed?.confirmed);
    await page.locator('[data-channel-overview] a[href="#tracking/' + tracked.channel_id + '"]').click();
    await until(async () => /Acquisition: confirmed/.test(await page.locator('[data-satellite-acquisition]').textContent()), 'assignment acquisition displayed during tracking');
    await until(async () => await page.locator('[data-channel-search-space] canvas').evaluateAll(canvases =>
      canvases.length === 2 && canvases.every(canvas => canvas.dataset.prn === '7')), 'rendered channel acquisition maps');
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.screenshot({path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'tracking-acquisition.png'), fullPage:true});
    for (const route of ['tracking', 'navigation', 'osnma', 'pvt']) {
      await navigate(route);
      assert(await page.locator(`[data-workspace-view="${route}"]`).isVisible());
    }
    await navigate('rf');
    assert(await page.locator('#monitorNavigation').isVisible());
    assert(!await page.locator('#gnssNavigation').isVisible());
    assert.equal((await status()).run_id, combined.run_id);
    await page.locator('#rxStop').click();
    await wait(s => s.state === 'stopped' && !s.receiver_requested && !s.monitor_requested, 'integrated stop');
    await page.locator('#computeHistogram').uncheck();
    await page.locator('#computeWavelet').uncheck();
    waves.length = 0;
    await page.locator('#observationView [data-module-action="monitoring"]').click();
    await wait(s => s.monitor_active_mask === 1, 'PSD enabled');
    for (const id of ['showSpectrum','showWaterfall','showWaterfall3D']) await page.locator('#'+id).check();
    const monitoring = await wait(s => s.monitor_active_mask === 1 && count(s,'sequence_id') > 0n, 'PSD only');
    noGnss(monitoring);
    await until(() => page.locator('#spectrumBody').isVisible(), 'Monitoring telemetry opens the spectrum despite the stored legacy PSD flag');
    await page.locator('#zoomCenter').fill('50');
    await page.locator('#zoomFactor').selectOption('4');
    await page.locator('#zoomFftForm button[type=submit]').click();
    await until(async () => /Usable span/.test(await page.locator('#zoomFftStatus').textContent()), 'numeric zoom FFT');
    assert.equal((await get('analysis/config')).analysis.zoom_offset_hz, 50000);
    await page.locator('#zoomPowerUnits').selectOption('dbfs_hz');
    await until(async () => {
      const config = (await get('analysis/config')).analysis;
      return config.units === 'dbfs_hz' && config.zoom_factor === 4 && config.zoom_offset_hz === 50000;
    }, 'comparable PSD scale keeps the selected band');
    await page.locator('#zoomFftArithmetic').click();
    for (const mode of ['integer_precise', 'float', 'integer_scaled']) {
      await page.locator('#analysis_fft_mode').selectOption(mode);
      await page.locator('#applyAnalysis').click();
      await until(async () => {
        const config = (await get('analysis/config')).analysis;
        return config.fft_mode === mode && config.zoom_factor === 4 && config.zoom_offset_hz === 50000 &&
          (await page.locator('#fftBackend').textContent()).startsWith(mode);
      }, 'live zoom with ' + mode);
    }
    const beforeLargeZoom = (await get('analysis/config')).analysis;
    await page.locator('#analysis_fft_size').selectOption('65536');
    await page.locator('#analysis_averages').fill('4');
    await page.locator('#applyAnalysis').click();
    await until(async () => (await get('analysis/config')).analysis.fft_size === 65536, '65536 FFT points');
    await page.locator('#zoomFactor').selectOption('32');
    await page.locator('#zoomFftForm button[type=submit]').click();
    await wait(s => s.analysis.fft_size === 65536 && s.analysis.bin_hz === 2400000 / 32 / 65536 &&
      s.analysis.dbfs.length === 1024, '65536-point zoom at ×32');
    assert.equal((await get('analysis/config')).analysis.averages, 1);
    assert.equal(await page.locator('#analysis_averages').inputValue(), '1');
    await page.locator('#zoomFactor').selectOption('4');
    await page.locator('#zoomFftForm button[type=submit]').click();
    await until(async () => (await get('analysis/config')).analysis.zoom_factor === 4, 'restore original zoom');
    await page.locator('#analysis_fft_size').selectOption(String(beforeLargeZoom.fft_size));
    await page.locator('#analysis_averages').fill(String(beforeLargeZoom.averages));
    await page.locator('#applyAnalysis').click();
    await until(async () => /Usable span/.test(await page.locator('#zoomFftStatus').textContent()) &&
      (await status()).analysis.fft_size === beforeLargeZoom.fft_size, 'restore original FFT size');
    await page.locator('#monitorSettings > summary').click();
    await page.locator('#spectrum').scrollIntoViewIfNeeded();
    const spectrumBox = await page.locator('#spectrum').boundingBox();
    await page.mouse.move(spectrumBox.x + spectrumBox.width * 0.45, spectrumBox.y + 70);
    await page.mouse.down();
    await page.mouse.move(spectrumBox.x + spectrumBox.width * 0.55, spectrumBox.y + 70, {steps:4});
    await page.mouse.up();
    await until(async () => (await get('analysis/config')).analysis.zoom_factor > 4, 'mouse-selected zoom FFT');
    const pngButton = page.locator('#spectrumWrap .plot-snapshot');
    const [normalDownload] = await Promise.all([page.waitForEvent('download'), pngButton.click()]);
    assert.equal(fs.readFileSync(await normalDownload.path()).subarray(0, 8).toString('hex'), '89504e470d0a1a0a');
    await page.locator('#spectrumWrap .plot-fullscreen-toggle').click();
    const [download] = await Promise.all([page.waitForEvent('download'), page.locator('#spectrumWrap .plot-snapshot').click()]);
    assert.match(download.suggestedFilename(), /^spectrum-.*\.png$/);
    assert.equal(await download.failure(), null);
    assert.equal(await page.locator('#waterfallBody .plot-reset-zoom, #waterfall3DBody .plot-reset-zoom').count(), 2);
    await page.locator('#resetPlotZoom').click();
    await until(async () => (await get('analysis/config')).analysis.zoom_factor === 1, 'full-band reset in fullscreen');
    await page.locator('#spectrumWrap .plot-fullscreen-toggle').click();
    const canvasBox = await page.locator('#spectrum').boundingBox();
    const controlsBox = await page.locator('#spectrumWrap .plot-actions').boundingBox();
    assert(controlsBox.y + controlsBox.height <= canvasBox.y, 'plot actions stay outside the graph');
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.locator('#spectrumWrap').screenshot({path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'spectrum-reset.png')});
    const waterfallResets = [['showWaterfall','#waterfallBody'], ['showWaterfall3D','#waterfall3DBody']];
    for (const [toggle, panel] of waterfallResets) {
      await page.locator('#' + toggle).check();
      await page.locator('#zoomFactor').selectOption('4');
      await page.locator('#zoomFftForm button[type=submit]').click();
      await until(async () => (await get('analysis/config')).analysis.zoom_factor === 4, 'zoom shared with ' + panel);
      await page.locator(panel + ' .plot-reset-zoom').click();
      await until(async () => (await get('analysis/config')).analysis.zoom_factor === 1, 'band restored from ' + panel);
    }
    const beforeSnapshot = (await get('analysis/config')).analysis;
    await page.locator('#showWaterfallSnapshot').check();
    await until(async () => !(await page.locator('#captureWaterfallSnapshot').isDisabled()),
      'snapshot history armed during streaming');
    assert(await page.locator('#waterfallSnapshotPlots').isHidden(), 'arming performs no STFT');
    await delay(250);
    const oversized = await post('analysis/waterfall-snapshot', {run_id:monitoring.run_id,
      duration_us:500, fft_size:65536, overlap_percent:50});
    assert.equal(oversized.fft_size, 512, 'server also clamps the FFT at 2.4 Msps');
    assert.equal(oversized.pairs, 1200);
    await assert.rejects(post('analysis/waterfall-snapshot', {run_id:monitoring.run_id,
      duration_us:501, fft_size:512, overlap_percent:50}), /duration_us/);
    assert.equal(await page.locator('#snapshotDuration').inputValue(), '500');
    assert.equal(await page.locator('#snapshotFft').inputValue(), '512');
    await page.locator('#snapshotDuration').fill('10');
    await page.locator('#snapshotDuration').press('Tab');
    assert.equal(await page.locator('#snapshotFft').inputValue(), '16');
    await page.locator('#snapshotDuration').fill('500');
    await page.locator('#snapshotFft').selectOption('512');
    await page.locator('#snapshotOverlap').selectOption('75');
    const snapshotRequests = [];
    page.on('request', request => {
      if (request.url().endsWith('/analysis/waterfall-snapshot') && request.postDataJSON()?.duration_us) {
        snapshotRequests.push(Date.now());
      }
    });
    const captureResponse = page.waitForResponse(response => response.url().endsWith('/analysis/waterfall-snapshot'));
    await page.locator('#captureWaterfallSnapshot').click();
    const captured = await captureResponse;
    assert.equal(captured.status(), 200, await captured.text());
    const frame = await captured.json();
    assert.equal(frame.fft_size, 512);
    assert.equal(frame.hop, 128);
    assert.equal(frame.pairs, 1200);
    assert.equal(frame.levels_hex.length, 2 * frame.bins * frame.frames);
    await until(async () => /Hann.*step/.test(await page.locator('#waterfallSnapshotStatus').textContent()),
      'both waterfall snapshots rendered');
    const waterfallMap = await page.locator('#waterfallSnapshot').boundingBox();
    const waterfallRelief = await page.locator('#waterfallSnapshot3D').boundingBox();
    assert(waterfallMap.x < waterfallRelief.x && waterfallMap.y === waterfallRelief.y,
      'waterfall snapshots sit side by side');
    const frozenWaterfallMap = page.locator('#waterfallSnapshot');
    const waterfallMapPixels = () => frozenWaterfallMap.evaluate(canvas => canvas.toDataURL());
    const originalWaterfallMap = await waterfallMapPixels();
    const frozenWaterfallPanel = page.locator('.plot-wrap').filter({has:frozenWaterfallMap});
    const fullscreenWaterfall = frozenWaterfallPanel.locator('.plot-fullscreen-toggle');
    const originalWaterfallWidth = await frozenWaterfallMap.evaluate(canvas => canvas.width);
    await fullscreenWaterfall.click();
    await until(() => frozenWaterfallMap.evaluate(canvas => canvas.width > 1000),
      'frozen waterfall redraws in fullscreen');
    await fullscreenWaterfall.click();
    await until(async () => await frozenWaterfallMap.evaluate(canvas => canvas.width) === originalWaterfallWidth,
      'frozen waterfall restores its original size');
    assert.equal(await waterfallMapPixels(), originalWaterfallMap, 'fullscreen preserves the waterfall capture');
    assert.deepEqual((await get('analysis/config')).analysis, beforeSnapshot);
    assert.equal((await status()).run_id, monitoring.run_id);
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.locator('#waterfallSnapshotBody').screenshot({
      path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'waterfall-snapshot.png')
    });
    await delay(1100);
    assert.equal(snapshotRequests.length, 1, 'zero repeat time captures one window');
    await page.locator('#snapshotRepeat').fill('1');
    await page.locator('#captureWaterfallSnapshot').click();
    await until(() => snapshotRequests.length >= 3, 'waterfall captures repeat');
    assert(snapshotRequests[2] - snapshotRequests[1] >= 900, 'captures follow the selected interval');
    assert.equal(await page.locator('#captureWaterfallSnapshot').textContent(), 'Stop');
    await page.locator('#captureWaterfallSnapshot').click();
    const stoppedCount = snapshotRequests.length;
    await delay(1200);
    assert.equal(snapshotRequests.length, stoppedCount, 'stop cancels the next snapshot');
    await page.locator('#showWaterfallSnapshot').uncheck();
    assert(!await page.locator('#quickRxPanel').isVisible());
    assert.equal(count(monitoring,'histogram_sequence'), 0n);
    await navigate('journey');
    await until(async () => await monitorSwitch.getAttribute('aria-checked') === 'true', 'Home switch armed');
    await delay(400);
    const hiddenMonitoring = await status();
    await delay(500);
    assert.equal(count(await status(),'sequence'), count(hiddenMonitoring,'sequence'),
      'leaving the workspace stops the selected kernels');
    assert.equal(hiddenMonitoring.run_id, monitoring.run_id);
    await navigate('rf');
    for (const id of ['showSpectrum','showWaterfall','showWaterfall3D','showHistogram',
      'showScalogram','showScalogram3D','showWaterfallSnapshot','showScalogramSnapshot'])
      assert(!await page.locator('#'+id).isChecked(), id + ' is closed on reentry');
    await page.locator('#showSpectrum').check();
    await page.locator('#showWaterfall').check();
    const sharedPsd = await wait(s => count(s,'sequence_id') > count(hiddenMonitoring,'sequence_id'), 'shared PSD restarted');
    await page.locator('#showSpectrum').uncheck();
    await wait(s => count(s,'sequence_id') > count(sharedPsd,'sequence_id'), 'waterfall still needs PSD');
    await page.locator('#showWaterfall').uncheck();
    await delay(400);
    const withoutPsd = await status();
    await page.locator('#computeHistogram').check();
    await page.locator('#showHistogram').check();
    await wait(s => count(s,'histogram_sequence') > 0n, 'histograms enabled').catch(async error => { const s = await status(); throw new Error(error.message + ' | ' + JSON.stringify({state:s.state, mask:s.monitor_mask, active:s.monitor_active_mask, message:s.message, writes, notice:await page.locator('#notice').textContent(), errors})); });
    assert.equal(count(await status(),'sequence_id'), count(withoutPsd,'sequence_id'),
      'histogram keeps running without PSD');
    await page.locator('#showHistogram').uncheck();
    await delay(400);
    const withoutPlots = await status();
    await delay(500);
    assert.equal(count(await status(),'sequence'), count(withoutPlots,'sequence'),
      'closing the histogram stops its calculation');
    await page.locator('#computeWavelet').check();
    await wait(s => s.monitor_active_mask === 7 && s.command_id === s.completed_command_id, 'wavelet lane enabled')
      .catch(async error => { const s = await status(); throw new Error(error.message + ' | ' + JSON.stringify({
        state:s.state, requested:s.monitor_mask, active:s.monitor_active_mask, writes, notice:await page.locator('#notice').textContent(), errors
      })); });
    waves.length = 0;
    await page.locator('#showScalogram').check();
    await page.locator('#showScalogram3D').check();
    await until(() => new Set(waves).size >= 2, 'wavelet frames');
    await page.locator('#waveletPairs').selectOption('4096');
    await page.locator('#waveletScales').fill('16');
    await page.locator('#waveletTimes').fill('48');
    await page.locator('#waveletLow').fill('2');
    await page.locator('#waveletHigh').fill('20');
    await page.locator('#waveletRate').fill('2');
    const waveletRun = (await status()).run_id;
    for (const family of ['morse', 'paul', 'shannon', 'morlet']) {
      await page.locator('#waveletFamily').selectOption(family);
      const hasOrder = family === 'morse' || family === 'paul';
      assert.equal(await page.locator('#waveletOrder').isVisible(), hasOrder);
      if (hasOrder) await page.locator('#waveletOrder').fill('8');
      await page.locator('#applyWavelet').click();
      await until(async () => await page.locator(`#scalogram[data-wavelet="${family}"], #scalogram3D[data-wavelet="${family}"]`).count() === 2,
        'both scalograms render ' + family);
      const {analysis} = await get('analysis/config');
      assert.equal(analysis.wavelet_family, family);
      assert.deepEqual([analysis.wavelet_pairs, analysis.wavelet_scales, analysis.wavelet_times,
        analysis.wavelet_low_percent, analysis.wavelet_high_percent, analysis.wavelet_rate_hz], [4096, 16, 48, 2, 20, 2]);
      assert((await get('config')).ini.includes('wavelet_family=' + family));
      if (hasOrder) assert.equal(analysis.wavelet_order, 8);
    }
    await page.locator('#showScalogram').uncheck();
    const sharedWavelet = waves.at(-1);
    await until(() => waves.at(-1) !== sharedWavelet, '3D alone keeps wavelet running');
    await page.locator('#showScalogram3D').uncheck();
    await delay(400);
    const withoutWavelet = await status();
    await delay(500);
    assert.equal(count(await status(),'sequence'),count(withoutWavelet,'sequence'),
      'closing both scalograms stops wavelet with the lane still selected');
    await page.locator('#pausePlot').click();
    const beforeCapture = BigInt(waves.at(-1));
    await page.locator('#showScalogramSnapshot').check();
    assert(await page.locator('#scalogramSnapshotPlots').isHidden());
    const captureScalogram = page.locator('#captureScalogramSnapshot');
    const frozenScalograms = page.locator('#scalogramSnapshot, #scalogramSnapshot3D');
    const scalogramSequences = () => frozenScalograms.evaluateAll(
      canvases => canvases.map(canvas => canvas.dataset.waveletSequence));
    const nextScalogram = previous => until(async () => {
      const [map, relief] = await scalogramSequences();
      return map && map === relief && BigInt(map) > previous ? BigInt(map) : null;
    }, 'matching frozen scalograms from a new wavelet frame');
    await captureScalogram.click();
    const single = await nextScalogram(beforeCapture);
    assert.equal(await captureScalogram.textContent(), 'Start');
    const scalogramMap = await frozenScalograms.first().boundingBox();
    const scalogramRelief = await frozenScalograms.last().boundingBox();
    assert(scalogramMap.x < scalogramRelief.x && scalogramMap.y === scalogramRelief.y,
      'scalogram snapshots sit side by side');
    await page.setViewportSize({width:680,height:950});
    const narrowMap = await frozenScalograms.first().boundingBox();
    const narrowRelief = await frozenScalograms.last().boundingBox();
    assert(narrowMap.y < narrowRelief.y && narrowMap.x === narrowRelief.x,
      'snapshots stack on narrow displays');
    await page.setViewportSize({width:1440,height:1000});
    const frozenRelief = page.locator('.plot-wrap').filter({has:page.locator('#scalogramSnapshot3D')});
    await frozenRelief.locator('.plot-fullscreen-toggle').click();
    await until(() => frozenScalograms.last().evaluate(canvas => canvas.width > 1000),
      'frozen scalogram redraws in fullscreen');
    const [scalogramPng] = await Promise.all([page.waitForEvent('download'), frozenRelief.locator('.plot-snapshot').click()]);
    assert.match(scalogramPng.suggestedFilename(), /^scalogramSnapshot3D-.*.png$/);
    const png = fs.readFileSync(await scalogramPng.path());
    assert.equal(png.subarray(0,8).toString('hex'), '89504e470d0a1a0a');
    assert(png.readUInt32BE(16) > 1000, 'PNG uses fullscreen resolution');
    await frozenRelief.locator('.plot-fullscreen-toggle').click();
    assert.deepEqual(await scalogramSequences(), [String(single),String(single)]);
    await page.locator('#scalogramSnapshotRepeat').fill('1');
    await captureScalogram.click();
    const repeated = await nextScalogram(single);
    await nextScalogram(repeated);
    assert.equal(await captureScalogram.textContent(), 'Stop');
    await captureScalogram.click();
    const stoppedScalograms = await scalogramSequences();
    await delay(1150);
    assert.deepEqual(await scalogramSequences(), stoppedScalograms, 'stopping repeat keeps the pair frozen');
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.locator('#scalogramSnapshotBody').screenshot({
      path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'scalogram-snapshot.png')
    });
    await captureScalogram.click();
    await navigate('journey');
    await navigate('rf');
    assert.equal(await captureScalogram.textContent(), 'Start', 'leaving the view cancels repeat');
    await page.locator('#pausePlot').click();
    await page.locator('#showScalogram').check();
    await page.locator('#showScalogram3D').check();

    for (const [points, mode] of [['32768', 'integer_precise'], ['65536', 'integer_scaled']]) {
      await page.locator('#waveletPairs').selectOption(points);
      await page.locator('#waveletFftMode').selectOption(mode);
      const previous = waves.at(-1);
      await page.locator('#applyWavelet').click();
      await until(async () => (await get('analysis/config')).analysis.wavelet_pairs === Number(points), 'wavelet settings applied');
      await until(() => waves.at(-1) !== previous, 'scalogram frame for ' + points + ' ' + mode);
      const {analysis} = await get('analysis/config');
      assert.equal(analysis.wavelet_pairs, Number(points));
      assert.equal(analysis.wavelet_fft_mode, mode);
    }
    assert.equal((await status()).run_id, waveletRun);
    await page.locator('#showScalogram3D').uncheck();
    await page.locator('#computeWavelet').uncheck();
    await wait(s => s.monitor_active_mask === 3 && s.command_id === s.completed_command_id, 'wavelet stopped');
    await delay(350);
    const lastWave = waves.at(-1);
    await delay(450);
    assert.equal(waves.at(-1), lastWave);

    const channelTracking = s => s.tracking?.some(channel => channel.active && BigInt(channel.integrations) > 0n);
    await navigate('setup');
    assert(!await page.locator('[name="frontend.sample_rate_hz"]').isVisible());
    assert(await page.locator('#gnssNavigation').isVisible());
    const channels = page.locator('[name="receiver.channels"]');
    await until(() => channels.isEnabled(), 'GNSS draft editable while only the Monitor is active').catch(async error => {
      const s = await status();
      throw Error(error.message + ' | ' + JSON.stringify({state:s.state, requested:s.receiver_requested,
        active:s.receiver_active, error:s.receiver_error, notice:await page.locator('#configLockReason').textContent(), errors,
        input:await channels.evaluate(node => node.outerHTML)}));
    });
    const originalChannels = await channels.inputValue();
    await channels.fill(String(Number(originalChannels) + 1));
    assert(await page.locator('#apply').isEnabled());
    assert(await page.locator('#exportIni').isEnabled());
    assert(await page.locator('#start').isEnabled());
    assert.match((await get('config')).ini, new RegExp('channels=' + originalChannels + '\\b'));
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.screenshot({path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'receiver-draft-with-monitor.png'), fullPage:true});
    await page.locator('#start').click();
    const both = await wait(s => s.receiver_active && s.monitor_active_mask === 3 && channelTracking(s), 'shared GPS tracking and RF');
    assert.match((await get('config')).ini, new RegExp('channels=' + (Number(originalChannels) + 1) + '\\b'));
    await until(() => channels.isEnabled(), 'Next-run receiver draft remains editable during tracking');
    await page.locator('[data-settings="navigation"]').click();
    const startMode = page.locator('[name="navigation.start_mode"]');
    const originalMode = await startMode.inputValue();
    const draftMode = originalMode === 'cold' ? 'warm' : 'cold';
    await startMode.selectOption(draftMode);
    const downloadReady = page.waitForEvent('download');
    await page.locator('#exportIni').click();
    const exported = await downloadReady;
    assert(fs.readFileSync(await exported.path(), 'utf8').includes('start_mode=' + draftMode));
    assert((await get('config')).ini.includes('start_mode=' + originalMode));
    await page.locator('#apply').click();
    await until(async () => (await get('config')).ini.includes('start_mode=' + draftMode), 'save active receiver profile');
    assert.equal((await status()).run_id, both.run_id);
    await startMode.selectOption(originalMode);
    await page.locator('#apply').click();
    await until(async () => (await get('config')).ini.includes('start_mode=' + originalMode), 'restore saved receiver mode');
    if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.screenshot({path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'receiver-configuration-running.png'), fullPage:true});
    await measure('GNSS and monitoring');
    await lifecycle('recording/start');
    const captureTogether = await wait(s => channelTracking(s) && BigInt(s.written_samples) > 0n, 'shared capture during tracking');
    assert.equal(captureTogether.run_id, both.run_id);
    assert.equal(captureTogether.monitor_active_mask, 3);
    const captureClosed = await lifecycle('recording/stop');
    assert.equal(captureClosed.run_id, both.run_id);
    assert(captureClosed.receiver_active);
    await navigate('tracking');
    await navigate('generator');
    const afterNavigation = await wait(s => channelTracking(s) && BigInt(s.windows) > BigInt(both.windows), 'tracking across workspaces');
    assert.equal(afterNavigation.run_id, both.run_id);
    const off = await lifecycle('modules/receiver/off');
    noGnss(off);
    await navigate('rf');
    await page.locator('#showSpectrum').check();
    await page.locator('#showHistogram').check();
    const later = await wait(s => count(s,'sequence_id') > count(off,'sequence_id'), 'PSD available after receiver shutdown');
    noGnss(later);
    assert.equal(later.run_id, both.run_id);
    await measure('monitoring after GNSS off');
    await lifecycle('modules/receiver/on');
    await wait(s => channelTracking(s) && s.run_id === both.run_id, 'fresh GPS acquisition');
    await navigate('rf');
    await page.locator('#showWaterfallSnapshot').check();
    await page.locator('#snapshotRepeat').fill('0');
    await until(async () => !(await page.locator('#captureWaterfallSnapshot').isDisabled()),
      'snapshot armed before monitoring stop');
    await delay(250);
    await page.locator('#captureWaterfallSnapshot').click();
    await until(() => page.locator('#waterfallSnapshotPlots').isVisible(), 'snapshot displayed before monitoring stop');
    assert(await page.locator('#spectrum').isVisible());
    assert(await page.locator('#histogramI').isVisible());
    const receiverOnly = await lifecycle('modules/monitoring/off');
    const rfPlots = page.locator('#spectrum, #waterfall, #waterfall3D, #scalogram, #scalogram3D, #histogramI, #histogramQ, #waterfallSnapshotPlots, #scalogramSnapshotPlots');
    await until(async () => (await rfPlots.evaluateAll(plots => plots.filter(plot => plot.getClientRects().length).length)) === 0,
      'monitoring stop hides live and frozen RF plots');
    assert(await page.locator('#waveletFamily').isVisible());
    assert(await page.locator('#showSpectrum').isChecked());
    await page.locator('#showWaterfallSnapshot').uncheck();
    const snapshotPost = body => fetch(base + '/api/v1/analysis/waterfall-snapshot', {
      method:'POST', headers:{'Content-Type':'application/json','X-NGene-Token':token},
      body:JSON.stringify({run_id:both.run_id, ...body})
    });
    assert.equal((await snapshotPost({enabled:true})).status, 409);
    const snapshotWindow = {duration_us:500, fft_size:512, overlap_percent:75};
    assert.equal((await snapshotPost(snapshotWindow)).status, 409);
    assert(receiverOnly.receiver_active);
    await delay(500);
    const stillReceiving = await status();
    assert(stillReceiving.receiver_active);
    assert.equal(stillReceiving.monitor_active_mask, 0);
    for (const sequence of ['sequence_id','histogram_sequence']) {
      assert.equal(count(stillReceiving,sequence), count(receiverOnly,sequence));
    }
    await measure('GNSS only');
    const restartedMonitor = await lifecycle('modules/monitoring/1');
    assert.equal(restartedMonitor.run_id, both.run_id);
    assert.equal((await snapshotPost(snapshotWindow)).status, 409, 'restart requires a fresh arm');
    await page.locator('#rxStop').click();
    const stopped = await wait(s => s.state === 'stopped' && !s.receiver_requested && !s.monitor_requested, 'shared RX stop');
    assert(!stopped.receiver_active);

    const recording = await lifecycle('recording/start');
    noGnss(recording);
    assert.equal(recording.monitor_active_mask, 0);
    await wait(s => BigInt(s.written_samples) > 0n, 'recording-only samples');
    await measure('recording only');
    const flushed = await lifecycle('recording/stop');
    assert.equal(flushed.state, 'stopped');
    assert(BigInt(flushed.written_samples) > 0n);
    const files = (await get('files')).files.filter(file => file.closed && file.name.startsWith('modules_') && file.name.endsWith('.cs8'));
    assert(files.length >= 2, 'Concurrent and independent captures were closed');
    const original = fs.readFileSync(input);
    for (const file of files) {
      const prefix = fs.readFileSync(path.join(root, file.name)).subarray(0, 64);
      assert.equal(prefix.length, 64);
      assert(original.includes(prefix), 'The native capture contains the unchanged common input');
    }
    const lowRateProfile = await get('config');
    await post('config', {revision:lowRateProfile.revision,
      ini:lowRateProfile.ini.replace('sample_rate_hz=2400000', 'sample_rate_hz=100000')});
    await post('stream/start/1', {revision:(await status()).revision});
    const lowRate = await wait(s => s.state === 'running' && s.receiver_error &&
      s.monitor_active_mask === 1 && count(s, 'sequence_id') > 0n, 'monitoring survives incompatible GNSS rate');
    assert.match(lowRate.message, /acquisition rate/i);
    assert(!lowRate.receiver_active);
    await lifecycle('receiver/stop');
    await configure(alternate, false);
    const saved = await get('config');
    assert(saved.ini.includes('short.cs8'));
    await lifecycle('modules/monitoring/1');
    const eof = await wait(s => s.state === 'stopped' && s.monitor_requested, 'finite replay EOF');
    assert.equal(eof.monitor_active_mask, 0);
    assert(eof.input_ended);
    assert(BigInt(eof.processed_samples) > 0n);
    await configure(path.join(root, 'missing.cs8'), false);
    await post('modules/monitoring/1', {revision:(await status()).revision});
    const failed = await wait(s => s.state === 'error', 'unavailable source');
    assert.equal(failed.monitor_active_mask, 0);
    noGnss(failed);
    if (!(await get('bootstrap')).sige) {
      await navigate('rf');
      const current = await get('config');
      await post('config', {revision:current.revision, ini:current.ini
        .replace('type=file', 'type=sige')
        .replace('sample_rate_hz=2400000', 'sample_rate_hz=8183800')
        .replace('center_frequency_hz=1575420000', 'center_frequency_hz=1575381500')});
      // This case starts from the profile installed above through the API.
      await page.reload();
      await until(() => page.locator('#sourceUnavailable').isVisible(), 'unsupported SiGe warning');
      assert.match(await page.locator('#sourceUnavailable').textContent(), /SiGe.*MULTISDR=ON/);
      assert(await page.locator('#recordStart').isDisabled());
      await navigate('setup');
      assert(await page.locator('#start').isDisabled());
      await page.locator('#quickRxSettings').click();
      assert(await page.locator('[name="frontend.type"]').isEnabled(), 'Unsupported saved source can be changed');
    }
    if (process.env.NGENE_TEST_SIGE_ABSENT) {
      assert((await get('bootstrap')).sige);
      await navigate('setup');
      const current = await get('config');
      const sige = await post('config', {revision:current.revision, ini:current.ini
        .replace('type=file', 'type=sige')
        .replace('sample_rate_hz=2400000', 'sample_rate_hz=8183800')
        .replace('center_frequency_hz=1575420000', 'center_frequency_hz=1575381500')
        .replace(/(\[analysis\][\s\S]*?^fft_size=)\d+/m, (_, key) => key + '16384')});
      assert.equal((await get('analysis/config')).analysis.fft_size, 16384);
      await page.reload();
      const channels = page.locator('[name="receiver.channels"]');
      await until(async () => await channels.isEnabled() &&
        await page.locator('#configBadge').textContent() === 'r' + sige.revision, 'SiGe profile loaded and GNSS settings editable');
      await channels.fill('5');
      await page.locator('#apply').click();
      await until(async () => /\bchannels=5\b/.test((await get('config')).ini), 'SiGe Receiver profile applied offline')
        .catch(async error => { throw Error(error.message + ' | ' + await page.locator('#configMessage').textContent()); });
      await navigate('rf');
      const resume = page.locator('#observationView [data-module-resume="monitoring"]');
      await (await resume.isVisible() ? resume : page.locator('#observationView [data-module-action="monitoring"]')).click();
      const absent = await wait(s => s.state === 'error' && /SiGe USB device not found/.test(s.message), 'SiGe unavailable');
      assert.deepEqual(absent.analysis.dbfs, []);
      assert.equal(absent.analysis.sequence_id, '0');
      if (process.env.NGENE_WORKSPACE_SCREENSHOTS) await page.screenshot({path:path.join(process.env.NGENE_WORKSPACE_SCREENSHOTS, 'monitor-sige-absent.png'), fullPage:true});
      await navigate('setup');
      await until(() => channels.isEnabled(), 'GNSS settings editable after failed SiGe start');
      await page.reload();
      await until(async () => await channels.isEnabled() && await channels.inputValue() === '5', 'applied Receiver parameters survive reload');
    }
    assert.deepEqual(errors, []);
    console.log('PASS: module lifecycle, paced GPS replay, processing counters, recording, source change and contextual help');
  } finally {
    await browser?.close();
    if (token) await post('shutdown', {}).catch(() => {});
    await Promise.race([exited, delay(2500)]);
    if (child.exitCode === null) child.kill();
    await exited;
    fs.rmSync(root, {recursive:true, force:true});
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
