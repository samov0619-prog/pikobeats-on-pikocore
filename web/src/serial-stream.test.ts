import { afterEach, describe, expect, it, vi } from 'vitest';
import { PikocoreSerial } from './serial';

const encoder = new TextEncoder();
const stats = 'AUDIO DMA SR_MILLIHZ 22049871 PWM_HZ 47997 BLOCK_FRAMES 32 BLOCK_US 1451 BLOCKS 95990 UNDERRUNS 0 MAX_RENDER_US 37 MIN_REMAINING_US 1269 PAUSES 0 LATENCY_FRAMES 64 MAX_IRQ_US 2 MAX_SERVICE_DELAY_US 182 INPUT_DROPPED 0 LATE_EVENTS 0 MAX_LATE_US 0 OUTPUT_DROPPED 0 MAX_OUTPUT_LATE_US 0';

// Exercise the real readLoop and command methods with Web Streams. Each later
// fragment arrives in another event-loop task, just like Web Serial USB reads.
function mockPort(reply: (
  command: string, send: (text: string, splitAt?: number) => void, receiver: ReadableStreamDefaultController<Uint8Array>,
) => void, productId = 0x4001) {
  let receiver: ReadableStreamDefaultController<Uint8Array>;
  const timers = new Set<ReturnType<typeof setTimeout>>();
  const commands: string[] = [];
  const send = (text: string, splitAt = text.length) => {
    receiver.enqueue(encoder.encode(text.slice(0, splitAt)));
    if (splitAt < text.length) {
      const timer = setTimeout(() => {
        timers.delete(timer);
        receiver.enqueue(encoder.encode(text.slice(splitAt)));
      }, 1);
      timers.add(timer);
    }
  };
  const port = {
    readable: new ReadableStream<Uint8Array>({
      start(controller) { receiver = controller; },
      cancel() {
        for (const timer of timers) clearTimeout(timer);
        timers.clear();
      },
    }),
    writable: new WritableStream<Uint8Array>({
      write(bytes) {
        const command = new TextDecoder().decode(bytes);
        commands.push(command);
        reply(command, send, receiver);
      },
    }),
    open: vi.fn(async () => {}),
    close: vi.fn(async () => {}),
    setSignals: vi.fn(async () => {}),
    getInfo: () => ({ usbVendorId: 0x2e8a, usbProductId: productId }),
  };
  const serial: Serial = {
    async requestPort(options) {
      if (!options?.filters?.some(f => f.usbVendorId === 0x2e8a && f.usbProductId === productId))
        throw new Error('Board excluded by USB filter');
      return port;
    },
    getPorts: async () => [],
  };
  vi.stubGlobal('navigator', { serial });
  vi.stubGlobal('window', globalThis);
  return commands;
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe('fragmented Web Serial replies', () => {
  it.each([0x4001, 0x4009])('allows connect and boot reset for PID %i', async productId => {
    mockPort(() => {}, productId);
    const serial = new PikocoreSerial();
    await serial.connect();
    await serial.disconnect();
    await serial.resetToBootloader();
  });

  it('reads repeated stats when the next reply is split across USB packets', async () => {
    let responses = 0;
    const commands = mockPort((command, send) => {
      if (command === 'X') send('SYNC\n');
      if (command === 'D') send(`${stats}\n`, responses++ === 0 ? stats.length + 1 : 64);
    });
    const serial = new PikocoreSerial();
    try {
      await serial.connect();
      expect(await serial.audioStats()).toBe(stats);
      expect(await serial.audioStats()).toBe(stats);
      expect(await serial.audioStats()).toBe(stats);
      expect(commands.filter((command) => command === 'D')).toHaveLength(3);
    } finally {
      await serial.disconnect();
    }
  }, 15000);

  it('accepts a SYNC marker split across separate reads', async () => {
    const commands = mockPort((command, send) => {
      if (command === 'X') send('SYNC\n', 2);
      if (command === 'D') send(`${stats}\n`);
    });
    const serial = new PikocoreSerial();
    try {
      await serial.connect();
      expect(await serial.audioStats()).toBe(stats);
      expect(commands.filter((command) => command === 'X')).toHaveLength(1);
    } finally {
      await serial.disconnect();
    }
  }, 15000);

  it('reads a fragmented bank terminator after the binary payload', async () => {
    mockPort((command, send) => {
      if (command === 'X') send('SYNC\n');
      if (command === 'R') send('\x03\0\0\0abcDONE\n', 9);
    });
    const serial = new PikocoreSerial();
    try {
      await serial.connect();
      expect(await serial.readBank()).toEqual(new Uint8Array([97, 98, 99]));
    } finally {
      await serial.disconnect();
    }
  }, 10000);

  it.each(['header', 'payload', 'terminator'])('ends an interrupted bank read during the %s and reconnects', async stage => {
    mockPort((command, send, receiver) => {
      if (command === 'X') send('SYNC\n');
      if (command !== 'R') return;
      send(stage === 'header' ? '\x03\0' : stage === 'payload' ? '\x03\0\0\0a' : '\x03\0\0\0abcDO');
      setTimeout(() => receiver.close(), 5);
    });
    const serial = new PikocoreSerial();
    serial.onConnectionLost = vi.fn();
    await serial.connect();
    await expect(serial.readBank()).rejects.toThrow('Serial connection closed');
    expect(serial.connected()).toBe(false);
    expect(serial.onConnectionLost).toHaveBeenCalledOnce();
    mockPort((command, send) => {
      if (command === 'X') send('SYNC\n');
      if (command === 'R') send('\x03\0\0\0xyzDONE\n');
    });
    await serial.connect();
    expect(await serial.readBank()).toEqual(encoder.encode('xyz'));
    await serial.disconnect();
    expect(serial.onConnectionLost).toHaveBeenCalledOnce();
  }, 3000);

  it('fails promptly on stream error instead of waiting for the final upload acknowledgement', async () => {
    const commands = mockPort((command, send, receiver) => {
      if (command === 'X') send('SYNC\n');
      if (command === 'W') send('OK\n');
      if (command === 'sample') setTimeout(() => receiver.error(new Error('USB unplugged')), 10);
    });
    const serial = new PikocoreSerial();
    await serial.connect();
    await expect(serial.writeBank(encoder.encode('sample'))).rejects.toThrow('USB unplugged');
    expect(serial.connected()).toBe(false);
    expect(commands.filter(c => c === 'W')).toHaveLength(1);
    await serial.disconnect();
  }, 2500);

  it('reports an idle disconnect and ignores intentional port closes', async () => {
    let unplug!: () => void;
    mockPort((command, send, receiver) => {
      if (command === 'X') send('SYNC\n');
      if (command === 'D') {
        send(`${stats}\n`);
        unplug = () => receiver.close();
      }
    });
    const serial = new PikocoreSerial();
    const lost = new Promise<Error>(resolve => { serial.onConnectionLost = resolve; });
    await serial.connect();
    await serial.audioStats();
    unplug();
    expect((await lost).message).toContain('closed');
    expect(serial.connected()).toBe(false);
    await serial.disconnect();
  }, 2500);
});
