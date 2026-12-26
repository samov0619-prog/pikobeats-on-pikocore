import { test } from 'node:test';
import assert from 'node:assert/strict';
import { buildBankBlob, parseBankBlob, PCM16_FORMAT, LEGACY_FORMAT } from '../web/src/bank.ts';
import {
  makeSignals, makePrgPairs, combineUf2, packUf2, readUf2, SAMPLE_RATE, CAPACITY,
} from '../tools/audio_quality_bank.mjs';

test('signals are deterministic PCM16 at the production bank rate', () => {
  const a = makeSignals();
  const b = makeSignals();
  assert.equal(a.length, 11);
  for (let i = 0; i < a.length; i++) {
    assert.deepEqual(a[i].pcm, b[i].pcm);
    assert.equal(a[i].sampleRate, 22050);
    assert.equal(a[i].pcm.length, Math.round(a[i].seconds * SAMPLE_RATE));
  }
  assert.ok(a[0].pcm.every((v) => v === 0));
});

test('tones have the requested RMS and half-second coherent repeat points', () => {
  for (const s of makeSignals().filter((s) => s.kind === 'tone')) {
    let peak = 0;
    let squares = 0;
    for (const v of s.pcm) {
      peak = Math.max(peak, Math.abs(v));
      squares += v * v;
    }
    const amplitude = 32768 * 10 ** (s.db / 20);
    // Sampled sine peaks need not coincide with a frame (notably at 9 kHz).
    // RMS over these integer-cycle windows is A/sqrt(2), within PCM rounding.
    assert.ok(Math.abs(Math.sqrt(squares / s.pcm.length) - amplitude / Math.sqrt(2)) <= .5);
    assert.ok(peak <= amplitude + .5);
    let sine = 0;
    let cosine = 0;
    for (let frame = 0; frame < s.pcm.length; frame++) {
      const phase = 2 * Math.PI * s.hz * frame / SAMPLE_RATE;
      sine += s.pcm[frame] * Math.sin(phase);
      cosine += s.pcm[frame] * Math.cos(phase);
    }
    assert.ok(Math.abs(2 * sine / s.pcm.length - amplitude) <= 1);
    assert.ok(Math.abs(2 * cosine / s.pcm.length) <= 1);
    assert.equal(s.pcm[0], 0);
    assert.equal(s.pcm[SAMPLE_RATE / 2], 0);
    assert.equal(s.pcm[SAMPLE_RATE], 0);
    assert.ok(peak < 32767);
  }
});

test('sweep fades to silence; impulse and retrigger have distinct purposes', () => {
  const samples = makeSignals();
  assert.equal(samples[8].pcm[0], 0);
  assert.ok(Math.abs(samples[8].pcm.at(-1)) < 30);
  assert.equal(samples[9].pcm.filter((v) => v !== 0).length, 1);
  assert.ok(Math.abs(samples[10].pcm[SAMPLE_RATE / 2]) > 5000);
});

test('production bank builder/parser preserves every generated PCM frame', () => {
  const samples = makeSignals();
  const bytes = buildBankBlob(samples, CAPACITY, PCM16_FORMAT);
  const bank = parseBankBlob(bytes);
  assert.equal(bank.samples.length, 11);
  bank.samples.forEach((s, i) => {
    assert.equal(s.name, samples[i].name);
    assert.deepEqual(s.pcm, samples[i].pcm);
  });
});

test('PRG thirds select exact PCM at both stops, including imperfect ADC endpoints', () => {
  const signals = makeSignals();
  const pairs = makePrgPairs(signals);
  assert.equal(pairs.length, 5);
  pairs.forEach(({ samples }, i) => {
    const parsed = parseBankBlob(buildBankBlob(samples, CAPACITY, PCM16_FORMAT)).samples;
    const select = (adc) => parsed[Math.floor(adc * (parsed.length - 1) / 4095)];
    for (const adc of [0, 100, 1364]) assert.deepEqual(select(adc).pcm, signals[2 * i + 1].pcm);
    for (const adc of [1365, 2048, 2729]) assert.deepEqual(select(adc).pcm, signals[0].pcm);
    for (const adc of [2730, 3995, 4094, 4095]) assert.deepEqual(select(adc).pcm, signals[2 * i + 2].pcm);
    assert.equal(new Set(parsed.map((s) => s.name)).size, parsed.length);
  });
});

test('combined UF2 keeps firmware, leaves settings untouched, and contains exact bank', () => {
  const firmware = packUf2(new Map([[0x10000000, Buffer.alloc(256, 0x42)]]));
  const bank = buildBankBlob(makeSignals(), CAPACITY, PCM16_FORMAT);
  const combined = readUf2(combineUf2(firmware, bank));
  assert.deepEqual(combined.get(0x10000000), Buffer.alloc(256, 0x42));
  assert.ok(!combined.has(0x1007f000));
  const data = Buffer.concat([...combined].filter(([a]) => a >= 0x10080000).map(([, b]) => b));
  assert.deepEqual(data.subarray(0, bank.length), Buffer.from(bank));
  assert.ok(data.subarray(bank.length).every((v) => v === 255));
});

test('rejects malformed, duplicate and overlapping UF2 inputs', () => {
  assert.throws(() => readUf2(Buffer.alloc(512)));
  const firmware = packUf2(new Map([[0x1007f000, Buffer.alloc(256)]]));
  const bank = buildBankBlob(makeSignals(), CAPACITY, PCM16_FORMAT);
  assert.throws(() => combineUf2(firmware, bank), /settings/);
  const page = packUf2(new Map([[0x10000000, Buffer.alloc(256)]]));
  page.writeUInt32LE(2, 24);
  const duplicate = Buffer.concat([page, page]);
  duplicate.writeUInt32LE(1, 512 + 20);
  assert.throws(() => readUf2(duplicate), /address/);
});

test('rejects legacy and trailing bank data rather than flashing the wrong format', () => {
  const firmware = packUf2(new Map([[0x10000000, Buffer.alloc(256)]]));
  const bank = buildBankBlob(makeSignals(), CAPACITY, PCM16_FORMAT);
  assert.throws(() => combineUf2(firmware, Buffer.concat([bank, Buffer.alloc(256)])), /complete PCM16/);
  const legacy = buildBankBlob([], CAPACITY, LEGACY_FORMAT);
  assert.throws(() => combineUf2(firmware, legacy), /complete PCM16/);
  const oversized = buildBankBlob(makeSignals(), CAPACITY + 4096, PCM16_FORMAT);
  assert.throws(() => combineUf2(firmware, oversized), /complete PCM16/);
});
