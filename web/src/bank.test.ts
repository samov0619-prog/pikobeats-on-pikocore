import { describe, expect, it } from 'vitest';
import {
  BANK_HEADER_SIZE,
  BANK_MAGIC,
  BANK_MAX_SAMPLES,
  BANK_SAMPLE_RECORD_SIZE,
  LEGACY_FORMAT,
  PCM16_FORMAT,
  buildBankBlob,
  parseBankBlob,
  parseBankBackup,
  snapshotBankBlob,
  usedAudioBytes,
  type BankSample,
} from './bank';
import { estimateBpmFromFrames, inferBeatsFromName, inferBpmFromName } from './audio';

function sample(index: number, pcm = new Uint8Array([index & 0xff])): BankSample {
  return {
    id: String(index),
    name: `Sample ${index + 1}`,
    bpm: 170,
    beats: 8,
    peak: 64,
    pcm,
    sampleRate: LEGACY_FORMAT.sampleRate,
    cropStart: 0,
    cropEnd: pcm.length,
  };
}

describe('pikocore bank format', () => {
  it('round-trips sample metadata and raw pcm', () => {
    const pcm = new Uint8Array([0, 1, 255, 128]);
    const blob = buildBankBlob(
      [
        {
          id: 'a',
          name: 'Amen',
          bpm: 170,
          beats: 16,
          peak: 127,
          pcm,
          sampleRate: LEGACY_FORMAT.sampleRate,
          cropStart: 1,
          cropEnd: 3,
        },
      ],
      1024,
    );

    const parsed = parseBankBlob(blob);
    expect(parsed.samples).toHaveLength(1);
    expect(parsed.samples[0].name).toBe('Amen');
    expect(parsed.samples[0].bpm).toBe(170);
    expect(parsed.samples[0].beats).toBe(16);
    expect(Array.from(parsed.samples[0].pcm)).toEqual([1, 255]);
  });

  it('builds and parses a full 128-sample bank', () => {
    const samples = Array.from({ length: BANK_MAX_SAMPLES }, (_, index) => sample(index));
    const blob = buildBankBlob(samples, samples.length);
    const parsed = parseBankBlob(blob);

    expect(blob).toHaveLength(BANK_HEADER_SIZE + samples.length);
    expect(parsed.samples).toHaveLength(BANK_MAX_SAMPLES);
    expect(parsed.samples[127].name).toBe('Sample 128');
    expect(Array.from(parsed.samples[127].pcm)).toEqual([127]);
  });

  it('rejects more than 128 samples', () => {
    const samples = Array.from({ length: BANK_MAX_SAMPLES + 1 }, (_, index) => sample(index));

    expect(() => buildBankBlob(samples, samples.length)).toThrow('pikocore supports up to 128 samples');
  });

  it('rejects v1 4 KiB banks as unsupported', () => {
    const blob = new Uint8Array(4096);
    const view = new DataView(blob.buffer);
    view.setUint32(0, BANK_MAGIC, true);
    view.setUint32(4, 1, true);
    view.setUint32(8, 4096, true);

    expect(() => parseBankBlob(blob)).toThrow('Unsupported pikocore bank');
  });

  it('rejects banks that exceed audio capacity', () => {
    expect(() => buildBankBlob([sample(0, new Uint8Array([1, 2]))], 1)).toThrow('Audio bank exceeds device capacity');
  });

  it('keeps all sample records inside the v2 header', () => {
    expect(32 + BANK_MAX_SAMPLES * BANK_SAMPLE_RECORD_SIZE).toBeLessThanOrEqual(BANK_HEADER_SIZE);
  });
});

describe('bank backups', () => {
  it('saves the original bytes, including reserved header data and flags', () => {
    const blob = buildBankBlob([sample(0, new Uint8Array([0, 128, 255]))], 4096);
    blob[28] = 37;
    blob[32 + 13] = 42;
    const original = blob.slice();
    const snapshot = snapshotBankBlob(blob);

    expect(snapshot.bytes).toEqual(original);
    blob.fill(0);
    snapshot.bank.samples[0].pcm.fill(99);
    expect(snapshot.bytes).toEqual(original);
  });

  it('restores every PCM byte, order and metadata without audio re-encoding', () => {
    const pcm = Uint8Array.from({ length: 256 }, (_, i) => i);
    const first = { ...sample(0, pcm), name: 'Quiet kick', bpm: 123, beats: 4, peak: 3 };
    const second = { ...sample(1, new Uint8Array([128, 129, 128, 127])), name: 'Tail' };
    const original = buildBankBlob([first, second], 8192);
    const snapshot = snapshotBankBlob(original);
    // A different board capacity requires a new header, not new audio.
    const restored = parseBankBackup(snapshot.bytes, 512);
    const upload = buildBankBlob(restored.samples, 512);
    const reread = parseBankBlob(upload);

    expect(reread.samples.map(({ id: _id, ...s }) => s)).toEqual(
      parseBankBlob(original).samples.map(({ id: _id, ...s }) => s),
    );
    expect(upload.slice(BANK_HEADER_SIZE)).toEqual(original.slice(BANK_HEADER_SIZE));
  });

  it('backs up and opens an empty valid bank', () => {
    const snapshot = snapshotBankBlob(buildBankBlob([], 0));
    expect(parseBankBackup(snapshot.bytes, 0).samples).toEqual([]);
  });

  it('rejects a backup that does not fit the connected board', () => {
    const blob = buildBankBlob([sample(0, new Uint8Array([1, 2]))], 8192);
    expect(() => parseBankBackup(blob, 1)).toThrow('Backup exceeds device capacity');
  });

  it('rejects a truncated backup', () => {
    const blob = buildBankBlob([sample(0, new Uint8Array([1, 2]))], 128);
    expect(() => snapshotBankBlob(blob.slice(0, -1))).toThrow('Bank audio is truncated');
  });

  it('rejects a bank claiming audio outside its declared capacity', () => {
    const blob = buildBankBlob([sample(0)], 128);
    new DataView(blob.buffer).setUint32(24, 0, true);
    expect(() => parseBankBackup(blob, 128)).toThrow('Bank audio exceeds declared capacity');
  });

  it.each([4, 8, 10])('rejects invalid sample metadata at record byte %i', (offset) => {
    const blob = buildBankBlob([sample(0)], 128);
    const view = new DataView(blob.buffer);
    if (offset === 4) view.setUint32(32 + offset, 0, true);
    else view.setUint16(32 + offset, 0, true);
    expect(() => parseBankBackup(blob, 128)).toThrow('Invalid sample metadata');
  });

  it('rejects out-of-range sample offsets', () => {
    const blob = buildBankBlob([sample(0)], 128);
    new DataView(blob.buffer).setUint32(32, 0xffffffff, true);
    expect(() => parseBankBackup(blob, 128)).toThrow('Sample range exceeds bank audio');
  });

  it('rejects unsupported bank versions rather than guessing their PCM format', () => {
    const blob = buildBankBlob([sample(0)], 128);
    new DataView(blob.buffer).setUint32(4, 4, true);
    expect(() => parseBankBackup(blob, 128)).toThrow('Unsupported pikocore bank');
  });
});

function pcm16(values = new Int16Array([-32768, -1, 0, 1, 32767])): BankSample {
  return { ...sample(0), pcm: values, sampleRate: PCM16_FORMAT.sampleRate, cropEnd: values.length };
}

describe('PCM16 bank', () => {
  it('stores signed little-endian PCM with byte offsets and frame lengths', () => {
    const blob = buildBankBlob([pcm16(), pcm16(new Int16Array([42]))], 12, PCM16_FORMAT);
    const view = new DataView(blob.buffer);
    expect(view.getUint32(4, true)).toBe(3);
    expect(view.getUint32(12, true)).toBe(22050);
    expect(view.getUint32(20, true)).toBe(12);
    expect(view.getUint32(32 + 4, true)).toBe(5);
    expect(view.getUint32(32 + BANK_SAMPLE_RECORD_SIZE, true)).toBe(10);
    expect(Array.from(blob.slice(BANK_HEADER_SIZE))).toEqual([0, 128, 255, 255, 0, 0, 1, 0, 255, 127, 42, 0]);
    const parsed = parseBankBlob(blob);
    expect(parsed.format).toEqual(PCM16_FORMAT);
    expect(parsed.samples[0].pcm).toBeInstanceOf(Int16Array);
    expect(parsed.samples[0].pcm).toEqual(pcm16().pcm);
    expect(parsed.samples[0].sampleRate).toBe(22050);
  });

  it('round-trips every PCM16 level without quantization', () => {
    const values = Int16Array.from({ length: 65536 }, (_, i) => i - 32768);
    const blob = buildBankBlob([pcm16(values)], values.byteLength, PCM16_FORMAT);
    expect(parseBankBlob(blob).samples[0].pcm).toEqual(values);
  });

  it('crops in frames but accounts for capacity in bytes', () => {
    const s = { ...pcm16(), cropStart: 1, cropEnd: 4 };
    expect(usedAudioBytes([s])).toBe(6);
    const blob = buildBankBlob([s], 6, PCM16_FORMAT);
    expect(parseBankBlob(blob).samples[0].pcm).toEqual(new Int16Array([-1, 0, 1]));
    expect(() => buildBankBlob([s], 5, PCM16_FORMAT)).toThrow('exceeds device capacity');
  });

  it('backs up PCM16 without conversion and rebuilds for another capacity', () => {
    const original = buildBankBlob([pcm16()], 1024, PCM16_FORMAT);
    const snapshot = snapshotBankBlob(original);
    const restored = parseBankBackup(snapshot.bytes, 10, PCM16_FORMAT);
    const rebuilt = buildBankBlob(restored.samples, 10, PCM16_FORMAT);
    expect(rebuilt.slice(BANK_HEADER_SIZE)).toEqual(original.slice(BANK_HEADER_SIZE));
    expect(new DataView(rebuilt.buffer).getUint32(24, true)).toBe(10);
  });

  it('never silently converts a backup or samples for another firmware', () => {
    const old = buildBankBlob([sample(0)], 128);
    const modern = buildBankBlob([pcm16()], 128, PCM16_FORMAT);
    expect(() => parseBankBackup(old, 128, PCM16_FORMAT)).toThrow('format does not match device');
    expect(() => parseBankBackup(modern, 128, LEGACY_FORMAT)).toThrow('format does not match device');
    expect(() => buildBankBlob([sample(0)], 128, PCM16_FORMAT)).toThrow('format does not match device');
    expect(() => buildBankBlob([pcm16()], 128)).toThrow('format does not match device');
  });

  it.each([
    [12, 24000, 'Unsupported sample rate'],
    [20, 9, 'Misaligned PCM audio'],
    [32, 1, 'Misaligned PCM offset'],
    [36, 0xffffffff, 'Sample range exceeds bank audio'],
    [32, 0xfffffffe, 'Sample range exceeds bank audio'],
  ])('rejects invalid PCM16 header byte %i', (offset, value, message) => {
    const blob = buildBankBlob([pcm16()], 128, PCM16_FORMAT);
    new DataView(blob.buffer).setUint32(offset, value, true);
    expect(() => parseBankBlob(blob)).toThrow(message);
  });

  it('parses from an unaligned typed-array view', () => {
    const blob = buildBankBlob([pcm16()], 128, PCM16_FORMAT);
    const padded = new Uint8Array(blob.length + 1);
    padded.set(blob, 1);
    expect(parseBankBlob(padded.subarray(1)).samples[0].pcm).toEqual(pcm16().pcm);
  });

  it('accepts empty banks and the maximum record count', () => {
    expect(parseBankBlob(buildBankBlob([], 0, PCM16_FORMAT)).samples).toEqual([]);
    const samples = Array.from({ length: BANK_MAX_SAMPLES }, () => pcm16(new Int16Array([1])));
    expect(parseBankBlob(buildBankBlob(samples, 256, PCM16_FORMAT)).samples).toHaveLength(128);
  });

  it('rejects an empty crop instead of creating an invalid upload', () => {
    expect(() => buildBankBlob([{ ...pcm16(), cropEnd: 0 }], 128, PCM16_FORMAT)).toThrow('Invalid sample metadata');
  });
});

describe('BPM detection', () => {
  it('prefers filename bpm', () => {
    expect(inferBpmFromName('break_bpm170.wav')).toBe(170);
  });

  it('prefers filename beats', () => {
    expect(inferBeatsFromName('amen_beats16_bpm170.wav')).toBe(16);
  });

  it('estimates loop bpm from duration', () => {
    expect(estimateBpmFromFrames(526629)).toBe(175);
  });
});
