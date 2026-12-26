// Node >=22.18: native TypeScript stripping loads the production bank packer.
import { createHash } from 'node:crypto';
import { readFile, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { BANK_HEADER_SIZE, buildBankBlob, parseBankBlob, PCM16_FORMAT } from '../web/src/bank.ts';

export const SAMPLE_RATE = PCM16_FORMAT.sampleRate;
export const BANK_OFFSET = 524288;
export const CAPACITY = 16 * 1024 * 1024 - BANK_OFFSET - BANK_HEADER_SIZE;
const FLASH_BASE = 0x10000000;
const FAMILY = 0xe48bff56;
const sha = (bytes) => createHash('sha256').update(bytes).digest('hex');

export function makeSignals() {
  const tone = (hz, db) => (t) => 10 ** (db / 20) * Math.sin(2 * Math.PI * hz * t);
  const specs = [
    { name: '00_silence', kind: 'silence', seconds: 2, sample: () => 0 },
    ...[[1000, -12], [1000, -3], [1000, -36], [1000, -60],
      [100, -12], [5000, -12], [9000, -12]].map(([hz, db], i) => ({
      name: `${String(i + 1).padStart(2, '0')}_${hz}Hz_m${-db}dB`,
      kind: 'tone', seconds: 2, hz, db, sample: tone(hz, db),
    })),
    {
      name: '08_sweep_20_10000Hz_m12dB', kind: 'sweep', seconds: 4, db: -12,
      // Analytic phase of a logarithmic sweep, with 20 ms endpoint ramps.
      sample: (t) => {
        const k = Math.log(10000 / 20) / 4;
        const ramp = Math.max(0, Math.min(1, t / .02, (4 - t) / .02));
        return 10 ** (-12 / 20) * ramp * Math.sin(2 * Math.PI * 20 * Math.expm1(k * t) / k);
      },
    },
    {
      name: '09_impulse_m12dB', kind: 'impulse', seconds: .5, db: -12,
      sample: (_t, frame) => frame === Math.round(.05 * SAMPLE_RATE) ? 10 ** (-12 / 20) : 0,
    },
    {
      name: '10_retrigger_71p3Hz_m12dB', kind: 'retrigger', seconds: 2, hz: 71.3, db: -12,
      sample: tone(71.3, -12),
    },
  ];
  return specs.map(({ sample, ...spec }) => {
    const pcm = Int16Array.from({ length: Math.round(spec.seconds * SAMPLE_RATE) },
      (_, i) => Math.max(-32768, Math.min(32767, Math.round(sample(i / SAMPLE_RATE, i) * 32768))));
    let maximum = 0;
    for (const value of pcm) maximum = Math.max(maximum, Math.abs(value));
    return {
      ...spec, pcm, id: spec.name, bpm: 120, beats: 1,
      peak: Math.min(255, Math.ceil(maximum / 128)),
      sampleRate: SAMPLE_RATE, cropStart: 0, cropEnd: pcm.length,
    };
  });
}

export function makePrgPairs(signals = makeSignals()) {
  const [silence, reference, loud, quiet, faint, bass, mid, high, sweep, impulse, retrigger] = signals;
  return [
    ['01-levels', reference, loud],
    ['02-quiet', quiet, faint],
    ['03-response', bass, mid],
    ['04-high-sweep', high, sweep],
    ['05-timing', impulse, retrigger],
  ].map(([label, left, right]) => {
    // Track + PRG selects floor(adc * (count - 1) / 4095). With four slots,
    // 0,1,2 each occupy a third and slot 3 is selected only at exactly 4095.
    // Give that last code the same PCM as the rest of the right-hand zone.
    const samples = [left, silence, right, right].map((s, i) => {
      const name = `${['L', 'C', 'R', 'R_max'][i]}_${s.name}`;
      return { ...s, name, id: name };
    });
    return { label, samples };
  });
}

export function readUf2(bytes) {
  if (!bytes.length || bytes.length % 512) throw new Error('Invalid UF2 length');
  const pages = new Map();
  for (let i = 0; i < bytes.length / 512; i++) {
    const b = Buffer.from(bytes.subarray(i * 512, (i + 1) * 512));
    if (b.readUInt32LE(0) !== 0x0a324655 || b.readUInt32LE(4) !== 0x9e5d5157 ||
        b.readUInt32LE(508) !== 0x0ab16f30 || b.readUInt32LE(8) !== 0x2000 ||
        b.readUInt32LE(16) !== 256 || b.readUInt32LE(20) !== i ||
        b.readUInt32LE(24) !== bytes.length / 512 || b.readUInt32LE(28) !== FAMILY) {
      throw new Error('Expected standard RP2040 flash UF2 with 256-byte pages');
    }
    const address = b.readUInt32LE(12);
    if (address % 256 || address < FLASH_BASE || pages.has(address)) throw new Error('Invalid UF2 page address');
    pages.set(address, b.subarray(32, 288));
  }
  return pages;
}

export function packUf2(pages) {
  const result = Buffer.alloc(pages.size * 512);
  [...pages].sort(([a], [b]) => a - b).forEach(([address, data], i) => {
    if (data.length !== 256 || address % 256) throw new Error('Invalid UF2 page');
    const offset = i * 512;
    [0x0a324655, 0x9e5d5157, 0x2000, address, 256, i, pages.size, FAMILY]
      .forEach((value, j) => result.writeUInt32LE(value, offset + j * 4));
    result.set(data, offset + 32);
    result.writeUInt32LE(0x0ab16f30, offset + 508);
  });
  return result;
}

export function combineUf2(firmware, bank) {
  const pages = readUf2(firmware);
  // Refuse to package another kit over a previously combined image.
  for (const address of pages.keys()) {
    if (address >= FLASH_BASE + BANK_OFFSET - 4096) throw new Error('Firmware touches settings or bank');
  }
  const parsed = parseBankBlob(bank);
  const declaredCapacity = new DataView(bank.buffer, bank.byteOffset, bank.byteLength).getUint32(24, true);
  if (parsed.format.version !== PCM16_FORMAT.version || declaredCapacity > CAPACITY ||
      parsed.audioBytes > CAPACITY ||
      bank.length !== BANK_HEADER_SIZE + parsed.audioBytes) {
    throw new Error('Expected a complete PCM16 bank for the 16 MiB board');
  }
  const padded = Buffer.alloc(Math.ceil(bank.length / 256) * 256, 0xff);
  padded.set(bank);
  for (let offset = 0; offset < padded.length; offset += 256) {
    pages.set(FLASH_BASE + BANK_OFFSET + offset, padded.subarray(offset, offset + 256));
  }
  return packUf2(pages);
}

async function main() {
  if (process.argv.length > 3) throw new Error('Usage: node tools/audio_quality_bank.mjs [output-prefix | --pairs]');
  const cache = await readFile('build/CMakeCache.txt', 'utf8');
  if (!/^PIKO_CLEAN_AUDIO:BOOL=ON$/m.test(cache) ||
      !/^PICO_FLASH_SIZE_BYTES:STRING=16777216$/m.test(cache)) {
    throw new Error('Build the clean firmware for the 16 MiB board first');
  }
  const firmware = await readFile('build/pikocore.uf2');
  const binary = await readFile('build/pikocore.bin');
  const pages = readUf2(firmware);
  const addresses = [...pages.keys()].sort((a, b) => a - b);
  if (!binary.length || addresses.length !== Math.ceil(binary.length / 256) ||
      addresses[0] !== FLASH_BASE || addresses.some((a, i) => a !== FLASH_BASE + i * 256) ||
      !Buffer.concat(addresses.map((a) => pages.get(a))).subarray(0, binary.length).equals(binary)) {
    throw new Error('Firmware BIN and UF2 do not match');
  }
  const signals = makeSignals();
  if (process.argv[2] === '--pairs') {
    for (const { label, samples } of makePrgPairs(signals)) {
      await writeKit(resolve(`build/pikocore-ab-${label}`), samples, firmware, binary, pages, true);
    }
  } else {
    await writeKit(resolve(process.argv[2] ?? 'build/pikocore-audio-tests'), signals, firmware, binary, pages, false);
  }
}

async function writeKit(prefix, samples, firmware, binary, pages, paired) {
  const bank = buildBankBlob(samples, CAPACITY, PCM16_FORMAT);
  const uf2 = combineUf2(firmware, bank);
  const combinedPages = readUf2(uf2);
  for (const [address, data] of pages) {
    if (!combinedPages.get(address).equals(data)) throw new Error('Firmware changed while packaging');
  }
  const manifest = {
    sampleRate: SAMPLE_RATE, format: 'PCM16 mono, no normalization, no dither',
    bankVersion: 3, bankOffset: BANK_OFFSET, capacityBytes: CAPACITY,
    firmwareBinSha256: sha(binary), firmwareUf2Sha256: sha(firmware),
    bankSha256: sha(bank), combinedUf2Sha256: sha(uf2),
    controls: 'One active track, native pitch, fixed master and sample level for the whole run.',
    ...(paired ? {
      prg: { left: samples[0].name, center: samples[1].name, right: samples[2].name },
      safety: 'Lower monitor volume before boot: track 1 starts on the LEFT signal. Check input headroom before moving right.',
      limitations: 'Hold track 1 without SHIFT and move PRG across zones. R_max duplicates R. Sweep needs 4 s without retrigger.',
    } : {
      safety: 'Start with 00_silence. Reduce speaker/monitor volume. Check input headroom before 02.',
      limitations: 'Sweep needs an uninterrupted 4 s playback. 10 deliberately tests abrupt retrigger.',
    }),
    signals: samples.map(({ pcm, id, name, kind, seconds, hz, db }) => ({
      id, name, kind, seconds, hz, db, frames: pcm.length,
    })),
  };
  await writeFile(`${prefix}.pikobank`, bank);
  await writeFile(`${prefix}.uf2`, uf2);
  await writeFile(`${prefix}.json`, `${JSON.stringify(manifest, null, 2)}\n`);
  console.log(`Created ${prefix}.{pikobank,uf2,json}`);
  console.log(`Unchanged firmware BIN: ${manifest.firmwareBinSha256}`);
  console.log(`Test signals: ${samples.length}; PCM bytes: ${bank.length - BANK_HEADER_SIZE}`);
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await main();
}
