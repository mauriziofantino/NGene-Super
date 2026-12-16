// Real native provider worker, transport and cache, without public services or credentials.
// Run with node tests/native_assistance.cjs path/to/ngene_assistance_tests.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const net = require('node:net');
const {gzipSync} = require('node:zlib');
const {spawn} = require('node:child_process');
const {once} = require('node:events');
const now = Math.floor(Date.now()/1000) + 18 - 60;
function rinex(prn) {
  const date = new Date(now*1000).toISOString().slice(0,19).replace(/[-T:]/g,' ');
  const row = values => values.map(n=>n.toExponential(12).padStart(19)).join('')+'\n';
  const lines = [[7,0,0,0],[0,0.01,0,5153],[(now-315964800)%604800,0,0,0],
    [0.95,0,0,-8e-9],[0,0,0,0],[0,0,0,7],[0,0,0,0]];
  return gzipSync('     4.00'.padEnd(20)+'N'.padEnd(40)+'RINEX VERSION / TYPE\n'+
    ' '.repeat(60)+'END OF HEADER\n> EPH '+prn+' LNAV\n'+prn+' '+date+row([0.0001,0,0])+
    lines.map(values=>'    '+row(values)).join(''));
}
// Re-date the C test vectors so the worker must enforce the normal two-hour gate.
function rtcm(gps) {
  const vectors = fs.readFileSync(path.join(__dirname,'test_assistance.c'),'utf8');
  const data = vectors.split('char '+(gps?'gps':'galileo')+'[] = {')[1].split('};')[0];
  const frame = Buffer.from(data.match(/0x\w+/g).map(Number));
  function put(start,len,value) {
    for(let i=0;i<len;i++) {
      const offset=24+start+i, mask=128>>(offset%8);
      frame[offset>>3]=(frame[offset>>3]&~mask)|((value>>(len-i-1))&1?mask:0);
    }
  }
  const time = now-(gps?315964800:935280000);
  put(18,gps?10:12,Math.floor(time/604800));
  for (const pos of gps?[56,288]:[62,294])
    put(pos,gps?16:14,Math.floor(time%604800/(gps?16:60)));
  let crc=0;
  for(const byte of frame.subarray(0,-3)) {
    crc ^= byte<<16;
    for(let bit=0;bit<8;bit++) crc=(crc<<1)^((crc&0x800000)?0x1864cfb:0);
  }
  frame.writeUIntBE(crc,frame.length-3,3);
  return frame;
}
async function run() {
  const dir=fs.mkdtempSync(path.join(path.dirname(path.resolve(process.argv[2])),'provider-test-'));
  let firstOrbitReady = false;
  let releaseGalileo;
  const server=net.createServer(socket=>{
    let request='';
    socket.on('data',function receive(data) {
      request+=data.toString();
      if(!request.includes('\r\n\r\n')) return;
      socket.off('data',receive);
      const route=request.split(' ')[1];
      if(route==='/bad') return socket.end('HTTP/1.1 404 Missing\r\nContent-Length: 0\r\n\r\n');
      const send = () => {
        const body=route==='/archive'?rinex('G07'):rtcm(route==='/gps');
        socket.write(route==='/gal'?'ICY 200 OK\r\n':
          'HTTP/1.1 200 OK\r\nContent-Length: '+body.length+'\r\n\r\n');
        socket.write(body.subarray(0,4));
        setTimeout(()=>socket.end(body.subarray(4)),10);
      };
      if (route === '/gal' && !firstOrbitReady) releaseGalileo = send;
      else send();
    });
  });
  const host='127.0.0.1';
  server.listen(0,host);
  await once(server,'listening');
  try {
    const {port}=server.address(), url='http://'+host+':'+port;
    const providers=[
      {name:'negative',protocol:'rinex',url:url+'/bad'},
      {name:'http',protocol:'rinex',url:url+'/archive'},
      {name:'local',protocol:'rinex',file:'local.gz'},
      {name:'gps',protocol:'ntrip',version:2,host,port,mountpoint:'gps'},
      {name:'gal',protocol:'ntrip',version:1,host,port,mountpoint:'gal'}
    ].map(p=>({...p,enabled:true,timeout_seconds:2,stream_seconds:1}));
    fs.writeFileSync(path.join(dir,'local.gz'),rinex('G08'));
    fs.writeFileSync(path.join(dir,'assistance-providers.json'),JSON.stringify({version:1,providers}));
    const child=spawn(process.argv[2],['--providers-loopback',dir],{stdio:['ignore','pipe','inherit'],windowsHide:true,
      env:{...process.env,no_proxy:'127.0.0.1',NO_PROXY:'127.0.0.1'}});
    let output = '';
    child.stdout.on('data', data => {
      output += data.toString();
      if (!firstOrbitReady && output.includes('First provider orbit ready')) {
        firstOrbitReady = true;
        releaseGalileo?.();
      }
    });
    const [exit]=await once(child,'close');
    assert(firstOrbitReady, 'First RINEX orbit was delivered before the last provider could respond');
    const status=JSON.parse(fs.readFileSync(path.join(dir,'assistance-status.json')));
    assert.equal(status.providers[0].http_status,404);
    assert.equal(status.providers[0].state,'error');
    for (const item of status.providers.slice(1)) {
      assert.equal(item.updates,1,item.name+' '+item.error);
      if (item.protocol==='ntrip') assert.equal(item.rtcm_frames,1);
    }
    assert.equal(exit,0);
    assert.ok(fs.statSync(path.join(dir,'navigation-import.txt')).size);
    console.log('Native RINEX, NTRIP and HTTP error test passed');
  } finally {server.close();}
}
run().catch(error=>{console.error(error);process.exitCode=1;});
