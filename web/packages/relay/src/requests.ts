// What a page may send, checked before anything looks at it. Unknown keys are dropped.
import { t } from '@ultimat3/schema';
import {
  type Call,
  type Input,
  MAX_FILE_BYTES,
  MAX_LOOK_BYTES,
  MAX_PART_BYTES,
  MOST_FIND_DIRS,
  MOST_FIND_PATHS,
} from '@web/protocol';
import { refuse } from './problem';

const id = t.string.min(1).max(200);
const text = t.string.max(256 * 1024);
/** No leading dash and no space: it ends up in a command line one day. */
const host = t.string.max(253).pattern(/^[A-Za-z0-9_:][A-Za-z0-9._:-]*$/);
const user = t.string.max(64).pattern(/^[A-Za-z0-9_][A-Za-z0-9_.-]*\$?$/);
const name = t.string.min(1).max(80);
const cells = t.number.int().min(1).max(1000);
const none = t.object({});
const path = t.string.min(1).max(4096);
/** Of a text, as `files.read` gives it. */
const stamp = t.string.pattern(/^[0-9a-f]{64}$/);
/** When a file was last written, as `files.changed` gives it. */
const time = t.number.int().min(0).max(Number.MAX_SAFE_INTEGER);
/** A line of a text, or its end. */
const line = t.number.int().min(1).max(Number.MAX_SAFE_INTEGER);
const near = t.union(line, t.enum(['end']));
/** A place in a file. */
const byte = t.number.int().min(0).max(MAX_LOOK_BYTES);
const seen = t.object({ line, from: byte, to: byte, stamp });
const ofBox = t.object({ box: id });
const ofSession = t.object({ session: id });

interface Reads<T> {
  safeParse(
    value: unknown,
  ): { readonly value: T; readonly issues?: undefined } | { readonly issues: readonly Issue[] };
}
interface Issue {
  readonly message: string;
  readonly path?: readonly (PropertyKey | { readonly key: PropertyKey })[] | undefined;
}

const SHAPES: { readonly [C in Call]: unknown } = {
  hello: t.object({
    protocol: t.number.int(),
    token: t.string.min(1).max(8192),
    password: t.string.max(1024).optional(),
    notify: t.string.max(8192).optional(),
  }),
  renew: t.object({ token: t.string.min(1).max(8192) }),
  leave: none,
  'box.add': t.object({
    host,
    port: t.number.int().min(1).max(65535),
    user,
    name: name.optional(),
    password: t.string.max(1024).optional(),
  }),
  'box.edit': t.object({
    box: id,
    name: name.optional(),
    limit: t.number.int().min(1).max(20).optional(),
    order: t.number.int().min(0).max(1000).optional(),
  }),
  'box.remove': ofBox,
  'box.setup': ofBox,
  'box.reconnect': t.object({
    box: id,
    password: t.string.max(1024).optional(),
    accept: t.string
      .max(200)
      .pattern(/^SHA256:[A-Za-z0-9+/]+=*$/)
      .optional(),
  }),
  'box.watch': t.object({ boxes: t.array(id, { max: 200 }) }),
  'box.history': ofBox,
  'box.dirs': ofBox,
  'box.clone': t.object({
    box: id,
    repo: t.string.max(200).pattern(/^[A-Za-z0-9_][A-Za-z0-9_.-]*\/[A-Za-z0-9_.][A-Za-z0-9_.-]*$/),
  }),
  'files.list': t.object({ box: id, dir: path }),
  'files.changed': t.object({ box: id, dir: path }),
  'files.find': t.object({
    box: id,
    dirs: t.array(path, { max: MOST_FIND_DIRS }),
    paths: t.array(path, { max: MOST_FIND_PATHS }),
  }),
  'files.names': t.object({ box: id, dir: path }),
  'files.read': t.object({ box: id, path, near: near.optional(), seen: seen.optional() }),
  'files.bytes': t.object({
    box: id,
    path,
    at: t.number.int().min(0).max(MAX_LOOK_BYTES),
    length: t.number.int().min(0).max(MAX_PART_BYTES),
    stamp: t.string
      .max(100)
      .pattern(/^[\d.-]+$/)
      .optional(),
  }),
  'files.write': t.object({
    box: id,
    path,
    text: t.string.max(MAX_FILE_BYTES),
    stamp,
  }),
  'files.before': t.object({ box: id, path }),
  'files.make': t.object({ box: id, path, kind: t.enum(['file', 'dir']) }),
  'files.move': t.object({ box: id, from: path, to: path }),
  'files.delete': t.object({ box: id, path, kind: t.enum(['file', 'dir']), seen: time.optional() }),
  'files.restore': t.object({
    box: id,
    path,
    seen: t.union(stamp, time).nullable(),
    isStagedToo: t.boolean.optional(),
  }),
  'files.search': t.object({
    box: id,
    dir: path,
    text: t.string.max(1000).pattern(/^[^\n\r\0]+$/),
    isCase: t.boolean.optional(),
    isWord: t.boolean.optional(),
    isPattern: t.boolean.optional(),
  }),
  'repo.pr': t.object({ box: id, dir: path, branch: t.string.min(1).max(1000) }),
  'box.reclaim': ofBox,
  'box.clean': t.object({ box: id, ids: t.array(id, { max: 50 }) }),
  'box.github': ofBox,
  'session.start': t.object({
    box: id,
    dir: t.string.min(1).max(4096),
    like: id.optional(),
    kind: t.enum(['lol', 'shell']),
    line: text.optional(),
    model: t.string.min(1).max(200).optional(),
    beside: id.optional(),
  }),
  'session.open': t.object({ session: id, from: t.number.int().min(0).optional() }),
  'session.leave': ofSession,
  'session.earlier': t.object({ session: id, before: t.number.int().min(0) }),
  'session.say': t.object({ session: id, text: text.min(1) }),
  'session.esc': ofSession,
  'session.answer': t.object({
    session: id,
    picks: t.array(t.number.int().min(0).max(100), { min: 1, max: 20 }),
  }),
  'session.reset': ofSession,
  'session.resume': ofSession,
  'session.seen': ofSession,
  'session.look': t.object({ sessions: t.array(id, { max: 200 }) }),
  'session.close': t.object({ session: id, startedAt: t.number.int().min(0).optional() }),
  'term.open': t.object({ session: id, cols: cells, rows: cells }),
  'term.size': t.object({ term: t.number.int().min(1), cols: cells, rows: cells }),
  'term.seen': t.object({
    term: t.number.int().min(1),
    bytes: t.number.int().min(0).max(Number.MAX_SAFE_INTEGER),
  }),
  'term.close': t.object({ term: t.number.int().min(1) }),
  'provider.set': t.object({
    name: t.string.max(80),
    url: t.string.min(1).max(2048),
    key: t.string.max(4096).optional(),
    sort: t.enum(['price', 'throughput', 'latency', 'balanced']).optional(),
  }),
  'provider.remove': t.object({ name: t.string.max(80) }),
  'provider.connect': t.object({
    url: t.string.min(1).max(2048),
    name: t.string.max(80).optional(),
  }),
  'provider.models': none,
  'defaults.set': t.object({ model: t.string.min(1).max(200).nullable() }),
  'key.set': t.object({
    privateKey: t.string.min(1).max(64 * 1024),
    passphrase: t.string.max(1024).optional(),
  }),
  'key.make': none,
  'key.forget': none,
};

/** For what a person types; anything else is a fault of the page, and the schema's words do. */
const PLAIN: ReadonlyMap<string, string> = new Map([
  ['host', 'This is not the address of a server. It looks like 203.0.113.7 or box.example.com.'],
  ['user', 'This is not a user name on a server.'],
  ['port', 'A port is a number from 1 to 65535.'],
  ['repo', 'A repository looks like acme/shop.'],
  ['files.search text', 'What is looked for is one line of text, up to 1000 characters.'],
]);

export const isCall = (name: unknown): name is Call =>
  typeof name === 'string' && Object.hasOwn(SHAPES, name);

/** The checked input; throws the `invalid` the page shows. */
export const readInput = <C extends Call>(call: C, frame: unknown): Input<C> => {
  const read = (SHAPES[call] as Reads<Input<C>>).safeParse(frame);
  if (read.issues === undefined) return read.value;
  const issue = read.issues[0];
  const at = (issue?.path ?? [])
    .map((step) => String(typeof step === 'object' ? step.key : step))
    .join('.');
  const plain = PLAIN.get(`${call} ${at}`) ?? PLAIN.get(at);
  throw refuse(
    'invalid',
    plain ?? `${call} ${at}: ${issue?.message ?? 'not understood'}`.replace(' :', ':'),
  );
};
