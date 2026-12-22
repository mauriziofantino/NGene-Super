// Make a fresh development-only receiver. Never edit the original working sources.
const fs=require('node:fs'),path=require('node:path'),assert=require('node:assert/strict');
const {execFileSync:exec}=require('node:child_process');
const [dest,version,revision='70c7352']=process.argv.slice(2);
assert(['base','work','single','atmosphere','async'].includes(version)&&dest);
const root=path.resolve('build');
const dir=path.resolve(dest);
assert(dir.startsWith(root+path.sep)&&!fs.existsSync(dir));
fs.mkdirSync(dir);
const args=[revision,'--','CMakeLists.txt','cmake','web','apps','src','include','third_party','assets','config','scripts','vcpkg.json','tests','benchmarks'];
if(version==='base'){
  const file=path.join(dir,'source.tar');
  exec('git',['archive','-o',file,...args]);
  exec('tar',['-xf',file,'-C',dir]);
} else {
  for(const name of args.slice(2))fs.cpSync(name,path.join(dir,name),{recursive:true});
}
function insert(file,anchor,code) {
  const name=path.join(dir,file);
  const source=fs.readFileSync(name,'utf8').replace(/\r\n/g,'\n');
  assert.equal(source.split(anchor).length,2,anchor);
  fs.writeFileSync(name,source.replace(anchor,()=>code));
}
// The development process runs a single stream at a time.
insert('src/receiver/core/receiver.c','#include <stdlib.h>',String.raw`
#include <stdlib.h>
#include <stdio.h>
static unsigned long long histogram[5001];
static double maxUs, sumUs;
static unsigned long long overMs, countCalls;
`);
insert('src/receiver/core/receiver.c','    TNgIqView window;\n    size_t k;',String.raw`    const double begin = NgMonotonicSeconds();
    TNgIqView window;
    size_t k;`);
insert('src/receiver/core/receiver.c','    NgRingRelease(ring);\n    return NG_OK;',String.raw`    NgRingRelease(ring);
    const double us = (NgMonotonicSeconds() - begin) * 1e6;
    if (us >= 0) {
        ++histogram[us >= 5000 ? 5000 : (unsigned)us];
        sumUs += us;
        if (us > maxUs) maxUs = us;
        overMs += us > 1000;
        ++countCalls;
    }
    return NG_OK;`);
insert('src/receiver/core/receiver.c','    stats->ringHighWater = NgRingHighWater(ring);\n    free(assembly);',String.raw`    stats->ringHighWater = NgRingHighWater(ring);
    free(assembly);
    unsigned long long cumulative = 0;
    for (unsigned bin = 0; bin <= 5000; ++bin) {
        cumulative += histogram[bin];
        if (cumulative * 100 >= 95 * countCalls) {
            printf("DISPATCH,%llu,%llu,%.6f,%u,%.6f\n",countCalls,overMs,
                   sumUs / (double)countCalls,bin,maxUs);
            fflush(stdout);
            break;
        }
    }`);
insert('src/receiver/tracking/bank.c','#include <stdlib.h>','#include <stdlib.h>\n#include <stdio.h>');
const fields=['toe','sqrtA','eccentricity','meanAnomaly0','deltaN','capitalOmega0','i0','omega','capitalOmegaDot','iDot','capitalCuc','capitalCus','capitalCrc','capitalCrs','capitalCic','capitalCis','axisRate','meanMotionRate'];
const clock=['toc','af[0]','af[1]','af[2]','tGroupDelay','bgd_E1E5a','bgd_E1E5b','beidouDataIsc'];
const anchor=version==='base'?'pool->config.preferGpsL1c, NgEgnosCorrections(pool->egnos), solution);':
  'job->config.preferGpsL1c, corrections, solution);';
const compat=version==='base'?'':'\n    const TNgPvtJob *pool = job;';
insert('src/receiver/tracking/bank.c',anchor,anchor+compat+String.raw`
    if (!solution->available) return;
    for (unsigned slot = 0; slot < 64; ++slot) {
        const TNgTrackingSnapshot *ch = channels + slot;
        const TNgBroadcast *b = &ch->navigation.broadcast;
        TNgPvtObservation obs;
        double xyz[3],velocity[3],bias,drift;
        if (NgPvtObserve(ch,pool->epoch,pool->expected,pool->sampleRate,solution->towSeconds,&obs)!=NG_OK ||
            !NgPvtSatellite(b,ch->constellation,obs.nativeTransmitTow,xyz,velocity,&bias,&drift)) continue;
        printf("OBS,%llu,%u,%u,%llu,%llu,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g",
                (unsigned long long)pool->expected,ch->constellation,ch->prn,
                (unsigned long long)ch->endSample,(unsigned long long)ch->navigation.boundarySample,
                ch->codePhaseChips,obs.nativeTransmitTow,obs.pseudorange,obs.rangeRate,ch->cn0DbHz,
                xyz[0],xyz[1],xyz[2],bias);
        const double orbit[] = {`+fields.map(key=>'b->eph.'+key).concat(clock.map(key=>'b->clk.'+key)).join(',')+String.raw`};
        for(unsigned n=0;n<sizeof(orbit)/sizeof(double);++n) printf(",%.17g",orbit[n]);
        puts("");
    }`);
if(version==='atmosphere') {
  const dump=anchor+compat;
  insert('src/receiver/tracking/bank.c',dump,dump+String.raw`
    const char *path = getenv("NGENE_LAB_EPOCHS");
    FILE *stream = path ? fopen(path, "ab") : NULL;
    if (!stream || fwrite(&pool->epoch,sizeof(pool->epoch),1,stream)!=1 ||
        fwrite(&pool->expected,sizeof(pool->expected),1,stream)!=1 ||
        fwrite(&pool->sampleRate,sizeof(pool->sampleRate),1,stream)!=1 ||
        fwrite(channels,sizeof(*channels),64,stream)!=64 || fclose(stream)) abort();`);
  insert('src/receiver/navigation/pvt.c','#include <float.h>','#include <float.h>\nint ngLabTropo = 1;');
  insert('src/receiver/navigation/pvt.c','tropo = Troposphere(elevation, height);','tropo = ngLabTropo ? Troposphere(elevation, height) : 0;');
  fs.copyFileSync(path.join(__dirname,'atmosphere.c'),path.join(dir,'atmosphere.c'));
  fs.appendFileSync(path.join(dir,'CMakeLists.txt'),'\nadd_executable(atmosphere atmosphere.c)\ntarget_link_libraries(atmosphere PRIVATE ngene_core)\n');
}
if(version==='work'||version==='atmosphere')insert('src/receiver/tracking/bank.c','#define NG_BANK_BATCH_MS 1u','#define NG_BANK_BATCH_MS 4u');
if(['work','single','atmosphere'].includes(version)){
  insert('src/receiver/tracking/bank.c',`    job->ready = 1;
    job->done = 0;
    NgConditionSignal(&job->wake);
    NgMutexUnlock(&job->mutex);`,`    ComputePoolPvt(job);
    job->done = 1;
    NgMutexUnlock(&job->mutex);
    CollectPvt(pool, 0);`);
}
// File-only builds use the installed C runtime.
insert('CMakeLists.txt','        ngene_stage_runtime(\u0024{runtime})','        # file-only timing bench');

