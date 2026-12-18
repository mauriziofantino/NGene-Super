/* Profile editing across a terminal shutdown, using real profile storage and a portable shutdown notification fixture. */
const assert = require('node:assert/strict');
const {spawn} = require('node:child_process');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const {setTimeout: delay} = require('node:timers/promises');
const {chromium} = require(process.env.PLAYWRIGHT_MODULE || 'playwright');

async function until(read, label) {
  const end = Date.now() + 15000;
  while (Date.now() < end) {
    const value = await read();
    if (value) return value;
    await delay(50);
  }
  throw new Error('Timed out: ' + label);
}

(async () => {
  const executable = path.resolve(process.env.NGENE_EXECUTABLE || 'build/ngene');
  const profile = await fs.realpath(await fs.mkdtemp(path.join(os.tmpdir(), 'ngene-profile-recovery-')));
  const port = process.env.NGENE_TEST_PORT || '8106';
  const base = 'http://127.0.0.1:' + port;
  let service, browser;
  async function start() {
    const child = spawn(executable, ['--web', '--port', port, '--output-dir', profile], {stdio:'ignore'});
    service = {child, exit:new Promise(resolve => child.once('exit', resolve))};
    return until(async () => {
      try {
        const response = await fetch(base + '/api/v1/bootstrap');
        if (response.ok) return response.json();
      } catch {}
    }, 'service started');
  }
  try {
    const bootstrap = await start();
    browser = await chromium.launch({headless:true,
      ...(process.env.BROWSER_EXECUTABLE ? {executablePath:process.env.BROWSER_EXECUTABLE} : {}),
      args:['--no-sandbox']});
    const page = await browser.newPage({acceptDownloads:true});
    const errors = [];
    let websocket;
    page.on('pageerror', error => errors.push(error.message));
    await page.routeWebSocket('**/api/v1/events?*', socket => {
      websocket = socket;
      socket.connectToServer();
    });
    await page.goto(base);
    await until(async () => await page.locator('#connection').textContent() === 'Connected', 'browser connected');
    assert(await page.locator('#journeyView').isVisible());
    await page.locator('#showEvoConfiguration').click();
    assert(await page.locator('#sourceView').isVisible());
    assert(await page.locator('#gnssNavigation').isHidden());
    await page.locator('[data-settings="rxAdvanced"]').click();
    const timeout = page.locator('[name="receiver.idle_timeout_ms"]');
    await timeout.fill('4321');
    await page.locator('#apply').click();
    const iniPath = path.join(profile, 'receiver.ini');
    await until(async () => {
      try { return (await fs.readFile(iniPath, 'utf8')).includes('idle_timeout_ms=4321'); } catch {}
    }, 'initial save on receiver');
    await until(async () => /^r/.test(await page.locator('#configBadge').textContent()), 'initial save acknowledged');

    websocket.send(JSON.stringify({event:'service_stopping', source:'terminal'}));
    await until(async () => await page.locator('#connection').textContent() === 'Suspended', 'terminal suspension');
    const shutdown = await fetch(base + '/api/v1/shutdown', {
      method:'POST', headers:{'Content-Type':'application/json','X-NGene-Token':bootstrap.token}, body:'{}'
    });
    assert.equal(shutdown.status, 202);
    await service.exit;

    await timeout.fill('5432');
    await page.locator('[name="buffer.ring_blocks"]').fill('32');
    const downloadReady = page.waitForEvent('download');
    await page.locator('#exportIni').click();
    const download = await downloadReady;
    const ini = await fs.readFile(await download.path());
    assert.match(ini.toString(), /^idle_timeout_ms=5432$/m);
    assert.match(ini.toString(), /^ring_blocks=32$/m);
    assert.match(ini.toString(), /^\[frontend\]$/m);
    assert.match(ini.toString(), /^\[analysis\]$/m);
    assert.match(ini.toString(), /^\[receiver\]$/m);
    assert.match(download.suggestedFilename(), /^ngene-evo-.*\.ini$/);
    await timeout.fill('6432');
    await page.locator('header a[data-view=journey]').click();
    const pickerReady = page.waitForEvent('filechooser');
    await page.locator('#loadIni').click();
    await (await pickerReady).setFiles({name:download.suggestedFilename(), mimeType:'text/plain', buffer:ini});
    await until(async () => await page.locator('#profileSettings').isVisible(), 'return to EVO profile after import');
    assert(await page.locator('#gnssNavigation').isHidden());
    assert(await page.locator('#quickRxPanel').isHidden());
    await page.locator('[data-settings=rxAdvanced]').click();
    assert.equal(await timeout.inputValue(), '5432', 'reload saved INI while suspended');
    await page.locator('#reconnect').click();
    await until(async () => await page.locator('#connection').textContent() === 'Suspended', 'unavailable service permits another reconnect');

    await start();
    await page.locator('#reconnect').click();
    await until(async () => await page.locator('#connection').textContent() === 'Connected', 'same tab reconnects');
    assert.equal(await timeout.inputValue(), '5432');
    await page.locator('#apply').click();
    await until(async () => (await fs.readFile(iniPath, 'utf8')).includes('idle_timeout_ms=5432'), 'save preserved draft after restart');
    assert.match(await fs.readFile(iniPath, 'utf8'), /^ring_blocks=32$/m);
    assert.deepEqual(errors, []);
    console.log('PASS: save on receiver, edit and round-trip INI while suspended, reconnect and persist the draft');
  } finally {
    await browser?.close();
    if (service?.child.exitCode === null) {
      service.child.kill();
      await service.exit;
    }
    await fs.rm(profile, {recursive:true, force:true});
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
