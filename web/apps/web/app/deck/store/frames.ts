// What a relay may say. The tables name every push and every answer of the protocol: one that is
// new there does not compile here until somebody says how it is checked. A field that is added
// later has to be optional in the protocol, or an older relay loses the row it is missing in.
import type { Call, Output, Problem, Push, Snapshot, TextPart, Uploaded } from '@web/protocol';
import {
  amount,
  type Fit,
  id,
  isKnown,
  isRecord,
  list,
  moment,
  number,
  orNull,
  row,
  text,
} from './fit';
import { events } from './fit-events';
import {
  box,
  changedFiles,
  defaults,
  dir,
  fileList,
  fileNames,
  foundLines,
  foundPaths,
  junk,
  keptKeys,
  key,
  me,
  pr,
  problem,
  provider,
  relayInfo,
  sample,
  session,
  todo,
  vitals,
} from './fit-model';

type PushOf<N extends Push['t']> = Omit<Extract<Push, { readonly t: N }>, 't'>;
const PUSHES: { readonly [N in Push['t']]: Fit<PushOf<N>> } = {
  box: row<PushOf<'box'>>({ box }, {}),
  'box.gone': row<PushOf<'box.gone'>>({ box: id }, {}),
  vitals: row<PushOf<'vitals'>>({ box: id, vitals }, {}),
  session: row<PushOf<'session'>>({ session }, {}),
  'session.gone': row<PushOf<'session.gone'>>({ session: id }, {}),
  events: row<PushOf<'events'>>({ session: id, from: amount, to: amount, events }, {}),
  'term.end': row<PushOf<'term.end'>>({ term: amount }, { code: number, why: problem }),
  provider: row<PushOf<'provider'>>({ provider }, {}),
  'provider.gone': row<PushOf<'provider.gone'>>({ name: text }, {}),
  'provider.failed': row<PushOf<'provider.failed'>>({ url: text, why: problem }, {}),
};

/** Nobody reads the answer: that it came is all it says. */
const heard: Fit<null> = () => null;

const ANSWERS: { readonly [C in Call]: Fit<Output<C>> } = {
  hello: row<Snapshot>(
    {
      me,
      relay: relayInfo,
      boxes: list(box),
      sessions: list(session),
      providers: list(provider),
      key,
      defaults,
    },
    {},
  ),
  renew: heard,
  leave: orNull(list(keptKeys)),
  'box.add': box,
  'box.edit': box,
  'box.remove': heard,
  'box.setup': heard,
  'box.reconnect': heard,
  'box.watch': heard,
  'box.history': list(sample),
  'box.dirs': list(dir),
  'box.clone': dir,
  'files.list': fileList,
  'files.changed': changedFiles,
  'files.find': foundPaths,
  'files.names': fileNames,
  'files.read': row<Output<'files.read'>>(
    { text, stamp: text },
    { part: row<TextPart>({ line: amount, from: amount, to: amount, size: amount }, {}) },
  ),
  'files.bytes': row<Output<'files.bytes'>>(
    { bytes: text, size: amount, stamp: text },
    { path: text },
  ),
  'files.write': row<Output<'files.write'>>({ stamp: text }, { path: text }),
  'files.before': row<Output<'files.before'>>({ text: orNull(text) }, {}),
  'files.make': heard,
  'files.move': heard,
  'files.delete': heard,
  'files.restore': heard,
  'files.search': foundLines,
  'repo.pr': orNull(pr),
  'box.reclaim': junk,
  'box.clean': row<Output<'box.clean'>>({ freed: amount }, {}),
  'box.github': row<Output<'box.github'>>({ url: text, code: text }, {}),
  'session.start': session,
  'session.open': row<Output<'session.open'>>({ from: amount, todo }, {}),
  'session.leave': heard,
  'session.earlier': row<Output<'session.earlier'>>({ from: amount, events }, {}),
  'session.say': heard,
  'session.esc': heard,
  'session.answer': heard,
  'session.reset': heard,
  'session.resume': session,
  'session.seen': heard,
  'session.look': heard,
  'session.close': heard,
  'term.open': row<Output<'term.open'>>({ term: amount }, {}),
  'term.size': heard,
  'term.seen': heard,
  'term.close': heard,
  'provider.set': provider,
  'provider.remove': heard,
  'provider.connect': row<Output<'provider.connect'>>(
    { url: text, code: text, expiresAt: moment },
    {},
  ),
  'provider.models': list(row<Output<'provider.models'>[number]>({ ref: text, name: text }, {})),
  'defaults.set': defaults,
  'key.set': key,
  'key.make': key,
  'key.forget': heard,
};

/** The answer to a call, `undefined` when it is none. */
export const answerTo = <C extends Call>(name: C, out: unknown): Output<C> | undefined =>
  (ANSWERS[name] as Fit<Output<C>>)(out);

export const uploaded = row<Uploaded>({ id, at: amount, path: orNull(text) }, {});

export type Frame =
  | { readonly is: 'push'; readonly push: Push }
  | { readonly is: 'answer'; readonly re: number; readonly ok: true; readonly out: unknown }
  | {
      readonly is: 'answer';
      readonly re: number;
      readonly ok: false;
      /** Unset: it says no, and not why. */
      readonly why: Problem | undefined;
    };

/** One frame of text; `undefined` for what is none, or of a kind this page does not know. */
export const readFrame = (data: string): Frame | undefined => {
  let said: unknown;
  try {
    said = JSON.parse(data);
  } catch {
    return undefined;
  }
  if (!isRecord(said)) return undefined;
  if (typeof said.re === 'number') {
    const { re } = said;
    return said.ok === true
      ? { is: 'answer', re, ok: true, out: said.out }
      : { is: 'answer', re, ok: false, why: problem(said.error) };
  }
  if (!isKnown(PUSHES, said.t)) return undefined;
  const push = PUSHES[said.t](said);
  return push === undefined ? undefined : { is: 'push', push: { ...push, t: said.t } as Push };
};

/** The refusal in the body of an answer to a request beside the socket. */
export const refusedIn = (value: unknown): Problem | undefined =>
  isRecord(value) ? problem(value.error) : undefined;
