/* Compare two cold replays produced by replay.cjs, matching fixes by epoch and sample. */
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

function readRun(directory) {
  const read = name => JSON.parse(fs.readFileSync(path.join(directory, name), 'utf8'));
  const run = read('summary.json').runs.find(candidate => candidate.name === 'cold-1');
  assert(run, 'Expected a cold-1 replay');
  return {run, inputs: read('inputs.json'), timeline: read('cold-1/timeline.json')};
}

function ecef({latitude_deg, longitude_deg, height_m}) {
  const latitude = latitude_deg * Math.PI / 180;
  const longitude = longitude_deg * Math.PI / 180;
  const e2 = 6.6943799901413165e-3;
  const radius = 6378137 / Math.sqrt(1 - e2 * Math.sin(latitude)**2);
  return [(radius + height_m) * Math.cos(latitude) * Math.cos(longitude),
    (radius + height_m) * Math.cos(latitude) * Math.sin(longitude),
    (radius * (1 - e2) + height_m) * Math.sin(latitude)];
}

const fixKey = fix => `${fix.epoch}:${fix.sample}`;
const used = fix => fix.sky.filter(sat => sat.used)
  .map(sat => `${sat.constellation}:${sat.prn}`).sort().join(',');

function acquisition(data) {
  const fields = ['acquisition', 'galileo_acquisition', 'beidou_acquisition'];
  return Object.fromEntries(fields.map(field => {
    const first = data.timeline.find(point => point.confirmed[field]?.length);
    const captures = new Set();
    const prns = new Set();
    for (const point of data.timeline) for (const result of point.confirmed[field] ?? []) {
      captures.add(`${result.prn}:${result.epoch}:${result.first_sample}`);
      prns.add(result.prn);
    }
    return [field, {first_seen_signal_s: first ? Number(first.sample) / data.run.rate : null,
      first_seen_wall_s: first?.wall_seconds ?? null,
      searches: data.timeline.at(-1).acquisition[field]?.searches ?? null,
      confirmed_prns: [...prns].sort((a, b) => a - b), captures}];
  }));
}

function metrics(rows) {
  return {count: rows.length, rms_m: rows.length ?
    Math.sqrt(rows.reduce((sum, row) => sum + row.delta_m**2, 0) / rows.length) : null,
  max_m: rows.length ? Math.max(...rows.map(row => row.delta_m)) : null};
}

const [leftPath, rightPath] = process.argv.slice(2);
assert(leftPath && rightPath, 'Usage: node compare-replays.cjs LEFT_REPLAY RIGHT_REPLAY');
const left = readRun(leftPath);
const right = readRun(rightPath);
for (const field of ['capture_sha256', 'profile_sha256', 'seconds', 'start_seconds'])
  assert.equal(left.inputs[field], right.inputs[field], `Replay inputs differ: ${field}`);
assert.equal(left.inputs.metadata?.sha256, right.inputs.metadata?.sha256, 'Replay metadata differs');
for (const field of ['rate', 'processed', 'gaps', 'drops'])
  assert.equal(left.run[field], right.run[field], `Replay stream differs: ${field}`);

const leftFixes = new Map(left.run.fixes.map(fix => [fixKey(fix), fix]));
const rightFixes = new Map(right.run.fixes.map(fix => [fixKey(fix), fix]));
const matches = [];
for (const [key, leftFix] of leftFixes) {
  const rightFix = rightFixes.get(key);
  if (!rightFix) continue;
  const origin = ecef(leftFix);
  matches.push({epoch: leftFix.epoch, sample: leftFix.sample,
    delta_m: Math.hypot(...ecef(rightFix).map((value, index) => value - origin[index])),
    same_satellites: used(leftFix) === used(rightFix), left_satellites: used(leftFix),
    right_satellites: used(rightFix), left_vdop: leftFix.vdop, right_vdop: rightFix.vdop});
}
const leftAcquisition = acquisition(left);
const rightAcquisition = acquisition(right);
const searches = Object.fromEntries(Object.keys(leftAcquisition).map(field => {
  const {captures: leftCaptures, ...leftStats} = leftAcquisition[field];
  const {captures: rightCaptures, ...rightStats} = rightAcquisition[field];
  return [field, {left: leftStats, right: rightStats,
    shared_capture_confirmations: [...leftCaptures].filter(key => rightCaptures.has(key)).length,
    left_capture_confirmations: leftCaptures.size, right_capture_confirmations: rightCaptures.size}];
}));
const brief = data => ({platform: data.run.platform, architecture: data.run.architecture,
  executable_sha256: data.inputs.executable_sha256, wall_seconds: data.run.wall_seconds,
  mean_cpu_cores: data.run.receiver_mean_cores, epochs: data.run.epochs});
console.log(JSON.stringify({left: brief(left), right: brief(right), acquisition: searches,
  pvt: {...metrics(matches), same_satellites: metrics(matches.filter(row => row.same_satellites)),
    changed_satellites: metrics(matches.filter(row => !row.same_satellites)),
    left_only: [...leftFixes.keys()].filter(key => !rightFixes.has(key)),
    right_only: [...rightFixes.keys()].filter(key => !leftFixes.has(key)), matches}}, null, 2));
