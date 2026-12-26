// The bytes on the way to a page, as a browser asks for them.
import { afterAll, expect, test } from 'bun:test';
import { connect, type Socket } from 'node:net';
import { constants, createInflateRaw } from 'node:zlib';
import { PROTOCOL } from '@web/protocol';
import { HUB } from './testing/hub';
import { makeWorld, PASSWORD } from './testing/world';

const open: Socket[] = [];
afterAll(() => {
  for (const socket of open) socket.destroy();
});

interface Frame {
  readonly packed: boolean;
  readonly body: Buffer;
}

/** The bytes of a socket, and those of whole frames in them. */
const browser = async (url: string) => {
  const [hostname = '', port = ''] = url.split(':');
  let bytes = Buffer.alloc(0);
  let wake = (): void => undefined;
  const socket = connect(Number(port), hostname);
  open.push(socket);
  socket.on('data', (more: Buffer) => {
    bytes = Buffer.concat([bytes, more]);
    wake();
  });
  const take = async (size: number): Promise<Buffer> => {
    while (bytes.length < size) {
      await new Promise<void>((resolve) => {
        wake = resolve;
      });
    }
    const taken = bytes.subarray(0, size);
    bytes = bytes.subarray(size);
    return taken;
  };
  return {
    socket,
    head: async (): Promise<string> => {
      let head = '';
      while (!head.endsWith('\r\n\r\n')) head += (await take(1)).toString('latin1');
      return head;
    },
    /** Text of less than 64 kB, masked with nothing. */
    send: (frame: object): void => {
      const body = Buffer.from(JSON.stringify(frame));
      const size = Buffer.alloc(2);
      size.writeUInt16BE(body.length);
      socket.write(Buffer.concat([Buffer.from([0x81, 0xfe]), size, Buffer.alloc(4), body]));
    },
    frame: async (): Promise<Frame> => {
      const [first = 0, second = 0] = await take(2);
      let size = second & 0x7f;
      if (size === 126) size = (await take(2)).readUInt16BE();
      else if (size === 127) size = Number((await take(8)).readBigUInt64BE());
      return { packed: (first & 0x40) !== 0, body: await take(size) };
    },
  };
};

test('what goes to a page is packed with what went before in mind', async () => {
  await using world = await makeWorld();
  const page = await browser(world.url);
  page.socket.write(
    [
      'GET /ws HTTP/1.1',
      `Host: ${world.url}`,
      `Origin: ${HUB}`,
      'Upgrade: websocket',
      'Connection: Upgrade',
      'Sec-WebSocket-Version: 13',
      'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==',
      'Sec-WebSocket-Extensions: permessage-deflate; client_max_window_bits',
      '\r\n',
    ].join('\r\n'),
  );
  const head = await page.head();
  expect(head).toContain('permessage-deflate');
  expect(head).not.toContain('server_no_context_takeover');

  // One history for all frames: with a new one for each, the second could not be read.
  const history = createInflateRaw({ finishFlush: constants.Z_SYNC_FLUSH });
  const read = async (): Promise<{ readonly text: string; readonly sent: number }> => {
    const { packed, body } = await page.frame();
    expect(packed).toBe(true);
    const text = await new Promise<string>((resolve, reject) => {
      let out = '';
      history.removeAllListeners('data').on('data', (part) => {
        out += String(part);
      });
      history.once('error', reject);
      history.write(Buffer.concat([body, Buffer.from([0, 0, 0xff, 0xff])]), () => resolve(out));
    });
    return { text, sent: body.length };
  };
  const token = await world.token(1);
  page.send({ id: 1, t: 'hello', protocol: PROTOCOL, token, password: PASSWORD });
  expect(JSON.parse((await read()).text)).toMatchObject({ re: 1, ok: true });
  // The same refusal twice: the second is said with a pointer to the first.
  const refusal = async (id: number) => {
    page.send({ id, t: 'box.dirs', box: 'nobody has a server by this name' });
    return read();
  };
  const [first, second] = [await refusal(2), await refusal(3)];
  expect(JSON.parse(second.text)).toMatchObject({ re: 3, ok: false });
  expect(second.text.length).toBe(first.text.length);
  expect(second.sent * 2).toBeLessThan(first.sent);
});
