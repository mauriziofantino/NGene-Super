// Real acquisitions and the crossed phase/frequency experiment documented in B8.
const {execFileSync:exec}=require('node:child_process');
const fs=require('node:fs');
const assert=require('node:assert/strict');
const [base,work,file,output]=process.argv.slice(2);
const seeds=[
  [32,-1950,2202.0241503906254,218092800,209853600],
  [12,2465,1284.795756835938,193075200,188529600],
  [32,-1950,1177.400737304688,223238400,212587200],
  [12,2470,4354.067158203125,194073600,189400800],
  [32,-1960,9354.80385253906,233472000,224102400],
  [12,2470,5380.989990234375,200908800,194947200],
  [12,2460,1305.8268652343759,223951200,219225600],
];
for(const phase of [3212.563143898,3211.8351252661087])
  for(const hz of [-1950,-1960])seeds.push([32,hz,phase,233472000,233472000]);
function observe(exe,seed) {
  const csv=exec(exe,[file,'2400000','3',...seed.map(String),'300009600','472595.5211526484'],
    {encoding:'utf8',windowsHide:true}).trim().split(/\r?\n/);
  assert.equal(csv.length,2);
  return Object.fromEntries(csv[0].split(',').map((field,index)=>[field,+csv[1].split(',')[index]]));
}
const records=[];
for(const seed of seeds){
  const before=observe(base,seed),after=observe(work,seed);
  records.push({seed,before,after});
  console.log(seed[0],seed[3],before.pseudorange_m,after.pseudorange_m);
  fs.writeFileSync(output,JSON.stringify(records,null,2)+'\n');
}
for(const index of [7,8]){
  assert(Math.abs(records[index].before.pseudorange_m-records[index+2].before.pseudorange_m)>190);
  assert(Math.abs(records[index].after.pseudorange_m-records[index+2].after.pseudorange_m)<.1);
}

