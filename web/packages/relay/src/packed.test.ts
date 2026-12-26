// The bytes on the way to a page, as a browser asks for them.
import { expect, test } from 'bun:test';
import { connect } from 'node:net';
import { HUB } from './testing/hub';
import { makeWorld } from './testing/world';

test('what goes to a page is packed with what went before in mind', async () => {
  await using world = await makeWorld();
  const answer = await new Promise<string>((resolve, reject) => {
    const [hostname = '', port = ''] = world.url.split(':');
    const socket = connect(Number(port), hostname, () =>
      socket.write(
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
      ),
    );
    socket.on('error', reject);
    socket.on('data', (bytes) => {
      resolve(String(bytes));
      socket.destroy();
    });
  });
  expect(answer).toContain('permessage-deflate');
  expect(answer).not.toContain('server_no_context_takeover');
});
