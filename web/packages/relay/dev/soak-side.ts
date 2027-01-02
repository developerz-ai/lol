// The other side of soak.ts: servers without a shell behind them, and pages.
import { type Call, type Input, type Output, readTermFrame, termFrame } from '@web/protocol';
import type { Connection, ServerChannel } from 'ssh2';
import { Server, utils } from 'ssh2';
import { fingerprintOf } from '../src/box/ssh/connect';
import { frontOf } from '../src/box/testing/front';
import { refuse } from '../src/problem';

/** Terminals that were opened, and what was refused how often. */
let terminals = 0;
const refused: Record<string, number> = {};
const pick = <T>(all: readonly T[]): T => all[Math.floor(Math.random() * all.length)] as T;

const say = (channel: ServerChannel, text: string, code?: number): void => {
  channel.write(text);
  if (code === undefined) return;
  channel.exit(code);
  channel.end();
};

/** What the scripts of the relay are answered, each known by a word of its own. */
class Box {
  readonly open = new Set<{ destroy(): void }>();
  private readonly sessions = new Map<string, string>();
  private probe: ServerChannel | null = null;

  private session(id: string): string {
    const state = { state: 'working', changed_at: 1, goal: 'x', eta_s: 60, elapsed_s: 9 };
    const meta = this.sessions.get(id) ?? '{}';
    return `{"t":"session","id":"${id}","queued":false,"live":true,"code":null,"tries":0,"bye":false,"meta":${meta},"state":${JSON.stringify(state)},"said":null}\n`;
  }

  answer(channel: ServerChannel, script: string): void {
    const mark = '\u0002lol\u0002\n';
    const args = [...(script.split('\n', 1)[0] ?? '').matchAll(/'((?:[^']|'\\'')*)'/g)].map(
      ([, arg = '']) => arg.replaceAll("'\\''", "'"),
    );
    if (script.includes('{"t":"ready"}')) {
      this.probe = channel;
      const all = [...this.sessions.keys()].map((id) => this.session(id)).join('');
      say(channel, `${mark}{"t":"home","home":"/home/me"}\n${all}{"t":"ready"}\n`);
      const vitals =
        '{"t":"vitals","cpu":5,"load":[1,1,1],"mem":[1,2],"swap":[0,1],"disk":[1,2],"net":[1,1],"up":99,"top":[]}\n';
      const beat = setInterval(() => channel.write(vitals), 200);
      channel.on('close', () => clearInterval(beat));
    } else if (script.includes('need_tmux')) {
      const [what, id = '', , dir = '', , meta = '{}'] = args;
      if (what === 'new') {
        this.sessions.set(id, `{"dir":"${dir}",${meta.slice(1)}`);
        this.probe?.write(this.session(id));
      } else if (what === 'end' && this.sessions.delete(id)) {
        this.probe?.write(`{"t":"gone","id":"${id}"}\n`);
      }
      say(channel, `${mark}\n${dir}`, 0);
    } else if (script.includes('back=1048576')) {
      say(channel, `${mark}0\n\n`);
      const text = `${JSON.stringify({ at: 1, t: 'text', agent: 'main', delta: 'x'.repeat(2000) })}\n`;
      const more = setInterval(() => channel.write(text.repeat(5)), 50);
      channel.on('close', () => clearInterval(more));
    } else if (script.includes('-C attach-session')) {
      this.terminal(channel, mark);
    } else if (script.includes('/etc/os-release')) {
      say(
        channel,
        `${mark}${['h', 'L', 'x', '2', '1', '1', '1', 'no', 'no', '9.9.9', 'me', ''].join('\0')}`,
        0,
      );
    } else say(channel, mark, 0);
  }

  /** tmux in control mode: a block for each command, and what is typed comes back. */
  private terminal(channel: ServerChannel, mark: string): void {
    let number = 1;
    const block = (text = ''): string => {
      number += 1;
      return `%begin 1 ${number} 1\n${text}%end 1 ${number} 1\n`;
    };
    say(channel, `${mark}${block()}`);
    let rest = '';
    channel.on('data', (bytes: Buffer) => {
      const lines = (rest + bytes.toString()).split('\n');
      rest = lines.pop() ?? '';
      for (const line of lines) {
        for (const command of line.split(' ; ')) {
          const state = command.startsWith('display-message')
            ? '%0 0 0 2 1 0 23 24 1 0 0 0 0 1 0 0 0 0\n'
            : '';
          channel.write(block(state));
          if (command.startsWith('send-keys')) channel.write(`%output %0 ${'y'.repeat(4000)}\n`);
        }
      }
    });
  }
}

const { private: key, public: shown } = utils.generateKeyPairSync('ed25519');
/** All of them show this one. */
const accept = fingerprintOf(Buffer.from(shown.split(' ')[1] ?? '', 'base64'));
const serve = async (
  _: unknown,
  nth: number,
): Promise<{ readonly box: Box; readonly port: number; close(): Promise<void> }> => {
  const box = new Box();
  const server = new Server({ hostKeys: [key] }, (client: Connection) => {
    client.on('authentication', (ctx) => ctx.accept());
    client.on('error', () => undefined);
    client.on('ready', () => {
      client.on('session', (accept) => {
        const session = accept();
        session.on('exec', (yes) => {
          const channel = yes();
          let script = '';
          const read = (bytes: Buffer): void => {
            script += bytes.toString('latin1');
            const end = script.indexOf('\0');
            if (end === -1) return;
            channel.off('data', read);
            channel.resume();
            box.answer(channel, script.slice(0, end));
          };
          channel.on('data', read);
          channel.on('error', () => undefined);
        });
      });
    });
  });
  const inner = (server as unknown as { _srv: import('node:net').Server })._srv;
  inner.on('connection', (socket) => {
    box.open.add(socket);
    socket.on('close', () => box.open.delete(socket));
  });
  await new Promise<void>((resolve) => server.listen(0, '127.0.0.1', () => resolve()));
  const own = { port: (server.address() as { port: number }).port };
  // One in three never hangs up by itself, as a server whose programs stand still.
  const front = nth % 3 === 0 ? await frontOf(own) : null;
  const close = async (): Promise<void> => {
    await front?.[Symbol.asyncDispose]();
    for (const socket of box.open) socket.destroy();
    await new Promise<void>((resolve) => inner.close(() => resolve()));
  };
  return { box, port: front?.sshd.port ?? own.port, close };
};

/** Not `Page`: the soak counts those of the relay, by name. */
class Visitor {
  private asked = 0;
  private readonly answers = new Map<number, (out: unknown) => void>();
  private readonly drawn = new Map<number, number>();

  constructor(readonly socket: WebSocket) {
    socket.binaryType = 'arraybuffer';
    socket.addEventListener('message', ({ data }) => {
      if (typeof data !== 'string') {
        const frame = readTermFrame(new Uint8Array(data as ArrayBuffer));
        if (frame === null) return;
        const bytes = (this.drawn.get(frame.term) ?? 0) + frame.data.length;
        this.drawn.set(frame.term, bytes);
        return;
      }
      const said = JSON.parse(data);
      if (!('re' in said)) return;
      if (!said.ok) refused[said.error.code] = (refused[said.error.code] ?? 0) + 1;
      this.answers.get(said.re)?.(said.ok ? said.out : null);
      this.answers.delete(said.re);
    });
    socket.addEventListener('close', () => {
      for (const answer of this.answers.values()) answer(null);
      this.answers.clear();
    });
  }

  ask<C extends Call>(t: C, input: Input<C>): Promise<Output<C> | null> {
    if (this.socket.readyState !== WebSocket.OPEN) return Promise.resolve(null);
    this.asked += 1;
    const id = this.asked;
    return new Promise((resolve) => {
      this.answers.set(id, (out) => resolve(out as Output<C> | null));
      this.socket.send(JSON.stringify({ id, t, ...input }));
    });
  }

  type(term: number, text: string): void {
    this.socket.send(termFrame(term, new TextEncoder().encode(text)));
  }
}

const connected = new Set<WebSocket>();
const visit = async (relay: number, who: string, over: () => boolean): Promise<void> => {
  const socket = new WebSocket(`ws://127.0.0.1:${relay}/ws`);
  const open = await new Promise((resolve) => {
    socket.addEventListener('open', () => resolve(true));
    socket.addEventListener('close', () => resolve(false));
  });
  if (!open) return;
  if (over()) return socket.close(); // it was on its way when the others were closed
  connected.add(socket);
  socket.addEventListener('close', () => connected.delete(socket));
  const page = new Visitor(socket);
  const world = await page.ask('hello', { protocol: 1, token: who, password: 'lol' });
  const online = world?.boxes.filter(({ state }) => state === 'online') ?? [];
  await page.ask('box.watch', { boxes: online.map(({ id }) => id) });
  for (let i = 0; i < 4 && online.length > 0; i += 1) {
    const box = pick(online).id;
    if (Math.random() < 0.05) await page.ask('box.reconnect', { box });
    const made = await page.ask('session.start', { box, dir: '/w', kind: 'lol', line: 'x' });
    const session = made?.id;
    if (session === undefined) continue;
    await page.ask('session.open', { session });
    const term = await page.ask('term.open', { session, cols: 80, rows: 24 });
    if (term !== null) {
      terminals += 1;
      page.type(term.term, 'ls\r');
      await page.ask('term.seen', { term: term.term, bytes: 1 });
    }
    await Bun.sleep(20);
    if (i % 2 === 0) await page.ask('session.leave', { session });
    if (i % 3 === 0 && term !== null) await page.ask('term.close', { term: term.term });
    if (i !== 3) await page.ask('session.close', { session });
    else void page.ask('session.close', { session });
  }
  // In the middle of what it had open, as a phone goes.
  // Bun's own, which the DOM's type does not know.
  if (Math.random() < 0.5) (socket as unknown as { terminate(): void }).terminate();
  else socket.close();
};

export interface Side {
  /** The pages go, and nobody cuts a connection any more. */
  rest(): void;
  stop(): Promise<void>;
}

/**
 * Three people with these servers between them, each with three pages that come and go. Resolves once
 * they are at work: where nobody gets to a server nothing is left behind either, and that is no proof.
 */
export const startSide = async (relay: number, many: number, workWithin: number): Promise<Side> => {
  const boxes = await Promise.all(Array.from({ length: many }, serve));
  const people = ['gh:1', 'gh:2', 'gh:3'];
  for (const [i, who] of people.entries()) {
    const socket = new WebSocket(`ws://127.0.0.1:${relay}/ws`);
    await new Promise((resolve) => socket.addEventListener('open', resolve));
    const page = new Visitor(socket);
    await page.ask('hello', { protocol: 1, token: who, password: 'lol' });
    for (const [n, { port }] of boxes.entries()) {
      if (n % people.length === i)
        await page
          .ask('box.add', { host: `box-${n}`, port, user: 'me' })
          .then((box) => page.ask('box.reconnect', { box: box?.id ?? '', accept }));
    }
    socket.close();
  }
  let resting = false;
  const visits = people.flatMap((who) =>
    [1, 2, 3].map(async () => {
      while (!resting) {
        await visit(relay, who, () => resting);
        await Bun.sleep(20);
      }
    }),
  );
  // why: a program of its own, no page is behind it
  const cuts = setInterval(() => {
    // One in three is never cut: what stays until the next loss shows there.
    const nth = Math.floor(Math.random() * boxes.length);
    if (nth % 3 === 1) return;
    for (const socket of boxes[nth]?.box.open ?? []) socket.destroy();
  }, 300);
  const rest = (): void => {
    resting = true;
    clearInterval(cuts);
    // Some wait for a server that stands still.
    for (const socket of connected) socket.close();
  };
  const stop = async (): Promise<void> => {
    rest();
    await Promise.all(visits);
    await Promise.all(boxes.map(({ close }) => close()));
  };
  const before = terminals;
  const until = performance.now() + workWithin;
  while (terminals === before) {
    if (performance.now() > until) {
      await stop();
      const why = JSON.stringify(refused);
      throw refuse('no_work', `no terminal was open after ${workWithin} ms: ${why}`);
    }
    await Bun.sleep(50);
  }
  return { rest, stop };
};

if (import.meta.main) {
  const [relay = 0, many = 1, workWithin = 0] = process.argv.slice(2).map(Number);
  const side = await startSide(relay, many, workWithin);
  process.on('message', () => side.rest());
  process.send?.('ready');
}
