// What the relay knows, field by field (`@web/protocol`, model.ts).
import type {
  Alert,
  Ask,
  Box,
  Care,
  ChangedFile,
  ChangedFiles,
  Cpu,
  Defaults,
  Dir,
  Facts,
  FileEntry,
  FileList,
  FileNames,
  FoundLine,
  FoundLines,
  FoundPath,
  KeptKeys,
  Me,
  Meter,
  Pr,
  Problem,
  Proc,
  Provider,
  Question,
  Reclaim,
  RelayInfo,
  Repo,
  Sample,
  Session,
  SshKey,
  Step,
  TodoItem,
  Vitals,
} from '@web/protocol';
import {
  amount,
  called,
  either,
  type Fit,
  flag,
  id,
  list,
  moment,
  number,
  oneOf,
  orNull,
  percent,
  row,
  text,
} from './fit';

export const problem = row<Problem>(
  { code: text, message: text },
  { fix: text, seen: text, keyType: oneOf('ED25519', 'ECDSA', 'RSA'), isFirst: flag },
);
const meter = row<Meter>({ used: amount, total: amount }, {});
export const texts = list(text);

export const me = row<Me>({ uid: id, login: text, name: text, avatar: orNull(text) }, {});
export const keptKeys = row<KeptKeys>(
  { name: called, host: text, port: amount, user: text, keys: list(text) },
  {},
);
export const relayInfo = row<RelayInfo>({ id, name: text, version: text }, { oldKeyDays: amount });

const load: Fit<Vitals['load']> = (value) => {
  const [one, five, fifteen] = list(amount)(value) ?? [];
  return one === undefined || five === undefined || fifteen === undefined
    ? undefined
    : [one, five, fifteen];
};

export const vitals = row<Vitals>(
  {
    at: moment,
    cpu: percent,
    load,
    mem: meter,
    swap: meter,
    disk: meter,
    net: row<Vitals['net']>({ rx: amount, tx: amount }, {}),
    top: list(row<Proc>({ pid: amount, name: called, cpu: percent, mem: amount }, {})),
  },
  {},
);

export const junk = list(row<Reclaim>({ id, bytes: amount }, {}));

const care = row<Care>(
  {
    alerts: list(
      row<Alert>(
        {
          kind: oneOf('disk', 'memory', 'load', 'oom'),
          level: oneOf('warn', 'bad'),
          value: either(number, text),
          at: moment,
        },
        {},
      ),
    ),
  },
  {
    reclaim: junk,
    lastClean: row<NonNullable<Care['lastClean']>>({ at: moment, freed: amount, auto: flag }, {}),
  },
);

/** What is no such two letters would be drawn as something else than a flag. */
const country: Fit<string> = (value) =>
  typeof value === 'string' && /^[A-Z]{2}$/.test(value) ? value : undefined;

const step = row<Step>(
  {
    id: oneOf('connect', 'system', 'memory', 'lol', 'providers', 'github', 'workspace'),
    state: oneOf('todo', 'doing', 'done', 'skipped', 'failed'),
  },
  { detail: text },
);

export const box = row<Box>(
  {
    id,
    name: called,
    host: text,
    port: amount,
    user: text,
    state: oneOf('connecting', 'setup', 'online', 'offline', 'refused'),
    order: number,
    limit: amount,
    setup: list(step),
    care,
  },
  {
    why: problem,
    recent: list(row<Pick<Dir, 'path' | 'name'>>({ path: text, name: called }, {})),
    oldKeyUntil: moment,
    country,
    vitals,
    facts: row<Facts>(
      {
        hostname: text,
        os: text,
        arch: text,
        cores: amount,
        ram: amount,
        disk: amount,
        bootedAt: moment,
        sudo: flag,
        docker: flag,
        lol: orNull(text),
        gh: orNull(text),
      },
      {
        cpu: row<Cpu>({ model: text, cores: amount, threads: amount, mhz: orNull(amount) }, {}),
      },
    ),
  },
);

export const pr = row<Pr>(
  { number: amount, state: text },
  { repo: called, title: called, url: text, checks: oneOf('passed', 'failed', 'running') },
);
export const question = row<Question>({ q: text, options: texts }, { why: text });
const ask = row<Ask>({ questions: list(question), until: orNull(moment) }, {});

export const session = row<Session>(
  {
    id,
    box: id,
    kind: oneOf('lol', 'shell'),
    beside: orNull(id),
    external: flag,
    dir: text,
    name: called,
    state: oneOf(
      'queued',
      'starting',
      'idle',
      'working',
      'asking',
      'paused',
      'parked',
      'done',
      'blocked',
      'stopped',
      'ended',
    ),
    goal: orNull(text),
    percent: orNull(percent),
    eta: orNull(row<NonNullable<Session['eta']>>({ seconds: amount, range: orNull(amount) }, {})),
    startedAt: moment,
    changedAt: moment,
    todo: row<Session['todo']>({ done: amount, total: amount }, {}),
    prs: list(pr),
    tokens: amount,
    costUsd: orNull(amount),
    costEstimated: flag,
    model: orNull(text),
    ask: orNull(ask),
    unseen: flag,
  },
  { reason: text, runs: orNull(called) },
);

export const provider = row<Provider>(
  {
    name: text,
    url: text,
    key: orNull(text),
    sort: orNull(oneOf('price', 'throughput', 'latency', 'balanced')),
    models: orNull(amount),
    addedAt: moment,
  },
  { why: problem },
);
export const key = row<SshKey>(
  { publicKey: text, fingerprint: text, source: oneOf('made', 'brought') },
  {},
);
export const defaults = row<Defaults>({ model: orNull(text) }, {});
export const sample = row<Sample>(
  { at: moment, cpu: percent, mem: percent, rx: amount, tx: amount },
  {},
);
export const dir = row<Dir>(
  { path: text, name: called, branch: orNull(called), usedAt: moment },
  {},
);

export const fileList = row<FileList>(
  {
    dir: text,
    entries: list(row<FileEntry>({ name: text, kind: oneOf('dir', 'file'), size: amount }, {})),
    more: flag,
  },
  {},
);
const changedFile = row<ChangedFile>(
  { path: text, name: called, state: oneOf('new', 'changed', 'gone') },
  {
    isConflict: (value) => (value === true ? value : undefined),
    isStagedApart: (value) => (value === true ? value : undefined),
    was: text,
    added: amount,
    removed: amount,
    at: moment,
  },
);
const repo = row<Repo>(
  {
    root: text,
    branch: orNull(text),
    commit: orNull(text),
    upstream: orNull(called),
    ahead: amount,
    behind: amount,
  },
  {},
);
const foundPath = row<FoundPath>({ path: text, kind: oneOf('dir', 'file'), root: text }, {});
/** One for each path that was asked for: what does not fit is no file, and keeps its place. */
export const foundPaths = list<FoundPath | null>((value) => foundPath(value) ?? null);
export const fileNames = row<FileNames>({ names: list(text), more: flag }, {});
export const changedFiles = row<ChangedFiles>({ files: list(changedFile), more: flag }, { repo });
/** Two places in a text, the first before the second. */
const span: Fit<readonly [number, number]> = (value) => {
  const [from, to] = list(amount)(value) ?? [];
  return from !== undefined && to !== undefined && from < to ? [from, to] : undefined;
};
export const foundLines = row<FoundLines>(
  {
    lines: list(row<FoundLine>({ name: text, line: amount, text, at: list(span) }, {})),
    more: flag,
  },
  {},
);

export const todo = list(
  row<TodoItem>({ text, state: oneOf('pending', 'in_progress', 'done', 'dropped') }, { pr: text }),
);
