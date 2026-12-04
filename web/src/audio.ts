import { BANK_SAMPLE_RATE, BankFormat, BankSample, LEGACY_FORMAT, Pcm, pcmToFloat } from './bank';

const LOOP_BEAT_COUNTS = [4, 8, 16, 32, 48, 64, 72, 96];
const BPM_MIN = 100;
const BPM_MAX = 200;
const TARGET_PEAK = Math.pow(10, -1 / 20);

export function inferBpmFromName(name: string): number | null {
  const match = /bpm[_-]?(\d+(?:\.\d+)?)/i.exec(name);
  if (!match) return null;
  const bpm = Math.round(Number(match[1]));
  return bpm > 0 ? bpm : null;
}

export function inferBeatsFromName(name: string): number | null {
  const match = /beats[_-]?(\d+)/i.exec(name);
  if (!match) return null;
  const beats = Math.round(Number(match[1]));
  return beats > 0 ? beats : null;
}

export function estimateLoopFromFrames(frameCount: number, sampleRate = BANK_SAMPLE_RATE): { bpm: number; beats: number } {
  const seconds = frameCount / sampleRate;
  let best: { rangeError: number; integerError: number; beats: number; bpm: number } | null = null;
  for (const beats of LOOP_BEAT_COUNTS) {
    const exact = (beats * 60) / seconds;
    const clamped = Math.min(Math.max(exact, BPM_MIN), BPM_MAX);
    const rounded = Math.round(clamped);
    const candidate = {
      rangeError: Math.abs(exact - clamped),
      integerError: Math.abs(clamped - rounded),
      beats,
      bpm: rounded,
    };
    if (
      !best ||
      candidate.rangeError < best.rangeError ||
      (candidate.rangeError === best.rangeError && candidate.integerError < best.integerError) ||
      (candidate.rangeError === best.rangeError &&
        candidate.integerError === best.integerError &&
        candidate.beats > best.beats)
    ) {
      best = candidate;
    }
  }
  return best ? { bpm: best.bpm, beats: best.beats } : { bpm: 120, beats: 8 };
}

export function estimateBpmFromFrames(frameCount: number): number {
  return estimateLoopFromFrames(frameCount).bpm;
}

// Legacy imports retain their previous normalization. PCM16 keeps source
// levels: only out-of-range values clip, with no per-file peak adjustment.
export function encodePcm(data: Float32Array, format: BankFormat): { pcm: Pcm; peak: number } {
  if (format.frameBytes === 2) {
    const pcm = new Int16Array(data.length);
    let peak = 0;
    for (let i = 0; i < data.length; i++) {
      const value = Number.isFinite(data[i]) ? data[i] : 0;
      pcm[i] = Math.max(-32768, Math.min(32767, Math.round(value * 32768)));
      // Peak stays an informational 8-bit field; audio never passes through it.
      peak = Math.max(peak, Math.min(255, Math.ceil(Math.abs(pcm[i]) / 128)));
    }
    return { pcm, peak };
  }
  let peakFloat = 0;
  for (const value of data) peakFloat = Math.max(peakFloat, Math.abs(value));
  const gain = peakFloat > 0 ? TARGET_PEAK / peakFloat : 1;
  const pcm = new Uint8Array(data.length);
  let peak = 0;
  for (let i = 0; i < data.length; i++) {
    const quantized = Math.max(-128, Math.min(127, Math.round(data[i] * gain * 127)));
    peak = Math.max(peak, Math.abs(quantized));
    pcm[i] = Math.max(0, Math.min(255, quantized + 128));
  }
  return { pcm, peak };
}

export async function decodeAndEncodeFile(file: File, format = LEGACY_FORMAT): Promise<BankSample> {
  if (format.frameBytes === 2) {
    // decodeAudioData resamples to the context rate using the browser's audio
    // resampler. Avoid decoding through the output device rate first, a second
    // resample, and the old 20 kHz biquad above the new bank's Nyquist limit.
    const context = new OfflineAudioContext(1, 1, format.sampleRate);
    const buffer = await context.decodeAudioData(await file.arrayBuffer());
    const mono = new Float32Array(buffer.length);
    for (let channel = 0; channel < buffer.numberOfChannels; channel++) {
      const data = buffer.getChannelData(channel);
      for (let i = 0; i < data.length; i++) mono[i] += data[i] / buffer.numberOfChannels;
    }
    return makeSample(file.name, mono, format);
  }

  const context = new AudioContext();
  let buffer: AudioBuffer;
  try {
    buffer = await context.decodeAudioData(await file.arrayBuffer());
  } finally {
    await context.close();
  }

  const mono = new Float32Array(buffer.length);
  for (let channel = 0; channel < buffer.numberOfChannels; channel++) {
    const data = buffer.getChannelData(channel);
    for (let i = 0; i < data.length; i++) mono[i] += data[i] / buffer.numberOfChannels;
  }

  const monoBuffer = new AudioBuffer({
    length: mono.length,
    numberOfChannels: 1,
    sampleRate: buffer.sampleRate,
  });
  monoBuffer.copyToChannel(mono, 0);

  const outLength = Math.max(1, Math.floor((mono.length / buffer.sampleRate) * BANK_SAMPLE_RATE));
  const offline = new OfflineAudioContext(1, outLength, BANK_SAMPLE_RATE);
  const source = offline.createBufferSource();
  const lowpass = offline.createBiquadFilter();
  lowpass.type = 'lowpass';
  lowpass.frequency.value = 20000;
  lowpass.Q.value = 0.707;
  source.buffer = monoBuffer;
  source.connect(lowpass).connect(offline.destination);
  source.start();
  const rendered = await offline.startRendering();
  const data = rendered.getChannelData(0);

  return makeSample(file.name, data, format);
}

function makeSample(filename: string, data: Float32Array, format: BankFormat): BankSample {
  const { pcm, peak } = encodePcm(data, format);
  const estimated = estimateLoopFromFrames(pcm.length, format.sampleRate);
  const bpm = inferBpmFromName(filename) ?? estimated.bpm;
  const beats = inferBeatsFromName(filename) ?? estimated.beats;
  return {
    id: crypto.randomUUID(),
    name: filename.replace(/\.[^.]+$/, ''),
    bpm,
    beats,
    peak,
    pcm,
    sampleRate: format.sampleRate,
    cropStart: 0,
    cropEnd: pcm.length,
  };
}

export function makePreviewBuffer(context: AudioContext, pcm: Pcm, sampleRate: number): AudioBuffer {
  const buffer = context.createBuffer(1, pcm.length, sampleRate);
  const channel = buffer.getChannelData(0);
  for (let i = 0; i < pcm.length; i++) {
    channel[i] = pcmToFloat(pcm, i);
  }
  return buffer;
}
