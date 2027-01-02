// `relay setup`: a member's key, providers, model and servers from a document of whoever runs the
// relay, through what the page's calls go through. It listens on a socket file in the relay's own
// directory, which no port leads to: only who can start a program as the container's user is heard.
import { chmodSync, mkdirSync, rmSync } from 'node:fs';
import { dirname } from 'node:path';
import type { Box, Problem } from '@web/protocol';
import type { Ssh } from './box/port';
import { useKey } from './calls';
import type { Member } from './member';
import { problemIn, refuse } from './problem';
import { readInput } from './requests';
import type { Listed } from './store/store';

export interface ConsoleParts {
  readonly ssh: Ssh;
  /** Nothing is set up while an update may be taken back, and what was written since with it. */
  readonly isOnTrial: () => boolean;
  /** Who has joined, and who is waited for. */
  listed(): readonly Listed[];
  member(uid: string): Member | undefined;
  /** A row that waits for somebody who has not joined yet. */
  invite(uid: string): Promise<Member>;
  readonly sleep: (millis: number) => Promise<void>;
  readonly log: (line: string, thrown?: unknown) => void;
}

/** What the command prints. */
export interface Said {
  readonly line: string;
  /** Something was refused: the command ends with 1, after all the rest. */
  readonly bad: boolean;
}

type Fields = Readonly<Record<string, unknown>>;

const PARTS = new Set(['key', 'providers', 'model', 'boxes']);
const OPENROUTER = 'https://openrouter.ai/api/v1';
const SSH_PORT = 22;
const WITHIN = 60_000;
const LOOK = 250;
const DOCUMENT_BYTES = 1024 * 1024;
/** Silent while it waits for the servers. */
const IDLE_SECONDS = 120;

const isFields = (value: unknown): value is Fields =>
  typeof value === 'object' && value !== null && !Array.isArray(value);

const entries = (document: Fields, part: string): readonly Fields[] => {
  const value = document[part] ?? [];
  if (Array.isArray(value) && value.every(isFields)) return value;
  throw refuse('invalid', `"${part}" is a list of objects.`);
};

const readDocument = (text: string) => {
  let document: unknown;
  try {
    document = JSON.parse(text);
  } catch {
    // Not what the parser says: it quotes the text, and there are keys in it.
    throw refuse('invalid', 'What came on stdin is no JSON.');
  }
  if (!isFields(document)) throw refuse('invalid', 'The document is one JSON object.');
  const unknown = Object.keys(document).find((name) => !PARTS.has(name));
  if (unknown !== undefined) {
    throw refuse('invalid', `"${unknown}" is none of: ${[...PARTS].join(', ')}.`);
  }
  const { key, model } = document;
  return {
    key,
    model,
    providers: entries(document, 'providers'),
    boxes: entries(document, 'boxes'),
  };
};

const words = ({ message, fix, seen, keyType }: Problem): string => {
  const key = seen && `${keyType} key fingerprint is ${seen}.`;
  return [message, key, fix].filter(Boolean).join(' ');
};

const find = async (parts: ConsoleParts, who: string): Promise<Member> => {
  const wanted = who.replace(/^@/, '').toLowerCase();
  const found = parts
    .listed()
    .filter(({ login, uid }) => uid === wanted || login.toLowerCase() === wanted);
  if (found.length > 1) {
    const uids = found.map(({ uid }) => uid).join(', ');
    throw refuse('invalid', `is the login of ${found.length} members: ${uids}. Name one.`);
  }
  const member = parts.member(found[0]?.uid ?? '');
  if (member !== undefined) return member;
  if (/^gh:[1-9]\d{0,18}$/.test(wanted)) return parts.invite(wanted);
  throw refuse(
    'not_member',
    'is no member here.',
    'Name somebody who has not joined yet as gh:<number>: the id at api.github.com/users/<login>.',
  );
};

/** The server that is meant: without a port the only one there with this user. */
const known = (member: Member, wants: { host: string; user: string; port?: number }) => {
  const same = member.store
    .boxes()
    .filter(({ host, user }) => host === wants.host && user === wants.user);
  const port = wants.port ?? (same.length === 1 ? same[0]?.port : SSH_PORT);
  return same.find((box) => box.port === port);
};

const putBox = (member: Member, given: Fields): Box => {
  const { password, ...input } = readInput('box.add', { user: 'root', port: SSH_PORT, ...given });
  const { port, ...rest } = input;
  const old = known(member, given.port === undefined ? rest : input);
  if (old === undefined) {
    return member.addBox({ ...input, ...(password === undefined ? {} : { password }) });
  }
  const host = member.host(old.id);
  const { name } = input;
  if (name !== undefined && name !== old.name) member.editBox(old.id, { name });
  const { state } = host.box();
  if (state === 'offline' || state === 'refused') {
    host.open(password === undefined ? undefined : { password });
  }
  return host.box();
};

/** What became of a server, `null` while that is not known yet. */
const outcome = (box: Box): Said | null => {
  const say = (text: string, bad: boolean) => ({ line: `${box.name}  ${text}`, bad });
  if (box.state === 'refused') return say(box.why ? words(box.why) : 'refused', true);
  if (box.state !== 'online') return null;
  const failed = box.setup.filter(({ state }) => state === 'failed');
  if (failed.length === 0) return say('online', false);
  const what = failed.map(({ id, detail }) => (detail === undefined ? id : `${id}: ${detail}`));
  return say(`online, but not all is set up: ${what.join('; ')}`, true);
};

/** The time is over. */
const unfinished = (box: Box): Said => {
  if (box.state === 'setup') {
    const step = box.setup.find(({ state }) => state === 'doing')?.id;
    return { line: `${box.name}  is being set up${step ? `, now ${step}` : ''}`, bad: false };
  }
  const why = box.why ? words(box.why) : 'does not answer yet.';
  return { line: `${box.name}  ${why} The relay goes on trying.`, bad: true };
};

export async function* setUp(
  parts: ConsoleParts,
  who: string,
  text: string,
): AsyncGenerator<Said, void> {
  const { ssh, log } = parts;
  /** One thing after the other, and what is refused holds up nothing. */
  const attempt = async (what: string, act: () => Promise<string>): Promise<Said> => {
    try {
      return { line: `${what}  ${await act()}`, bad: false };
    } catch (thrown) {
      const problem = problemIn(thrown);
      if (problem === null) log('the setup of a member failed', thrown);
      return {
        line: `${what}  ${problem ? words(problem) : 'The relay failed at this.'}`,
        bad: true,
      };
    }
  };

  let document: ReturnType<typeof readDocument>;
  let member: Member;
  try {
    document = readDocument(text);
    member = await find(parts, who);
  } catch (thrown) {
    yield await attempt(who, () => Promise.reject(thrown));
    return;
  }
  log(`${member.me.login} is set up from the console`);

  // The relay made it for them, so their servers do not know it yet.
  if (document.key === undefined && member.shownKey.source === 'made') {
    yield { line: `key  ${member.shownKey.publicKey}`, bad: false };
  }
  if (document.key !== undefined) {
    yield await attempt('key', async () => {
      const { privateKey } = readInput('key.set', { privateKey: document.key });
      const pair = await ssh.readKey(privateKey);
      const { fingerprint, source } = member.shownKey;
      if (fingerprint === pair.fingerprint && source === 'brought')
        return `${fingerprint} as before`;
      return `${(await useKey(member, pair)).fingerprint}`;
    });
  }
  for (const given of document.providers) {
    const { kind } = given;
    const input = { name: kind, ...(kind === 'openrouter' ? { url: OPENROUTER } : {}), ...given };
    yield await attempt(String(input.name ?? 'a provider'), async () => {
      const { models } = await member.providers.set(readInput('provider.set', input));
      return models === null ? 'works, without a list of models' : `${models} models`;
    });
  }
  if (document.model !== undefined) {
    yield await attempt('model', async () => {
      const { model } = readInput('defaults.set', { model: document.model });
      member.store.setModel(model);
      return model ?? 'none';
    });
  }

  const waiting = new Set<string>();
  for (const given of document.boxes) {
    const said = await attempt(String(given.name ?? given.host ?? 'a server'), async () => {
      const { id } = putBox(member, given);
      waiting.add(id);
      return '';
    });
    if (said.bad) yield said;
  }
  for (let waited = 0; waiting.size > 0; waited += LOOK) {
    for (const id of waiting) {
      const box = member.boxOf(id);
      const said =
        box === null ? null : (outcome(box) ?? (waited >= WITHIN ? unfinished(box) : null));
      if (box !== null && said === null) continue;
      waiting.delete(id);
      if (said !== null) yield said;
    }
    if (waiting.size > 0) await parts.sleep(LOOK);
  }
}

/** Another program's text, on somebody's terminal. */
const plain = (text: string): string => text.replace(/\p{C}+/gu, ' ').trimEnd();

export interface Console {
  stop(): void;
}

export const openConsole = (path: string, parts: ConsoleParts): Console => {
  mkdirSync(dirname(path), { recursive: true, mode: 0o700 });
  rmSync(path, { force: true }); // of a relay that was killed
  const server = Bun.serve({
    unix: path,
    maxRequestBodySize: DOCUMENT_BYTES,
    idleTimeout: IDLE_SECONDS,
    async fetch(request) {
      if (parts.isOnTrial()) return new Response(null, { status: 503 });
      const said = setUp(
        parts,
        new URL(request.url).searchParams.get('who') ?? '',
        await request.text(),
      );
      const encoder = new TextEncoder();
      const body = new ReadableStream<Uint8Array>({
        async pull(controller) {
          const { done, value } = await said.next();
          if (done === true) return controller.close();
          const line = JSON.stringify({ ...value, line: plain(value.line) });
          // why: a stream's own enqueue, which gives no promise; no job is behind it.
          void controller.enqueue(encoder.encode(`${line}\n`));
        },
        async cancel() {
          await said.return();
        },
      });
      return new Response(body);
    },
    error(thrown) {
      parts.log('a setup from the console failed', thrown);
      return new Response(null, { status: 500 });
    },
  });
  chmodSync(path, 0o600);
  return {
    stop() {
      void server.stop(true);
      rmSync(path, { force: true });
    },
  };
};
