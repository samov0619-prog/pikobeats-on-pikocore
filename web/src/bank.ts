export const BANK_MAGIC = 0x4f4b4950;
export const BANK_VERSION = 2;
export const BANK_HEADER_SIZE = 12288;
export const BANK_SAMPLE_RATE = 24000;
export const BANK_MAX_SAMPLES = 128;
const BANK_FIXED_HEADER_SIZE = 32;
export const BANK_SAMPLE_RECORD_SIZE = 64;
export const BANK_SAMPLE_NAME_BYTES = 48;

export interface BankFormat {
  version: number;
  sampleRate: number;
  frameBytes: number;
}

export const LEGACY_FORMAT: BankFormat = { version: BANK_VERSION, sampleRate: BANK_SAMPLE_RATE, frameBytes: 1 };
export const PCM16_FORMAT: BankFormat = { version: 3, sampleRate: 22050, frameBytes: 2 };

export function bankFormat(version: number | undefined): BankFormat {
  if (version === LEGACY_FORMAT.version) return LEGACY_FORMAT;
  if (version === PCM16_FORMAT.version) return PCM16_FORMAT;
  throw new Error('Unsupported pikocore bank');
}

export type Pcm = Uint8Array | Int16Array;

export interface BankSample {
  id: string;
  name: string;
  bpm: number;
  beats: number;
  peak: number;
  pcm: Pcm;
  sampleRate: number;
  cropStart: number;
  cropEnd: number;
}

export interface ParsedBank {
  samples: BankSample[];
  audioBytes: number;
  format: BankFormat;
}

export function signedByteToFloat(byte: number): number {
  return byte - 128;
}

export function usedAudioBytes(samples: BankSample[]): number {
  return samples.reduce((sum, sample) => sum + croppedPcm(sample).byteLength, 0);
}

export function croppedPcm(sample: BankSample): Pcm {
  const start = Math.max(0, Math.min(sample.pcm.length, sample.cropStart));
  const end = Math.max(start, Math.min(sample.pcm.length, sample.cropEnd));
  return sample.pcm.slice(start, end);
}

export function pcmToFloat(pcm: Pcm, frame: number): number {
  return pcm instanceof Int16Array ? pcm[frame] / 32768 : signedByteToFloat(pcm[frame]) / 128;
}

export function requireBankFormat(actual: BankFormat, expected: BankFormat): void {
  if (actual.version !== expected.version || actual.sampleRate !== expected.sampleRate || actual.frameBytes !== expected.frameBytes) {
    throw new Error('Bank format does not match device; re-import original audio for this firmware');
  }
}

function writeName(target: Uint8Array, offset: number, name: string): void {
  const encoded = new TextEncoder().encode(name);
  const len = Math.min(encoded.length, BANK_SAMPLE_NAME_BYTES - 1);
  target.fill(0, offset, offset + BANK_SAMPLE_NAME_BYTES);
  target.set(encoded.slice(0, len), offset);
}

function readName(source: Uint8Array, offset: number): string {
  let end = offset;
  const max = offset + BANK_SAMPLE_NAME_BYTES;
  while (end < max && source[end] !== 0 && source[end] !== 0xff) end++;
  return new TextDecoder().decode(source.slice(offset, end));
}

export function buildBankBlob(samples: BankSample[], capacityBytes: number, format = LEGACY_FORMAT): Uint8Array {
  requireBankFormat(format, bankFormat(format.version));
  if (!Number.isInteger(capacityBytes) || capacityBytes < 0 || capacityBytes > 0xffffffff) {
    throw new Error('Invalid bank capacity');
  }
  if (samples.length > BANK_MAX_SAMPLES) {
    throw new Error(`pikocore supports up to ${BANK_MAX_SAMPLES} samples`);
  }
  const audio = samples.map((sample) => {
    const pcm = croppedPcm(sample);
    if (sample.sampleRate !== format.sampleRate || pcm.BYTES_PER_ELEMENT !== format.frameBytes) {
      throw new Error('Sample format does not match device; re-import original audio for this firmware');
    }
    if (pcm.length === 0 || !Number.isFinite(sample.bpm) || !Number.isFinite(sample.beats)) {
      throw new Error('Invalid sample metadata');
    }
    return pcm;
  });
  const audioBytes = audio.reduce((sum, pcm) => sum + pcm.byteLength, 0);
  if (audioBytes > capacityBytes) {
    throw new Error('Audio bank exceeds device capacity');
  }

  const blob = new Uint8Array(BANK_HEADER_SIZE + audioBytes);
  blob.fill(0xff);
  const view = new DataView(blob.buffer);
  view.setUint32(0, BANK_MAGIC, true);
  view.setUint32(4, format.version, true);
  view.setUint32(8, BANK_HEADER_SIZE, true);
  view.setUint32(12, format.sampleRate, true);
  view.setUint32(16, samples.length, true);
  view.setUint32(20, audioBytes, true);
  view.setUint32(24, capacityBytes, true);
  view.setUint32(28, 0, true);

  let audioOffset = 0;
  samples.forEach((sample, index) => {
    const pcm = audio[index];
    const recordOffset = 32 + index * BANK_SAMPLE_RECORD_SIZE;
    view.setUint32(recordOffset, audioOffset, true);
    view.setUint32(recordOffset + 4, pcm.length, true);
    view.setUint16(recordOffset + 8, Math.max(1, Math.min(65535, Math.round(sample.bpm))), true);
    view.setUint16(recordOffset + 10, Math.max(1, Math.min(65535, Math.round(sample.beats))), true);
    view.setUint8(recordOffset + 12, sample.peak);
    view.setUint8(recordOffset + 13, 0);
    writeName(blob, recordOffset + 14, sample.name);
    if (pcm instanceof Int16Array) {
      // The bank is little-endian regardless of the browser host's byte order.
      for (let i = 0; i < pcm.length; i++) view.setInt16(BANK_HEADER_SIZE + audioOffset + i * 2, pcm[i], true);
    } else {
      blob.set(pcm, BANK_HEADER_SIZE + audioOffset);
    }
    audioOffset += pcm.byteLength;
  });

  return blob;
}

export function parseBankBlob(blob: Uint8Array): ParsedBank {
  if (blob.length < BANK_FIXED_HEADER_SIZE) throw new Error('Bank blob is too small');
  const view = new DataView(blob.buffer, blob.byteOffset, blob.byteLength);
  const magic = view.getUint32(0, true);
  const version = view.getUint32(4, true);
  const headerSize = view.getUint32(8, true);
  const sampleRate = view.getUint32(12, true);
  const sampleCount = view.getUint32(16, true);
  const audioBytes = view.getUint32(20, true);
  const capacityBytes = view.getUint32(24, true);

  if (magic !== BANK_MAGIC || headerSize !== BANK_HEADER_SIZE) {
    throw new Error('Unsupported pikocore bank');
  }
  const format = bankFormat(version);
  if (blob.length < BANK_HEADER_SIZE) throw new Error('Bank blob is too small');
  if (sampleRate !== format.sampleRate) throw new Error('Unsupported sample rate');
  if (sampleCount > BANK_MAX_SAMPLES) throw new Error('Too many samples in bank');
  if (audioBytes > capacityBytes) throw new Error('Bank audio exceeds declared capacity');
  if (BANK_HEADER_SIZE + audioBytes > blob.length) throw new Error('Bank audio is truncated');
  if (audioBytes % format.frameBytes !== 0) throw new Error('Misaligned PCM audio');

  const samples: BankSample[] = [];
  for (let index = 0; index < sampleCount; index++) {
    const recordOffset = 32 + index * BANK_SAMPLE_RECORD_SIZE;
    const offset = view.getUint32(recordOffset, true);
    const frameCount = view.getUint32(recordOffset + 4, true);
    const bpm = view.getUint16(recordOffset + 8, true);
    const beats = view.getUint16(recordOffset + 10, true);
    const peak = view.getUint8(recordOffset + 12);
    const name = readName(blob, recordOffset + 14) || `Sample ${index + 1}`;
    if (frameCount === 0 || bpm === 0 || beats === 0) throw new Error('Invalid sample metadata');
    if (offset % format.frameBytes !== 0) throw new Error('Misaligned PCM offset');
    if (offset > audioBytes || frameCount > Math.floor((audioBytes - offset) / format.frameBytes)) {
      throw new Error('Sample range exceeds bank audio');
    }
    let pcm: Pcm;
    if (format.frameBytes === 2) {
      pcm = new Int16Array(frameCount);
      for (let i = 0; i < frameCount; i++) pcm[i] = view.getInt16(BANK_HEADER_SIZE + offset + i * 2, true);
    } else {
      pcm = blob.slice(BANK_HEADER_SIZE + offset, BANK_HEADER_SIZE + offset + frameCount);
    }
    samples.push({
      id: crypto.randomUUID(),
      name,
      bpm,
      beats,
      peak,
      pcm,
      sampleRate,
      cropStart: 0,
      cropEnd: pcm.length,
    });
  }

  return { samples, audioBytes, format };
}

// Keep the original header and PCM, not a reconstruction through the audio
// importer (which normalizes and quantizes files). Editing the list must not
// change the snapshot of the bank last read from the device.
export function snapshotBankBlob(blob: Uint8Array): { bytes: Uint8Array; bank: ParsedBank } {
  const bank = parseBankBlob(blob);
  return { bytes: blob.slice(), bank };
}

export function parseBankBackup(blob: Uint8Array, capacityBytes: number, format?: BankFormat): ParsedBank {
  const bank = parseBankBlob(blob);
  if (format) requireBankFormat(bank.format, format);
  if (bank.audioBytes > capacityBytes) throw new Error('Backup exceeds device capacity');
  return bank;
}
