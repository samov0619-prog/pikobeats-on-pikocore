import { afterEach, describe, expect, it, vi } from 'vitest';
import { decodeAndEncodeFile, encodePcm, estimateLoopFromFrames, makePreviewBuffer } from './audio';
import { buildBankBlob, croppedPcm, LEGACY_FORMAT, parseBankBlob, PCM16_FORMAT } from './bank';

afterEach(() => vi.unstubAllGlobals());

describe('PCM16 audio import', () => {
  it('keeps quiet levels, signs and full-scale endpoints without normalization', () => {
    const data = new Float32Array([-1, -0.5, -1 / 32768, 0, 1 / 32768, 0.25, 1]);
    expect(encodePcm(data, PCM16_FORMAT).pcm).toEqual(new Int16Array([-32768, -16384, -1, 0, 1, 8192, 32767]));
    expect(encodePcm(new Float32Array([0.001]), PCM16_FORMAT).pcm[0]).toBe(33);
  });

  it('retains the relative level of different samples', () => {
    const quiet = encodePcm(new Float32Array([0.125]), PCM16_FORMAT).pcm[0];
    const loud = encodePcm(new Float32Array([0.5]), PCM16_FORMAT).pcm[0];
    expect(loud).toBe(quiet * 4);
  });

  it('preserves all 16-bit levels through float encoding', () => {
    const pcm = Int16Array.from({ length: 65536 }, (_, i) => i - 32768);
    const data = Float32Array.from(pcm, (value) => value / 32768);
    expect(encodePcm(data, PCM16_FORMAT).pcm).toEqual(pcm);
  });

  it('quantizes 24-bit precision directly to 16 bits, not via PCM8', () => {
    const data = Float32Array.from([256, -256, 8388607, -8388608, 12800], (value) => value / 8388608);
    expect(encodePcm(data, PCM16_FORMAT).pcm).toEqual(new Int16Array([1, -1, 32767, -32768, 50]));
  });

  it('clips overload safely and maps non-finite data to silence', () => {
    expect(encodePcm(new Float32Array([-2, 2, NaN, Infinity]), PCM16_FORMAT).pcm).toEqual(
      new Int16Array([-32768, 32767, 0, 0]),
    );
    expect(encodePcm(new Float32Array(16), PCM16_FORMAT).peak).toBe(0);
  });

  it('keeps legacy normalized PCM8 import behavior', () => {
    expect(encodePcm(new Float32Array([0.001, -0.001, 0]), LEGACY_FORMAT).pcm).toEqual(
      new Uint8Array([241, 15, 128]),
    );
  });

  it('uses the bank rate for duration-based BPM inference', () => {
    expect(estimateLoopFromFrames(22050 * 8, 22050)).toEqual(estimateLoopFromFrames(24000 * 8, 24000));
  });

  it('routes decoded floating-point channels through PCM16, crop, bank and preview', async () => {
    // This verifies our routing, not the browser decoder/resampler itself.
    const left = new Float32Array([-0.5, 1 / 32768, 0.25, 0]);
    const right = left.slice();
    const decode = vi.fn().mockResolvedValue({
      length: left.length,
      numberOfChannels: 2,
      getChannelData: (channel: number) => channel === 0 ? left : right,
    });
    const construct = vi.fn();
    vi.stubGlobal('OfflineAudioContext', class {
      constructor(...args: unknown[]) { construct(...args); }
      decodeAudioData = decode;
    });
    const file = { name: 'quiet_beats8_bpm170.flac', arrayBuffer: async () => new ArrayBuffer(8) } as File;
    const sample = await decodeAndEncodeFile(file, PCM16_FORMAT);
    expect(construct).toHaveBeenCalledWith(1, 1, 22050);
    expect(decode).toHaveBeenCalledOnce();
    expect(sample.pcm).toEqual(new Int16Array([-16384, 1, 8192, 0]));
    expect(sample.bpm).toBe(170);
    expect(sample.beats).toBe(8);
    const blob = buildBankBlob([{ ...sample, cropStart: 1, cropEnd: 3 }], 4, PCM16_FORMAT);
    const reread = parseBankBlob(blob).samples[0];
    const previewData = new Float32Array(2);
    const createBuffer = vi.fn().mockReturnValue({ getChannelData: () => previewData });
    makePreviewBuffer({ createBuffer } as unknown as AudioContext, croppedPcm(reread), reread.sampleRate);
    expect(createBuffer).toHaveBeenCalledWith(1, 2, 22050);
    expect(previewData).toEqual(new Float32Array([1 / 32768, 0.25]));
  });

  it('previews legacy PCM8 with its original midpoint and rate', () => {
    const data = new Float32Array(3);
    const createBuffer = vi.fn().mockReturnValue({ getChannelData: () => data });
    makePreviewBuffer({ createBuffer } as unknown as AudioContext, new Uint8Array([0, 128, 255]), 24000);
    expect(createBuffer).toHaveBeenCalledWith(1, 3, 24000);
    expect(data).toEqual(new Float32Array([-1, 0, 127 / 128]));
  });
});
