/* Real embedded map with mocked tiles: no automated requests reach the OSM tile service. */
const {chromium}=require(process.env.PLAYWRIGHT_MODULE||'playwright');
const {spawn}=require('node:child_process');
const path=require('node:path'),fs=require('node:fs'),assert=require('node:assert/strict');
const delay=ms=>new Promise(r=>setTimeout(r,ms));
async function until(page,predicate){for(let k=0;k<100;k++){if(await page.evaluate(predicate))return;await delay(30);}throw Error('Map update timed out');}
(async()=>{
 const executable=path.resolve(process.env.NGENE_EXECUTABLE||'build/ngene');
 const root=path.resolve('build/pvt-map-test-'+Date.now());fs.mkdirSync(root,{recursive:true});
 const obsolete='[frontend]\ntype=b210\n';
 fs.writeFileSync(path.join(root,'receiver.ini'),obsolete);
 const port=18296,base=`http://127.0.0.1:${port}`;
 const child=spawn(executable,['--web','--port',String(port),'--output-dir',root],{stdio:'ignore'});
 let browser;
 try {
  let bootstrap;for(let k=0;k<100;k++){try{bootstrap=await(await fetch(base+'/api/v1/bootstrap')).json();break;}catch{await delay(100);}}
  assert(bootstrap,'service starts');
  assert.equal(fs.readFileSync(path.join(root,'receiver.ini'),'utf8'),obsolete);
  assert.equal(bootstrap.beidou_b1c_operational,true);
  const realStatus=await (await fetch(base+'/api/v1/status')).json();
  assert.equal(realStatus.pvt.beidou,0,'Live API advertises zero BeiDou measurements while the receiver is stopped');
  assert.equal(realStatus.pvt.clock_beidou_m,undefined,'No BeiDou bias is invented');
  browser=await chromium.launch({headless:true,executablePath:process.env.BROWSER_EXECUTABLE,
    args:['--use-angle=swiftshader','--enable-unsafe-swiftshader']});
  const page=await browser.newPage({viewport:{width:1100,height:850}});let tiles=0;
  await page.route('**/app.js',route=>route.fulfill({contentType:'application/javascript',body:'/* Isolated workspace fixture; production modules and CSP are served unchanged. */'}));
  await page.route('https://tile.openstreetmap.org/**',route=>{tiles++;return route.fulfill({contentType:'image/png',body:Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+a3ioAAAAASUVORK5CYII=','base64')});});
  await page.goto(base);
  await page.evaluate(async()=>{
   const {createReceiverWorkspace}=await import('/workspace.js');
   window.channelInterest=[];
   window.geometryWorkspace=createReceiverWorkspace({onChannelInterest:id=>window.channelInterest.push(id)});
   window.geometrySnapshot={connected:true,profile:{'receiver.channels':'2'},status:{state:'running',run_id:'geometry',tracking:[
    {channel_id:1,state:0,constellation:0,prn:0,active:false,cn0_valid:false,taps:[]},
    {channel_id:2,state:2,constellation:2,prn:7,active:true,pll:true,cn0_valid:true,cn0_db_hz:42.5,doppler_hz:1250,integrations:'1',epoch:'1',taps:[]}
   ],pvt:{available:true,code_degrees_of_freedom:0,latitude_deg:45,longitude_deg:8,height_m:100,residual_rms_m:2,tow_seconds:100,epoch:'1',sample:'10',satellites:4,gps:2,galileo:2,dop_available:true,gdop:2.4,hdop:1.2,vdop:1.8,sky:[
    {constellation:1,gps_signal:1,prn:1,azimuth_deg:0,elevation_deg:30,ionosphere_m:0,troposphere_m:4.7,code_residual_m:-1.25},
    {constellation:2,prn:7,azimuth_deg:90,elevation_deg:60}
   ]}}};
   window.geometryWorkspace.setView('pvt');window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.equal(await page.locator('[data-pvt-sky] circle').count(),5,'Three elevation rings and two real satellites');
  assert(Math.abs(Number(await page.locator('[data-pvt-sky] circle').nth(3).getAttribute('cy'))-80)<1e-10,'North is up');
  assert.equal(await page.locator('[data-pvt-sky] circle').nth(3).getAttribute('fill'),'#91aaff');
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    snapshot.status.tracking[0].state = 1;
    snapshot.status.tracking[0].search_assisted = false;
    snapshot.status.tracking[1].acquisition_seed = {assisted:true,doppler_rows_saved:12,code_limited:false};
    window.geometryWorkspace.update(snapshot);
  });
  const colors = await page.locator('.channel-list tbody td:nth-child(4)').evaluateAll(cells =>
    cells.map(cell => getComputedStyle(cell).color));
  assert.deepEqual(colors, ['rgb(255, 115, 127)', 'rgb(101, 170, 255)']);
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    snapshot.status.assistance = {mode:'warm', GPS:{predicted:[1], doppler:[1, 5], code:[1], confirmed:[5]}};
    snapshot.status.pvt.sky[0].assisted_orbit = true;
    snapshot.status.tracking[0].prn = 1;
    snapshot.status.tracking[0].constellation = 1;
    snapshot.status.tracking[1].acquisition_seed = {assisted:true,doppler_rows_saved:0,code_limited:true};
    window.geometryWorkspace.update(snapshot);
  });
  const labels = page.locator('.channel-list tbody td:nth-child(4)');
  assert.equal(await labels.first().textContent(), 'Acquisition');
  assert.equal(await labels.last().textContent(), 'Confirmed');
  assert.equal(await labels.last().evaluate(cell=>getComputedStyle(cell).color),'rgb(244, 188, 104)');
  assert.match(await page.locator('[data-tracking-table] .acquisition-legend').textContent(),
    /1 confirmed \/ 2 restricted PRNs.*Current fix · cached orbits 1/);
  assert.equal(await page.locator('[data-tracking-table]').getByText(/Full grid/i).count(), 0);
  assert.match(await labels.last().getAttribute('title'), /Code phase restricted/);
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    snapshot.status.tracking[1].acquisition_seed = {assisted:false,doppler_rows_saved:0,code_limited:false};
    window.geometryWorkspace.update(snapshot);
  });
  assert.equal(await labels.last().textContent(), 'Confirmed');
  assert.equal(await labels.last().evaluate(cell=>getComputedStyle(cell).color),'rgb(255, 255, 255)');
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    delete snapshot.status.assistance;
    snapshot.status.tracking[0].prn = snapshot.status.tracking[0].constellation = 0;
    snapshot.status.tracking[0].state = 0;
    delete snapshot.status.tracking[1].acquisition_seed;
    const saved = snapshot.status.pvt;
    snapshot.status.pvt = {...saved, current:false, state:'solver pending', age_seconds:3,
      last_qualified:{sample:'10', latitude_deg:45, longitude_deg:8, age_seconds:3}};
    window.geometryWorkspace.update(snapshot);
    snapshot.status.pvt = saved;
  });
  assert.match(await page.locator('[data-pvt-history]').textContent(), /Last qualified fix/);
  assert.match(await page.locator('[data-pvt-state]').textContent(), /No solution.*solver pending/);
  assert.equal(await page.locator('[data-pvt-sky] circle').count(),0);
  await page.evaluate(() => window.geometryWorkspace.update(window.geometrySnapshot));
  const hover=await page.locator('[data-pvt-sky] circle').nth(3).locator('title').textContent();
  assert.match(hover,/GPS L1C/);
  assert.match(hover,/Ionosphere 0\.00 m\nTroposphere 4\.70 m\nCode residual -1\.25 m/);
  assert(Math.abs(Number(await page.locator('[data-pvt-sky] circle').nth(4).getAttribute('cx'))-230)<1e-10,'East is right');
  assert.match(await page.locator('[data-pvt-values]').textContent(),/GDOP2\.40HDOP1\.20VDOP1\.80/);
  assert.match(await page.locator('[data-pvt-values]').textContent(), /Degraded \(no redundant code measurements\)/);
  await page.evaluate(() => {
    window.geometrySnapshot.status.pvt.provisional_codes = 5;
    window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.match(await page.locator('[data-pvt-values]').textContent(), /Provisional .*5 code measurements awaiting TOW/);
  await page.evaluate(() => {
    window.geometrySnapshot.status.pvt.provisional_codes = 0;
    window.geometrySnapshot.status.pvt.code_degrees_of_freedom = 2;
    window.geometrySnapshot.status.pvt.code_qualified = false;
    window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.match(await page.locator('[data-pvt-values]').textContent(), /Degraded \(geometry or code residuals\)/);
  await page.evaluate(() => {
    window.geometrySnapshot.status.pvt.code_qualified = true;
    window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.match(await page.locator('[data-pvt-values]').textContent(), /Code residual check passed \(2 degrees of freedom\)/);
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    Object.assign(snapshot.status, {modular: true, receiver_active: true, receiver_generation: '1'});
    window.geometryWorkspace.update(snapshot);
    snapshot.status.receiver_active = false;
    window.geometryWorkspace.update(snapshot);
  });
  assert.equal(await page.locator('[data-pvt-sky] circle').count(), 0, 'Receiver off clears all satellites');
  assert.match(await page.locator('[data-pvt-state]').textContent(), /No solution/);
  assert.equal(await page.locator('[data-pvt-map] canvas').getAttribute('data-points'), null);
  await page.evaluate(() => {
    const snapshot = window.geometrySnapshot;
    const savedFix = snapshot.status.pvt;
    Object.assign(snapshot.status, {receiver_active: true, receiver_generation: '2', pvt: {available:false}});
    window.geometryWorkspace.update(snapshot);
    snapshot.status.pvt = savedFix;
  });
  assert.equal(await page.locator('[data-pvt-sky] circle').count(), 0, 'Fresh receiver starts without a fix');
  await page.evaluate(() => window.geometryWorkspace.update(window.geometrySnapshot));
  assert.equal(await page.locator('[data-pvt-sky] circle').count(), 5);
  await page.evaluate(() => {
    const snapshot=window.geometrySnapshot;
    snapshot.status.pvt={...snapshot.status.pvt,sample:'20',latitude_deg:45.001};
    window.geometryWorkspace.update(snapshot);
  });
  await until(page,()=>document.querySelector('[data-pvt-map] canvas').dataset.latitude==='45.001');
  await page.evaluate(() => {
    const snapshot=window.geometrySnapshot;
    snapshot.status.pvt={...snapshot.status.pvt,sample:'30',latitude_deg:46,motion_inconsistent:true};
    window.geometryWorkspace.update(snapshot);
  });
  await until(page,()=>document.querySelector('[data-pvt-map] [data-map-status]').textContent.includes('Omitted from track'));
  assert.equal(await page.locator('[data-pvt-map] canvas').getAttribute('data-latitude'),'46');
  await page.evaluate(() => {
    const snapshot=window.geometrySnapshot;
    snapshot.status.pvt={...snapshot.status.pvt,sample:'40',latitude_deg:45.002,motion_inconsistent:false};
    window.geometryWorkspace.update(snapshot);
  });
  await until(page,()=>document.querySelector('[data-pvt-map] canvas').dataset.latitude==='45.002');
  await page.evaluate(() => {
    const snapshot=window.geometrySnapshot;
    snapshot.status.pvt={...snapshot.status.pvt,sample:'10',latitude_deg:45};
    window.geometryWorkspace.update(snapshot);
  });
  assert.match(await page.locator('[data-pvt-map] [data-map-status]').textContent(),/zoom 19/);
  const layout=await page.evaluate(()=>{
   const overview=document.querySelector('.pvt-overview'),summary=overview.children[0].getBoundingClientRect(),sky=overview.children[1].getBoundingClientRect();
   return {summaryTop:summary.top,skyTop:sky.top,overviewBottom:overview.getBoundingClientRect().bottom,mapTop:document.querySelector('[data-pvt-map]').parentElement.getBoundingClientRect().top,skyplotWidth:document.querySelector('.pvt-skyplot').getBoundingClientRect().width};
  });
  assert(Math.abs(layout.summaryTop-layout.skyTop)<1,'Position summary and skyplot share a row');
  assert(layout.mapTop>=layout.overviewBottom,'Map is below the summary and skyplot');
  assert(layout.skyplotWidth<=240,'Skyplot remains compact');
  await page.setViewportSize({width:700,height:850});
  const narrowLayout=await page.evaluate(()=>{
   const overview=document.querySelector('.pvt-overview'),summary=overview.children[0].getBoundingClientRect(),sky=overview.children[1].getBoundingClientRect();
   return {summaryBottom:summary.bottom,skyTop:sky.top,skyBottom:sky.bottom,mapTop:document.querySelector('[data-pvt-map]').parentElement.getBoundingClientRect().top};
  });
  assert(narrowLayout.skyTop>=narrowLayout.summaryBottom&&narrowLayout.mapTop>=narrowLayout.skyBottom,'Narrow screens stack the summary, skyplot and map');
  await page.setViewportSize({width:1100,height:850});
  await page.screenshot({path:path.resolve('build/pvt-geometry-preview.png'),fullPage:true});
  await page.evaluate(()=>{window.geometryWorkspace.setView('tracking');window.geometryWorkspace.update(window.geometrySnapshot);});
  const channelRows=page.locator('.channel-list tbody tr');
  const stages=async row=>{
   const cells=await row.locator('td').allTextContents();
   return [cells[3],cells[4],cells[9],cells[11]];
  };
  assert(await page.locator('#trackingView [data-beidou-availability]').isVisible());
  assert.deepEqual(await stages(channelRows.nth(1)),['Confirmed','Tracking','—','Used in PVT'],
    'Historical telemetry can still match constellation, PRN and continuity epoch');
  await page.evaluate(()=>{
   const t=window.geometrySnapshot.status.tracking[1];
   t.tracking_start_sample='10';
   t.valid_subframes='1';
   t.tow_valid=false;
   window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.deepEqual(await stages(channelRows.nth(1)),['Confirmed','Tracking','Decoded','—'],
    'An old fix cannot be attributed to a replacement assignment in the same epoch');
  await page.evaluate(()=>{
   const t=window.geometrySnapshot.status.tracking[1];
   t.tracking_start_sample='9';
   t.epoch='2';
   window.geometryWorkspace.update(window.geometrySnapshot);
  });
  assert.deepEqual(await stages(channelRows.nth(1)),['Confirmed','Tracking','Decoded','—'],
    'A fix from before a gap cannot supply PVT membership');
  const cn0Bars=page.locator('.channel-cn0-bar > span');
  assert.equal(await cn0Bars.count(),2);
  assert.equal(await page.locator('.channel-cn0-value').nth(1).textContent(),'42.5');
  assert.equal(await cn0Bars.first().evaluate(el=>el.getBoundingClientRect().width),0);
  assert(await cn0Bars.nth(1).evaluate(el=>el.getBoundingClientRect().width>50));
  assert.equal(await page.locator('.workspace-nav-dot').count(),0,'No ambiguous module status lights');
  const positions=await page.locator('.channel-list tbody tr').first().locator('td').evaluateAll(cells=>cells.map(c=>c.getBoundingClientRect().x));
  await page.evaluate(()=>{window.geometrySnapshot.status.tracking[0].constellation=1;window.geometryWorkspace.update(window.geometrySnapshot);});
  assert.deepEqual(await page.locator('.channel-list tbody tr').first().locator('td').evaluateAll(cells=>cells.map(c=>c.getBoundingClientRect().x)),positions,'Unassigned does not shift columns');
  await page.evaluate(()=>{window.geometryWorkspace.setView('pvt');window.geometrySnapshot.status.pvt={available:false};window.geometryWorkspace.update(window.geometrySnapshot);});
  assert.equal(await page.locator('[data-pvt-sky] circle').count(),0,'No fabricated sky positions without a fix');
  await page.evaluate(()=>window.geometryWorkspace.setView('tracking'));
  assert.equal(await page.getByRole('button',{name:'Preview BeiDou B1C'}).count(),0);
  await page.setViewportSize({width:1100,height:850});
  await page.evaluate(()=>{
   const snapshot=window.geometrySnapshot;
   const t=snapshot.status.tracking[1];
   const side={offset_chips:0.25,i:0.01,q:0.02};
   const first={...t,sample_rate_hz:1000,first_sample:'69996',end_sample:'70000',code_rate_hz:1023000,loop_coherent_ms:4,
    taps:[{...side,offset_chips:-0.25},{offset_chips:0,i:0.002,q:0.06},side]};
   snapshot.status.tracking[1]={...first,first_sample:'39996',end_sample:'40000',cn0_db_hz:40,doppler_hz:1251};
   window.geometryWorkspace.update(snapshot);
   snapshot.status.tracking[1]=first;
   window.geometryWorkspace.update(snapshot);
   snapshot.status.tracking[1]={...first,first_sample:'70000',end_sample:'70004',doppler_hz:1249.5,cn0_valid:false,taps:[first.taps[0],{offset_chips:0,i:0.003,q:-0.06},side]};
   window.geometryWorkspace.update(snapshot);
  });
  await page.evaluate(()=>window.geometryWorkspace.setView('tracking'));
  await channelRows.nth(1).getByRole('link').click();
  await page.getByRole('heading',{name:'Signed prompt correlator versus time'}).waitFor();
  const cn0Chart=page.locator('[data-tracking-cn0]');
  const dopplerChart=page.locator('[data-tracking-doppler]');
  assert.deepEqual(await cn0Chart.locator('circle').evaluateAll(dots=>dots.map(dot=>Number(dot.dataset.value))),[40,42.5]);
  assert.deepEqual(await dopplerChart.locator('circle').evaluateAll(dots=>dots.map(dot=>Number(dot.dataset.value))),[1251,1250,1249.5]);
  const cn0Bounds=await cn0Chart.boundingBox(),dopplerBounds=await dopplerChart.boundingBox();
  assert.equal(cn0Bounds.y,dopplerBounds.y);
  assert(cn0Bounds.y<(await page.locator('[data-tracking-scatter]').boundingBox()).y);
  assert.match(await page.locator('[data-tracking-detail]').textContent(),/Coherent integration 4 ms/);
  const signedPrompt=page.locator('[data-tracking-prompt]');
  assert.match(await signedPrompt.textContent(),/Prompt Q \(ADC units\/sample\)/);
  const y=await signedPrompt.locator('circle').evaluateAll(dots=>dots.map(dot=>Number(dot.getAttribute('cy'))));
  assert.equal(y.length,2);
  assert(y[0]<100&&y[1]>150,'Both lobes of a vertical scatter appear with their Q sign');
  await page.evaluate(()=>window.geometryWorkspace.setView('tracking'));await delay(100);tiles=0;
  await page.evaluate(async()=>{
   const {createPvtMap,mercator}=await import('/pvt-map.js');
   if(mercator(0,0,2).some(v=>Math.abs(v-512)>1e-10))throw Error('Mercator origin');
   document.querySelector('main').replaceChildren();
   const root=document.createElement('section');document.querySelector('main').append(root);
   window.testMap=createPvtMap(root);
   window.testFix={available:true,latitude_deg:45.07,longitude_deg:7.69,epoch:'1',sample:'100'};
   window.testMap.update(window.testFix,'1',true);
  });
  await delay(150);assert.equal(tiles,0,'hidden map does not request tiles');
  await page.evaluate(()=>window.testMap.setVisible(true));
  await until(page,()=>document.querySelector('canvas').dataset.latitude==='45.07');
  for(let k=0;k<50 && tiles===0;k++)await delay(20);
  assert(tiles>0&&tiles<30,'only viewport tiles load');
  await page.evaluate(()=>{window.testMap.update({...window.testFix,sample:'200',longitude_deg:7.6901},'1',true);});
  await until(page,()=>document.querySelector('canvas').dataset.points==='2');
  await page.evaluate(()=>window.testMap.update({available:false},'1',true));
  await until(page,()=>document.querySelector('[data-map-status]').textContent.startsWith('Last position'));
  assert.equal(await page.locator('canvas').getAttribute('data-points'),'2');
  await page.locator('[data-map-out]').click();await page.locator('canvas').focus();await page.keyboard.press('ArrowRight');
  assert.equal(await page.locator('[data-map-follow]').getAttribute('aria-pressed'),'false');
  await page.locator('[data-map-follow]').click();
  assert.equal(await page.locator('[data-map-follow]').getAttribute('aria-pressed'),'true');
  await page.screenshot({path:path.resolve('build/pvt-map-preview.png'),fullPage:true});
  const style = page.getByRole('combobox',{name:'Map style'});
  const selectedStyles = [];
  if (!process.env.NGENE_TEST_OPENFREEMAP_LIVE) {
    await page.route('https://tiles.openfreemap.org/**', route=>{
      const url = new URL(route.request().url());
      if (!url.pathname.startsWith('/styles/'))
        return route.fulfill({contentType:'application/x-protobuf',body:Buffer.alloc(0)});
      selectedStyles.push(url.pathname.slice(8));
      return route.fulfill({json:{version:8,
        sources:{fixture:{type:'vector',tiles:['https://tiles.openfreemap.org/fixture/{z}/{x}/{y}.pbf']}},
        layers:[
          {id:'background',type:'background',paint:{'background-color':'#adcabb'}},
          {id:'building',type:'fill',source:'fixture','source-layer':'building'}
        ]}});
    });
  }
  await style.selectOption('track');
  const tileCount=tiles;
  await page.evaluate(()=>window.testMap.update({...window.testFix,sample:'300'},'1',true));
  await until(page,()=>document.querySelector('canvas').dataset.points==='3');
  assert.equal(tiles,tileCount);
  await style.selectOption('buildings');
  const vector = page.locator('[data-map-vector]');
  await vector.locator('.maplibregl-canvas').waitFor({state:'visible', timeout:15000});
  assert.equal(await vector.getAttribute('data-buildings'),'true');
  const box = await vector.boundingBox();
  assert(box.width>500 && box.height>300,'Vector map fills the viewport');
  await page.evaluate(()=>window.testMap.update({...window.testFix,sample:'400'},'1',true));
  await until(page,()=>document.querySelector('.pvt-map-frame > canvas').dataset.points==='4');
  await page.locator('.pvt-map-frame').screenshot({path:path.resolve('build/pvt-map-3d-preview.png')});
  await style.selectOption('positron');
  await vector.locator('.maplibregl-canvas').waitFor({state:'visible', timeout:15000});
  assert.equal(await vector.getAttribute('data-buildings'),'false');
  if (!process.env.NGENE_TEST_OPENFREEMAP_LIVE) assert.deepEqual(selectedStyles,['bright','positron']);
  await page.evaluate(()=>window.testMap.setVisible(false));
  assert.equal(await vector.locator('canvas').count(),0);
  await style.selectOption('osm');
  await page.evaluate(()=>window.testMap.setVisible(true));
  assert.equal(await page.locator('.pvt-map-frame > canvas').getAttribute('data-points'),'4');
  await page.evaluate(()=>window.testMap.update(null,'2',false));
  await delay(100);assert.equal(await page.locator('canvas').getAttribute('data-latitude'),null,'new run clears stale position');
  await style.selectOption('track');
  const target = page.locator('.pvt-map-frame > canvas');
  const status = page.locator('[data-map-status]');
  await until(page,()=>document.querySelector('canvas').classList.contains('pvt-target'));
  assert.equal(await style.locator('option').count(),5);
  assert.equal(await page.locator('[data-map-follow]').isVisible(),false);
  const targetTiles = tiles;
  await page.evaluate(()=>{
    const fix={...window.testFix,latitude_deg:45,longitude_deg:8};
    window.testMap.update({...fix,latitude_deg:46,motion_inconsistent:true},'2',true);
    window.testMap.update(fix,'2',true);
    // WGS 84 at 45 degrees: about 78847 m/degree east, 111132 m/degree north.
    for(const [sample,x,y] of [[101,-0.04,0.03],[102,-0.07,-0.02],[103,0.01,-0.06],[104,0.05,0.05]])
      window.testMap.update({...fix,sample,latitude_deg:45+y/111132,longitude_deg:8+x/78847},'2',true);
  });
  await until(page,()=>document.querySelector('canvas').dataset.points==='5');
  assert.match(await status.textContent(),/X 0\.05 m · Y 0\.05 m/);
  const zoomIn=page.locator('[data-map-in]');
  await zoomIn.click();
  await target.focus();
  await page.keyboard.press('=');
  await target.dispatchEvent('wheel',{deltaY:-1});
  for(let i=0;i<3;i++) await zoomIn.click();
  assert(await zoomIn.isDisabled(),'Reached 5 cm per ring with button, keyboard and wheel');
  for(const width of [1100,390]){
    await page.setViewportSize({width,height:850});
    await page.locator('main section').screenshot({path:path.resolve('build/pvt-target-'+width+'.png')});
    const marker=await target.evaluate(canvas=>{
      const {width:w,height:h}=canvas;
      const pixels=canvas.getContext('2d').getImageData(0,0,w,h).data;
      let count=0,x=0,y=0;
      for(let i=0;i<pixels.length;i+=4){
        if(pixels[i]!==8||pixels[i+1]!==120||pixels[i+2]!==218)continue;
        count++;x+=(i/4)%w+0.5;y+=Math.floor(i/4/w)+0.5;
      }
      const ring=Math.min(w/2-(w<400?37:54),h/2-44)/3.4;
      return [(x/count-w/2)/ring,(h/2-y/count)/ring];
    });
    assert(marker.every(value=>Math.abs(value-1)<0.02),'5 cm east and north is one tick right and up');
  }
  await page.evaluate(()=>{
    for(let i=0;i<601;i++)window.testMap.update({...window.testFix,sample:200+i,
      latitude_deg:45-0.1/111132,longitude_deg:8-0.05/78847},'2',true);
  });
  await until(page,()=>document.querySelector('canvas').dataset.points==='600');
  assert.match(await status.textContent(),/X -0\.05 m · Y -0\.10 m/,'Origin survives history eviction');
  assert.equal(tiles,targetTiles);
  const recenter = page.getByRole('button',{name:'Center on current fix'});
  await recenter.click();
  await until(page,()=>document.querySelector('[data-map-status]').textContent.includes('X 0.00 m'));
  assert.equal(await target.getAttribute('data-points'),'600');
  assert(await zoomIn.isDisabled(),'Centering preserves zoom');
  await style.selectOption('osm');
  assert.equal(await recenter.isVisible(),false);
  await page.getByRole('button',{name:'Clear track'}).click();
  await until(page,()=>document.querySelector('canvas').dataset.points==='0');
  await style.selectOption('track');
  await until(page,()=>document.querySelector('[data-map-status]').textContent.includes('X 0.00 m'));
  assert.equal(await target.getAttribute('data-points'),'0','The trail is shared across views');
  assert(await recenter.isEnabled(),'Clearing retains the live fix');
  await page.evaluate(()=>window.testMap.update(window.testFix,'3',true));
  await until(page,()=>document.querySelector('canvas').dataset.points==='1');
  assert.match(await status.textContent(),/X 0\.00 m · Y 0\.00 m/,'New receiver run resets target');
  await style.selectOption('osm');
  assert(await zoomIn.isEnabled());
  assert(await page.locator('[data-map-follow]').isVisible());
  await fetch(base+'/api/v1/shutdown',{method:'POST',headers:{'Content-Type':'application/json','X-NGene-Token':bootstrap.token},body:'{}'});
  console.log('PASS: PVT map styles, live trace, loss, run reset and keyboard/pointer controls' +
    (process.env.NGENE_TEST_OPENFREEMAP_LIVE ? ' (live OpenFreeMap).' : ' (mocked tiles).'));
 } finally {if(browser)await browser.close();child.kill();}
})().catch(e=>{console.error(e);process.exitCode=1;});
