/* Inspect real L1C prompt signs and check CNAV-2 systematic data without FEC. */
const fs = require('node:fs');

const frameSymbols = 1800;
const toiSymbols = 52;
const interleaveColumns = 46;
const interleaveRows = 38;

function validSystematicCrc(bits, frame, first, length, inverted) {
  let remainder = 0;
  let ones = 0;
  for (let index = first; index < first + length; ++index) {
    const received = frame + toiSymbols + index % interleaveColumns * interleaveRows +
      Math.floor(index / interleaveColumns);
    const bit = bits[received] ^ inverted;
    ones += bit;
    const feedback = (remainder >>> 23) ^ bit;
    remainder = ((remainder << 1) & 0xffffff) ^ (feedback ? 0x864cfb : 0);
  }
  // An all-zero payload satisfies CRC algebraically without evidence of a frame.
  return ones > 0 && ones < length && remainder === 0;
}

if (process.argv.length !== 3) {
  console.error('Usage: node inspect-prompts.cjs PROMPTS.csv');
  process.exit(2);
}

const [header, ...lines] = fs.readFileSync(process.argv[2], 'utf8').trim().split(/\r?\n/);
if (header !== 'first_sample,pilot_i,pilot_q,data_i,data_q,doppler_hz') {
  throw Error('Expected L1C replay prompt CSV');
}
const samples = lines.map(line => line.split(',').map(Number));
if (samples.length < frameSymbols ||
    samples.some(row => row.length !== 6 || row.some(value => !Number.isFinite(value)))) {
  throw Error('Expected at least 18 seconds of finite L1C prompts');
}
const dataBits = samples.map(row => Number(row[3] < 0));
const pilotBits = samples.map(row => Number(row[1] < 0));
let alternating = 0;
let repeatedPilot = 0;
for (let index = 1; index < frameSymbols; ++index) {
  alternating += Number(dataBits[index] !== dataBits[index - 1]);
}
for (let index = frameSymbols; index < Math.min(2 * frameSymbols, samples.length); ++index) {
  repeatedPilot += Number(pilotBits[index] === pilotBits[index - frameSymbols]);
}
const candidates = {sf2: [], sf3: []};
for (let frame = 0; frame + frameSymbols <= samples.length; ++frame) {
  for (const inverted of [0, 1]) {
    if (validSystematicCrc(dataBits, frame, 0, 600, inverted)) {
      candidates.sf2.push({frame, inverted});
    }
    if (validSystematicCrc(dataBits, frame, 1200, 274, inverted)) {
      candidates.sf3.push({frame, inverted});
    }
  }
}
console.log(JSON.stringify({
  symbols: samples.length,
  alternatingDataFirst18s: alternating,
  dataTransitionsCompared: frameSymbols - 1,
  repeatedPilotAt18s: repeatedPilot,
  pilotSymbolsCompared: Math.min(frameSymbols, samples.length - frameSymbols),
  systematicCrcCandidates: candidates,
}, null, 2));
