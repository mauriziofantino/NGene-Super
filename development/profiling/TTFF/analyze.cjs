// Analyze local measurements. LNIKS is intentionally unreachable from the live path.
const fs=require('node:fs'),path=require('node:path');
const assert=require('node:assert/strict');
const root=process.argv[2];
const c=299792458;
const read=file=>fs.readFileSync(file,'utf8').trim();
const json=file=>JSON.parse(read(file));
const lines=file=>read(file).split(/\r?\n/);
const mean=a=>a.length?a.reduce((s,x)=>s+x,0)/a.length:null;
const rms=a=>a.length?Math.sqrt(mean(a.map(x=>x*x))):null;
const q=(a,p)=>a.length?a.slice().sort((x,y)=>x-y)[Math.ceil(p*a.length)-1]:null;
const median=a=>a.length?(q(a,.5)+a.slice().sort((x,y)=>x-y)[Math.floor(a.length/2)])/2:null;
const norm=a=>Math.hypot(...a);
const minus=(a,b)=>a.map((v,i)=>v-b[i]);
const group=(rows,key)=>Object.groupBy(rows,key);
const rad=Math.PI/180;
function ecef(f) {
  const phi=f.latitude_deg*rad,lambda=f.longitude_deg*rad,h=f.height_m;
  const e2=6.6943799901413165e-3,n=6378137/Math.sqrt(1-e2*Math.sin(phi)**2);
  return [(n+h)*Math.cos(phi)*Math.cos(lambda),(n+h)*Math.cos(phi)*Math.sin(lambda),
    (n*(1-e2)+h)*Math.sin(phi)];
}
function coordinates(fixes,truth) {
  if(!fixes.length)return {};
  const phi=truth.position.latitude_deg*rad,lambda=truth.position.longitude_deg*rad;
  const [sp,cp,sl,cl]=[Math.sin(phi),Math.cos(phi),Math.sin(lambda),Math.cos(lambda)];
  const enu=fixes.map(f=>{
    const [x,y,z]=minus(ecef(f),truth.survey_ecef_m);
    return [-sl*x+cl*y,-sp*cl*x-sp*sl*y+cp*z,cp*cl*x+cp*sl*y+sp*z];
  });
  const errors=enu.map(norm);
  return {first3d:errors[0],rmsH:rms(enu.map(v=>Math.hypot(v[0],v[1]))),
    rmsV:rms(enu.map(v=>v[2])),rms3d:rms(errors),biasU:mean(enu.map(v=>v[2])),
    p95:q(errors,.95),max:Math.max(...errors),over100:errors.filter(x=>x>100).length};
}
function qualified(f) {
  return f.available && !f.motion_inconsistent && !f.provisional_codes && !f.rejected_codes && f.code_degrees_of_freedom>0 &&
    f.dop_available && f.gdop>0 && f.gdop<=10 && f.residual_rms_m>=0 && f.residual_rms_m<=15;
}
// Retrospective gate for older logs. Count conventional epochs separately from raw availability.
function checkMotion(fixes,rate) {
  let prev;
  for(const f of fixes) {
    if(prev&&f.epoch===prev.epoch&&f.velocity_available&&!f.provisional_codes) {
      const dt=(Number(f.sample)-Number(prev.sample))/rate;
      if(dt>0&&dt<=3.1&&f.motion_inconsistent===undefined) {
        const d=minus(ecef(f),ecef(prev));
        f.motion_inconsistent=norm(d.map((x,i)=>{
          const field='velocity_'+'xyz'[i]+'_mps';
          return x-.5*dt*(f[field]+prev[field]);
        }))>100;
      }
    }
    if(qualified(f)&&f.velocity_available)prev=f;
  }
  return fixes.filter(f=>f.motion_inconsistent).length;
}
function live(dir) {
  const m=json(path.join(dir,'metrics.json'));
  const timeline=lines(path.join(dir,'timeline.jsonl')).map(JSON.parse);
  const epochs=[...new Map(timeline.map(row=>[row.pvt.sample,row.pvt])).values()];
  const fixes=epochs.filter(f=>f.available);
  const motion=checkMotion(fixes,16367600);
  const ordinary=fixes.filter(f=>!f.provisional_codes);
  const redundant=ordinary.filter(f=>f.code_degrees_of_freedom>0);
  const usable=ordinary.filter(qualified);
  const positions=usable.map(ecef);
  const centerQualified=[0,1,2].map(i=>median(positions.map(x=>x[i])));
  const temp=fixes.filter(f=>f.provisional_codes);
  const center=redundant.map(ecef);
  const med=[0,1,2].map(i=>median(center.map(x=>x[i])));
  const scatter=center.map(x=>norm(minus(x,med)));
  const provisionalDistance=temp.map(f=>norm(minus(ecef(f),med)));
  const first=a=>a.length?a[0].sample/16367600:null;
  const status=path.join(dir,'assistance-status.json');
  const times=fs.existsSync(status)?json(status).providers.filter(p=>p.protocol==='sntp'):[];
  const rows=fixes.flatMap(f=>f.sky.filter(x=>Number.isFinite(x.code_residual_m)));
  return {name:m.id,motion,transfer:m.firstTransferSeconds,span:m.firstTransferSpan,cn:m.cn,acquired:m.acquired,pll:m.meanPll,losses:m.losses,
    ttff:m.ttff,wall:m.firstWall,firstInput:timeline[0].wall,conventional:first(ordinary),
    qualified:first(usable),nQualified:usable.length,
    scatterQualified:rms(positions.map(x=>norm(minus(x,centerQualified)))),
    redundant:first(redundant),n:fixes.length,nRedundant:redundant.length,provisional:temp.length,
    ok:epochs.reduce((s,x)=>s+(x.confirmed_codes||0),0),bad:epochs.reduce((s,x)=>s+(x.rejected_codes||0),0),
    availability:fixes.length/Math.floor(m.seconds),gaps:m.gaps,drops:m.drops,
    cpu:m.processCpu,cores:m.processCpu/m.seconds,scatterRedundant:rms(scatter),
    p95ScatterRedundant:q(scatter,.95),provisionalVsCenter:center.length?rms(provisionalDistance):null,
    medianResidual:median(fixes.map(f=>f.residual_rms_m)),ntp:times,
    postfitByPrn:Object.fromEntries(Object.entries(group(rows,r=>r.constellation+'-'+r.prn))
      .map(([k,v])=>[k,{n:v.length,rms:rms(v.map(r=>r.code_residual_m))}]))};
}
// Independent scalar Kepler propagation with Newton iteration and full clock iteration.
// Inputs are the decoded broadcast parameters shared with the receiver.
function propagate(row) {
  const {sys,tx,fields}=row;
  const [toe,sqrtA,e,m0,dn,node,i0,w,nodeRate,iRate,cuc,cus,crc,crs,cic,cis,
    axisRate,motionRate,toc,af0,af1,af2,tgd,bgdA,bgdB,isc]=fields;
  const mu=sys===1?3.986005e14:3.986004418e14;
  const earth=sys===3?7.292115e-5:7.2921151467e-5;
  const week=t=>t-604800*Math.round(t/604800);
  const a0=sqrtA**2;
  let clock=0,xyz,relativity;
  for(let iter=0;iter<5;iter++){
    const t=week(tx-clock-toe),dt=week(tx-clock-toc);
    const a=a0+(sys===3?axisRate*t:0);
    const m=m0+(Math.sqrt(mu/a0**3)+dn+(sys===3?.5*motionRate*t:0))*t;
    let E=m;
    for(let n=0;n<10;n++)E-=(E-e*Math.sin(E)-m)/(1-e*Math.cos(E));
    relativity=-2*Math.sqrt(mu*a)*e*Math.sin(E)/(c*c);
    clock=af0+dt*(af1+dt*af2)+relativity-(sys===2?bgdB:tgd);
    const arg=w+Math.atan2(Math.sqrt(1-e*e)*Math.sin(E),Math.cos(E)-e);
    const harm=(p,q)=>p*Math.cos(2*arg)+q*Math.sin(2*arg);
    const radius=a*(1-e*Math.cos(E))+harm(crc,crs);
    const inc=i0+iRate*t+harm(cic,cis);
    const angle=node+nodeRate*t-earth*(toe+t);
    const u=arg+harm(cuc,cus);
    const along=radius*Math.cos(u),cross=radius*Math.sin(u);
    xyz=[along*Math.cos(angle)-cross*Math.cos(inc)*Math.sin(angle),
      along*Math.sin(angle)+cross*Math.cos(inc)*Math.cos(angle),cross*Math.sin(inc)];
  }
  return {xyz,clock,earth,relativity,isc};
}
function observations(text,reference,dir) {
  const obs=text.filter(s=>s.startsWith('OBS,')&&s.split(',').length===41).map(s=>{
    const [sample,sys,prn,end,anchor,phase,tx,code,rate,cn,x,y,z,clock,...fields]=s.split(',').slice(1).map(Number);
    assert(fields.length===26&&fields.every(Number.isFinite));
    const independent=propagate({sys,tx,fields});
    const range0=norm(minus([x,y,z],reference));
    const sagnac=independent.earth/c*(x*reference[1]-y*reference[0]);
    const a=independent.earth*(range0+sagnac)/c;
    const rotated=[x*Math.cos(a)+y*Math.sin(a),y*Math.cos(a)-x*Math.sin(a),z];
    const distance=norm(minus(rotated,reference));
    return {sample,sys,prn,end,anchor,phase,tx,code,rate,cn,distance,
      omc:code+c*clock-distance,orbitDelta:norm(minus([x,y,z],independent.xyz)),
      clockDelta:c*Math.abs(clock-independent.clock),sagnacDelta:Math.abs(distance-range0-sagnac),
      groupDelay:c*fields[sys===2?24:22],isc:c*independent.isc,relativity:c*independent.relativity};
  });
  if(!obs.length)return {};
  for(const rows of Object.values(group(obs,r=>r.sample+'/'+r.sys))){
    const bias=median(rows.map(r=>r.omc));
    for(const row of rows)row.contrast=rows.length>1?row.omc-bias:null;
  }
  fs.writeFileSync(path.join(dir,'fixed-position.csv'),[Object.keys(obs[0]).join(','),
    ...obs.map(r=>Object.values(r).join(','))].join('\n')+'\n');
  const delays=path.join(dir,'delays.csv');
  if(fs.existsSync(delays)) {
    const index=new Map(obs.map(r=>[r.sample+'/'+' GEC'[r.sys]+String(r.prn).padStart(2,'0'),r]));
    for(const line of lines(delays).filter(l=>l.startsWith('both,'))){
      const columns=line.split(',');
      for(const field of columns.slice(9)){
        const [id,i,t,residual]=field.split(':');
        const row=index.get(columns[1]+'/'+id);
        if(!row)continue;
        row.after=row.omc-i-t;
        row.postfit=+residual;
      }
    }
    for(const rows of Object.values(group(obs.filter(r=>Number.isFinite(r.after)),r=>r.sample+'/'+r.sys))){
      const bias=median(rows.map(r=>r.after));
      for(const row of rows)row.afterContrast=rows.length>1?row.after-bias:null;
    }
  }
  const byPrn=Object.entries(group(obs,r=>' GEC'[r.sys]+String(r.prn).padStart(2,'0'))).map(([id,rows])=>{
    const values=rows.map(r=>r.contrast).filter(Number.isFinite);
    const adjusted=rows.map(r=>r.afterContrast).filter(Number.isFinite);
    return {id,n:rows.length,paired:values.length,median:median(values),rms:rms(values),
      correctedPairs:adjusted.length,correctedMedian:median(adjusted),correctedRms:rms(adjusted),
      postfitRms:rms(rows.map(r=>r.postfit).filter(Number.isFinite)),cn:median(rows.map(r=>r.cn))};
  });
  const max=k=>Math.max(...obs.map(r=>r[k]));
  return {rows:obs.length,orbitMax:max('orbitDelta'),clockMax:max('clockDelta'),
    sagnacMax:max('sagnacDelta'),cn:median(obs.map(r=>r.cn)),byPrn};
}
function atmosphere(dir,truth,fixes) {
  const csv=path.join(dir,'delays.csv');
  if(!fs.existsSync(csv))return;
  const variants=group(lines(csv).map(line=>{
    const [mode,sample,lat,lon,height,gdop,dof,residual,ok,...sky]=line.split(',');
    return {mode,sample,latitude_deg:lat/rad,longitude_deg:lon/rad,height_m:+height,
      gdop:+gdop,dof:+dof,residual:+residual,qualified:+ok,
      sky:sky.map(column=>{
        const [prn,i,t,r,el]=column.split(':');
        return {prn,i:+i,t:+t,r:+r,el:+el};
      })};
  }),r=>r.mode);
  const reference=new Map(variants.both.map(f=>[f.sample,f]));
  const errors=fixes.filter(f=>reference.has(String(f.sample))).map(f=>
    norm(minus(ecef(f),ecef(reference.get(String(f.sample))))));
  assert(errors.length&&Math.max(...errors)<.01,'Original fixes must reproduce to a centimetre');
  const keys=['both','iono','tropo','neither'];
  const common=new Set(variants.both.filter(r=>keys.every(k=>variants[k].some(f=>f.sample===r.sample))).map(r=>r.sample));
  const stats={};
  for(const [name,epochs] of Object.entries(variants)){
    const selected=epochs.filter(f=>common.has(f.sample));
    const valid=selected.filter(f=>f.qualified);
    const rows=selected.flatMap(f=>f.sky);
    const bySystem=Object.fromEntries(Object.entries(group(rows,r=>r.prn[0])).map(([k,v])=>{
      const i=v.filter(r=>r.i>0),t=v.filter(r=>r.t>0);
      return [k,{rows:v.length,nI:i.length,nT:t.length,medianI:median(i.map(r=>r.i)),medianT:median(t.map(r=>r.t)),
        maxI:q(i.map(r=>r.i),1),maxT:q(t.map(r=>r.t),1)}];
    }));
    stats[name]={total:epochs.length,n:selected.length,...coordinates(selected,truth),
      qualified:{n:valid.length,...coordinates(valid,truth)},bySystem};
  }
  return {matched:errors.length,maxMismatch:Math.max(...errors),stats};
}
function replay(dir,truth){
  const summary=json(path.join(dir,'summary.json')),run=summary.runs[0];
  const manifest=json(path.join(dir,'inputs.json'));
  const output=lines(path.join(dir,'cold-1','stdout.txt'));
  const [calls,overMs,meanUs,p95Us,maxUs]=output.find(x=>x.startsWith('DISPATCH,'))?.split(',').slice(1).map(Number)??[];
  const obs=observations(output,truth.survey_ecef_m,dir);
  const motion=checkMotion(run.fixes,Number(manifest.metadata.ini.match(/sample_rate_hz=(\d+)/)[1]));
  const redundant=run.fixes.filter(f=>f.code_degrees_of_freedom>0);
  return {name:path.basename(dir),motion,ttff:run.epochs[0]?.ttff_signal_s??null,
    fixes:run.fixes.length,availability:run.fixes.length/manifest.seconds,cpu:run.receiver_cpu_seconds,
    cores:run.receiver_mean_cores,gaps:+run.gaps,drops:+run.drops,calls,overMs,meanUs,p95Us,maxUs,
    qualified:{n:run.fixes.filter(qualified).length,...coordinates(run.fixes.filter(qualified),truth)},
    atmosphere:atmosphere(dir,truth,run.fixes),
    ...coordinates(run.fixes,truth),redundant:{n:redundant.length,...coordinates(redundant,truth)},obs};
}
const report={live:[],historical:[]};
for(const name of fs.readdirSync(root)){
  const dir=path.join(root,name);
  if(fs.existsSync(path.join(dir,'metrics.json')))report.live.push(live(dir));
  if(fs.existsSync(path.join(dir,'summary.json')))report.historical.push(replay(dir,json(path.join(root,'lniks.json'))));
}
fs.writeFileSync(path.join(root,'report.json'),JSON.stringify(report,null,2)+'\n');
const csv=(name,rows)=>fs.writeFileSync(path.join(root,name),rows.map(r=>r.map(v=>typeof v==='number'?+v.toFixed(5):v).join(',')).join('\n')+'\n');
csv('per-prn.csv',[['trial','prn','observations','paired','median_m','rms_m','median_cn0_dbhz','paired_after_atmosphere','median_after_m','rms_after_m','postfit_rms_m'],
  ...report.historical.flatMap(r=>(r.obs.byPrn??[]).map(o=>[r.name,o.id,o.n,o.paired,o.median,o.rms,o.cn,o.correctedPairs,o.correctedMedian,o.correctedRms,o.postfitRms]))]);
csv('live.csv',[['trial','ttff_s','first_wall_s','conventional_s','qualified_s','fixes','qualified','provisional','confirmed','contradictions','availability','cn0_dbhz','losses','cpu_s','cores','gaps','drops','scatter_qualified_m','median_residual_m','motion_flags'],
  ...report.live.filter(r=>!r.name.startsWith('adc')).map(r=>[r.name,r.ttff,r.wall,r.conventional,r.qualified,r.n,r.nQualified,r.provisional,r.ok,r.bad,r.availability,r.cn,r.losses,r.cpu,r.cores,r.gaps,r.drops,r.scatterQualified,r.medianResidual,r.motion])]);
console.table(report.live.filter(r=>!r.name.startsWith('adc')).map(({postfitByPrn,ntp,...row})=>row));
console.table(report.historical.map(({obs,redundant,...row})=>row));
