/* Browser regression for the S3 RX profiles, one-step GNSS start and live JSON export. */
const assert = require('node:assert/strict');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const {spawn} = require('node:child_process');
const {chromium} = require(process.env.PLAYWRIGHT_MODULE || 'playwright');

async function until(check, label) {
  const deadline = Date.now() + 12000;
  while (Date.now() < deadline) {
    const result = await check();
    if (result) return result;
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  throw new Error(`Timed out waiting for ${label}`);
}

(async () => {
  const root = fs.mkdtempSync(path.resolve('build/s3-live-ui-'));
  const input = path.join(root, 'paced.cs8');
  fs.writeFileSync(input, Buffer.alloc(9600000));
  const portProbe = net.createServer();
  await new Promise((resolve, reject) => {
    portProbe.once('error', reject);
    portProbe.listen(0, '127.0.0.1', resolve);
  });
  const port = portProbe.address().port;
  await new Promise(resolve => portProbe.close(resolve));
  const base = `http://127.0.0.1:${port}`;
  const executable = path.resolve(process.env.NGENE_EXECUTABLE || 'build/ngene');
  const service = spawn(executable, ['--web', '--port', String(port), '--output-dir',
    path.join(root, 'receiver')], {stdio:['ignore', 'pipe', 'pipe']});
  let terminal = '';
  service.stdout.on('data', data => { terminal += data; });
  service.stderr.on('data', data => { terminal += data; });
  const exit = new Promise((resolve, reject) => {
    service.once('exit', resolve);
    service.once('error', reject);
  });
  let browser;
  try {
    const get = async name => {
      const result = await fetch(`${base}/api/v1/${name}`);
      assert.equal(result.status, 200);
      return result.json();
    };
    const bootstrap = await until(async () => {
      assert.equal(service.exitCode, null, terminal);
      try { return await get('bootstrap'); } catch { return false; }
    }, 'service startup');
    assert(bootstrap.sige && bootstrap.hackrf);
    assert(['SDK','LIBUSB'].includes(bootstrap.hackrf_rx_backend));
    browser = await chromium.launch({headless:true,
      ...(process.env.BROWSER_EXECUTABLE ? {executablePath:process.env.BROWSER_EXECUTABLE} : {}),
      args:['--no-sandbox']});
    const page = await browser.newPage({viewport:{width:1440, height:980}, acceptDownloads:true});
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    await page.goto(base);
    await until(async () => (await page.locator('#connection').textContent()) === 'Connected',
      'browser connection');
    const health = () => page.locator('[data-view="health"]').first().click();
    const loadIni = async file => {
      const picker = page.waitForEvent('filechooser');
      await page.locator('#loadIni').click();
      await (await picker).setFiles(file);
      await page.locator('#profileSettings').waitFor({state:'visible'});
      assert(await page.locator('#gnssNavigation').isHidden());
      await page.locator('[data-settings=source]').click();
    };
    const field = name => page.locator(`[name="${name}"]`);

    await health();
    await page.locator('#toggleLiveLog').click();
    for (const source of ['sige', 'hackrf']) {
      const profile = path.resolve(`development/profiling/SDR/${source}-live-linux.ini`);
      await loadIni(profile);
      await until(async () => await field('frontend.type').inputValue() === source, source);
      assert.equal(await field('frontend.sample_rate_hz').inputValue(), '8.1838');
      assert.equal(await field('frontend.sample_rate_hz').isDisabled(), source === 'sige');
      assert.equal(await field('frontend.serial').isDisabled(), false);
      if (source === 'hackrf') {
        await field('hackrf.lna_gain_db').selectOption('24');
      }
      await page.locator('#apply').click();
      const saved = await until(async () => {
        const config = await get('config');
        return config.ini.includes(`type=${source}\n`) && config;
      }, `saved ${source} profile`);
      assert.match(saved.ini, /window_samples=8184\b/);
      if (source === 'hackrf') assert.match(saved.ini, /lna_gain_db=24\b/);
      assert.equal((await get('status')).state, 'stopped');
    }

    const replay = path.join(root, 'replay.ini');
    fs.writeFileSync(replay, `[frontend]
type=file
sample_rate_hz=2400000
center_frequency_hz=1575420000
[receiver]
mode=capture
run_seconds=0
[replay]
path=${input}
format=CI8
realtime=true
loop=true
[buffer]
window_samples=2400
`);
    await loadIni(replay);
    await until(async () => await field('frontend.type').inputValue() === 'file', 'replay draft');
    await page.locator('#applyAndStartGnss').click();
    const live = await until(async () => {
      const status = await get('status');
      assert.notEqual(status.state, 'error', status.message);
      return status.receiver_active && BigInt(status.processed_samples) > 250000n && status;
    }, 'GNSS running with live input');
    assert.equal(live.monitor_active_mask, 0);
    await page.locator('[data-view="record"]').first().click();
    await page.locator('#recordStart').click();
    await until(async () => {
      const status = await get('status');
      return status.recording_state === 'recording' && status.receiver_active &&
        BigInt(status.session_written_samples) > 40000n;
    }, 'recording while GNSS is active');
    await until(async () => await page.locator('#recordBadge').textContent() === 'recording',
      'recording state in live telemetry');
    await page.locator('#recordStop').click();
    await until(async () => (await get('status')).recording_state === 'off', 'closed recording');
    assert((await get('files')).files.some(file => file.closed && file.name.endsWith('.meta.ini')));
    assert.equal((await get('status')).receiver_active, true);
    await page.locator('#rxStop').click();
    await until(async () => (await get('status')).state === 'stopped', 'RX stopped');
    await until(async () => await page.locator('#runState').getAttribute('data-state') === 'stopped',
      'final status in browser');
    const invalidReplay = path.join(root, 'unavailable.cs8');
    const invalidProfile = path.join(root, 'missing-input.ini');
    fs.writeFileSync(invalidProfile, fs.readFileSync(replay, 'utf8').replace(input, invalidReplay));
    await loadIni(invalidProfile);
    await until(async () => await field('replay.path').inputValue() === invalidReplay,
      'missing input draft');
    await page.locator('#applyAndStartGnss').click();
    const failed = await until(async () => {
      const status = await get('status');
      return status.run_id !== live.run_id && status.state === 'error' && status;
    }, 'terminal input failure');
    await until(async () => await page.locator('#runState').getAttribute('data-state') === 'error',
      'failure in live telemetry');
    await health();
    await page.locator('#toggleLiveLog').click();
    const downloaded = page.waitForEvent('download');
    await page.locator('#downloadLiveLog').click();
    const resultFile = path.join(root, 'live-log.json');
    await (await downloaded).saveAs(resultFile);
    const result = JSON.parse(fs.readFileSync(resultFile, 'utf8'));
    assert.equal(result.version, 1);
    assert.equal(result.services[0].hackrf_rx_backend, bootstrap.hackrf_rx_backend);
    if (bootstrap.hackrf_rx_backend === 'LIBUSB') {
      assert.equal(result.services[0].hackrf_usb_queue_depth, bootstrap.hackrf_usb_queue_depth);
    }
    const statuses = result.timeline.filter(entry => entry.sample).map(entry => entry.sample);
    const run = statuses.filter(status => status.run_id === live.run_id);
    assert(run.some(status => status.receiver_active && status.common_ingress && status.pvt));
    assert(run.some(status => status.recording_state === 'recording'));
    assert(run.some(status => status.state === 'stopped' && BigInt(status.processed_samples) > 0n));
    assert(statuses.some(status => status.run_id === failed.run_id && status.state === 'error' &&
      status.message === failed.message));
    assert(result.profiles.some(profile => profile.revision === live.active_revision &&
      profile.ini.includes('type=file\n')));
    assert(result.timeline.some(entry => entry.event === 'log_paused'));
    assert.deepEqual(errors, []);
    const response = await fetch(base + '/api/v1/shutdown', {
      method:'POST', headers:{'X-NGene-Token':bootstrap.token, 'Content-Type':'application/json'},
      body:'{}'
    });
    assert(response.ok);
    assert.equal(await exit, 0);
    console.log(`PASS: SiGe/HackRF profiles, GNSS start, live telemetry and terminal JSON. ${resultFile}`);
  } finally {
    if (browser) await browser.close();
    if (service.exitCode === null) {
      service.kill();
      await exit;
    }
    fs.writeFileSync(path.join(root, 'service.log'), terminal);
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
