// Out-of-process physical RX test. Each trial gets a new directory and process.
const fs = require('node:fs');
const path = require('node:path');
const {spawn,execFileSync} = require('node:child_process');
const net = require('node:net');
const {setTimeout: wait} = require('node:timers/promises');
const assert = require('node:assert/strict');
const [exe,root,experiment,secondsArg,seed,server] = process.argv.slice(2);
const seconds = Number(secondsArg);
const audit = process.env.NGENE_TTFF_AUDIT === '1';
const providerFile = process.env.NGENE_TTFF_PROVIDERS;
const rate = audit ? 8183800 : 16367600;
const json = (file,data) => fs.writeFileSync(file, JSON.stringify(data,null,2)+'\n',{flag:'wx'});
function median(data) {
  const values = data.slice().sort((a,b)=>a-b);
  return values.length ? (values[Math.floor(values.length/2)]+values[Math.floor((values.length-1)/2)])/2 : null;
}
function cpu(pid) {
  if(process.platform==='win32')
    return Number(execFileSync('powershell.exe',['-NoProfile','-Command','(Get-Process -Id '+pid+').CPU.ToString([cultureinfo]::InvariantCulture)'],{windowsHide:true}));
  if(process.platform==='linux') {
    const stat=fs.readFileSync('/proc/'+pid+'/stat','utf8').split(') ')[1].split(' ');
    return (+stat[11]+ +stat[12])/Number(execFileSync('getconf',['CLK_TCK']));
  }
  return null;
}
async function run(id,gain,mode='cold') {
  const dir=path.join(root,id);
  fs.mkdirSync(dir);
  const local=name=>path.join(dir,name);
  const ini=local('live.ini');
  let template=fs.readFileSync(path.join(__dirname,'live.ini'),'utf8');
  if (audit) template=template.replace('16367600',String(rate)).replace('15000000','7000000')
    .replace('channels=20','channels=20\negnos=true');
  if (audit && mode==='assisted') template=template.replace('start_mode=@MODE@',
    'start_mode=@MODE@\nassistance_doppler_hz=750');
  let prior='';
  if (mode!=='cold') {
    const rows=fs.readFileSync(path.join(seed,'timeline.jsonl'),'utf8').trim().split('\n').map(JSON.parse);
    const fixes=[...new Map(rows.map(r=>r.pvt).filter(f=>f.available&&f.code_qualified!==false&&f.code_degrees_of_freedom>0&&!f.provisional_codes).map(f=>[f.sample,f])).values()];
    assert(fixes.length>=3,'Need at least three redundant seed epochs');
    const med=field=>median(fixes.map(f=>f[field]));
    prior='\nassistance_latitude_deg='+med('latitude_deg')+'\nassistance_longitude_deg='+med('longitude_deg')+
      '\nassistance_height_m='+med('height_m')+'\nassistance_position_radius_m=10000';
  }
  fs.writeFileSync(ini,template.replace('@AMP@',String(!!gain.amp)).replace('@LNA@',gain.lna)
     .replace('@VGA@',gain.vga).replace('@MODE@',mode+prior));
  const providers=[];
  if(mode!=='cold') {
    if (!providerFile) {
      fs.copyFileSync(path.join(seed,'navigation-cache.txt'),local('navigation-cache.txt'));
      if (audit && mode==='assisted') {
        for (const file of ['navigation-import.txt','assistance-sntp.txt'])
          if (fs.existsSync(path.join(seed,file))) fs.copyFileSync(path.join(seed,file),local(file));
      }
    }
    if(mode==='assisted' && server) providers.push({name:'UTC',enabled:true,protocol:'sntp',
      host:server,port:123,interval_seconds:300,timeout_seconds:2});
  }
  if (providerFile && mode!=='cold') {
    assert(!server,'Set the UTC server in the selected provider file');
    fs.copyFileSync(providerFile,local('assistance-providers.json'));
  } else json(local('assistance-providers.json'),{version:1,gps_utc_seconds:18,providers});
  const listener=net.createServer();
  await new Promise(resolve=>listener.listen(0,'127.0.0.1',resolve));
  const port=listener.address().port;
  await new Promise(resolve=>listener.close(resolve));
  const fd=fs.openSync(local('rx.log'),'wx');
  const rx=spawn(exe,['--web','--port',String(port),'--config',ini,'--output-dir',dir],
    {stdio:['ignore',fd,fd],windowsHide:true});
  fs.closeSync(fd);
  let token;
  async function api(route,body) {
    const res=await fetch('http://127.0.0.1:'+port+'/api/v1/'+route,{signal:AbortSignal.timeout(5000),
      ...(body===undefined?{}:{method:'POST',headers:{'Content-Type':'application/json','X-NGene-Token':token},body:JSON.stringify(body)})});
    if(!res.ok) throw Error(route+' '+await res.text());
    return res.json();
  }
  const channels=new Map(),fixes=new Map();
  let firstWall=null,frames=0,locked=0,losses=0,last=new Set(),prev=0;
  try {
    for(let i=0;i<60&&!token&&rx.exitCode===null;i++) {
      try {token=(await api('bootstrap')).token;} catch {await wait(100);}
    }
    assert(token,'See '+local('rx.log'));
    const config=await api('config');
    fs.writeFileSync(local('effective.ini'),config.ini);
    assert(config.ini.includes('start_mode='+mode+'\n'),'Start mode unavailable: '+mode);
    const start=performance.now();
    await api('receiver/start',{revision:config.revision});
    let status;
    do {
      await wait(250);
      status=await api('status');
      assert(status.state!=='error'&&!status.receiver_error,status.message);
      const wall=(performance.now()-start)/1000;
      assert(wall<seconds+20,'Stalled input');
      const sample=Number(status.processed_samples);
      if(!sample||sample===prev) continue;
      const active=status.tracking.filter(c=>c.active);
      const current=new Set();
      for(const c of active) {
        const key=c.constellation+'-'+c.prn;
        if(!channels.has(key))channels.set(key,{cn:[],pll:0,tow:0});
        const ch=channels.get(key);
        if(c.pll) {
          current.add(key);
          ch.pll++;
          if(c.cn0_valid) ch.cn.push(c.cn0_db_hz);
          if(c.tow_valid)ch.tow++;
        }
      }
      for(const key of last)if(!current.has(key))losses++;
      last=current;
      if(status.pvt?.available && status.pvt.current!==false) {
        if(firstWall===null)firstWall=wall;
        fixes.set(status.pvt.sample,status.pvt);
      }
      locked+=current.size*(sample-prev)/rate;
      prev=sample;
      frames++;
      fs.appendFileSync(local('timeline.jsonl'),JSON.stringify({wall,sample,tracking:active,pvt:status.pvt,
        ...(audit?{aid:status.assistance,search:status.tracking.filter(c=>c.state===1)
          .map(c=>[c.constellation,c.prn,c.search_assisted])}:{}),
        gaps:status.gap_events,drops:status.known_dropped_samples,queued:status.input_queued_samples})+'\n');
    } while(prev<seconds*rate);
    const processCpu=cpu(rx.pid);
    await api('receiver/stop',{revision:config.revision});
    let end;
    for(let i=0;i<80;i++) {
      end=await api('status');
      if(end.state==='stopped'||end.receiver_error)break;
      await wait(100);
    }
    assert(end.state==='stopped'&&!end.receiver_error,end.message);
    const perPrn=Object.fromEntries([...channels].map(([key,c])=>[key,{pll:c.pll,tow:c.tow,cn:median(c.cn)}]));
    const all=[...fixes.values()];
    const qualified=all.filter(p=>p.code_qualified);
    const result={id,mode,gain,qualified:qualified.length,
      firstQualified:qualified.length?Number(qualified[0].sample)/rate:null,seconds:prev/rate,frames,acquired:channels.size,pllSeconds:locked,
      meanPll:locked*rate/prev,stable:[...channels.values()].filter(c=>c.pll>=frames/2).length,
      cn:median(Object.values(perPrn).map(c=>c.cn).filter(Number.isFinite)),losses,
      ttff:all.length?Number(all[0].sample)/rate:null,firstWall,fixes:all.length,
      firstTransferSeconds:status.first_transfer_seconds,
      firstTransferSpan:status.first_transfer_samples?Number(status.first_transfer_samples)/rate:undefined,
      gaps:Number(status.gap_events),drops:Number(status.known_dropped_samples),processCpu};
    json(local('metrics.json'),{...result,perPrn});
    console.log(JSON.stringify(result));
    return result;
  } catch (error) {
    const status=token?await api('status').catch(()=>({})):{};
    json(local('failed.json'),{id,mode,seconds:prev/rate,error:error.message,state:status.state,
      message:status.message,drops:status.known_dropped_samples,gaps:status.gap_events});
    throw error;
  } finally {
    if(token)await api('shutdown',{}).catch(()=>{});
    for(let i=0;i<50&&rx.exitCode===null;i++)await wait(100);
    if(rx.exitCode===null)rx.kill();
  }
}
async function main(){
  assert(seconds>0);
  if(experiment==='calibrate'){
    const [model,header,...lines]=fs.readFileSync(path.join(root,'adc.csv'),'utf8').trim().split(/\r?\n/);
    const fields=header.split(',');
    const rows=lines.map(line=>Object.fromEntries(line.split(',').map((v,i)=>[fields[i],Number(v)])));
    assert(rows.length===(model.includes('MAX2839')?252:model.includes('MAX2837')?384:192));
    const groups=new Map();
    for(const row of rows.filter(r=>r.accepted).sort((a,b)=>a.score-b.score)){
      const key=row.amp+'-'+row.early;
      if(!groups.has(key))groups.set(key,row);
    }
    const runs=[];
    for(const [key,gain] of groups)runs.push(await run('adc-'+key,gain));
    const best=runs.filter(r=>!r.gaps&&!r.drops&&r.cn!==null).sort((a,b)=>b.meanPll-a.meanPll).slice(0,3);
    assert(best.length>=2,'Insufficient usable RF');
    for(const trial of best.slice().reverse()) {
      const repeat=await run(trial.id+'-repeat',trial.gain);
      trial.repeat=repeat;
      trial.score=repeat.drops||repeat.gaps||!repeat.cn?0:Math.min(trial.meanPll,repeat.meanPll);
    }
    best.sort((a,b)=>b.score-a.score || b.stable-a.stable || b.cn-a.cn);
    json(path.join(root,'ranking.json'),best);
    assert(best[0].score>0);
    json(path.join(root,'gain.json'),best[0].gain);
  } else {
    const gain=JSON.parse(fs.readFileSync(path.join(root,'gain.json')));
    for(const name of experiment.split(','))await run(name,gain,name.split('-')[0]);
  }
}
main().catch(e=>{console.error(e);process.exitCode=1;});
