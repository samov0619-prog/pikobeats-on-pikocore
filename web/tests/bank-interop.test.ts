import { spawnSync } from 'node:child_process';
import { resolve } from 'node:path';
import { describe, expect, it } from 'vitest';
import { buildBankBlob, LEGACY_FORMAT, PCM16_FORMAT } from '../src/bank';

// CTest checks the C++ implementation alone. With these binaries available,
// also send actual TypeScript-built banks through its PCM reader and mixer.
describe.skipIf(!process.env.PIKO_BANK_TEST_DIR)('web -> firmware bank compatibility', () => {
  it.each([LEGACY_FORMAT, PCM16_FORMAT])('renders every level from bank v$version', (format) => {
    const pcm = format.frameBytes === 2
      ? Int16Array.from({ length: 65536 }, (_, i) => i - 32768)
      : Uint8Array.from({ length: 256 }, (_, i) => i);
    const blob = buildBankBlob([{
      id: 'fixture', name: 'ramp', bpm: 170, beats: 8, peak: 255, pcm,
      sampleRate: format.sampleRate, cropStart: 0, cropEnd: pcm.length,
    }], pcm.byteLength, format);
    const binary = resolve(process.env.PIKO_BANK_TEST_DIR!, `piko_bank_v${format.version}_test`);
    const result = spawnSync(binary, ['--stdin'], { input: blob, encoding: 'utf8' });
    expect(result.error).toBeUndefined();
    expect(result.status, result.stderr).toBe(0);
    expect(result.stdout).toContain(`PASS: bank v${format.version}`);
  });
});
