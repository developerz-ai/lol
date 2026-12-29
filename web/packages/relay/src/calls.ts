// What each request does. Everything goes through the member's own hosts and rows, so an id of
// somebody else is `not_found` before anything is touched.
import type { Call, Input, Output } from '@web/protocol';
import { whenRead } from './box/bytes';
import type { KeyPair, Ssh } from './box/port';
import type { Member } from './member';
import type { Page } from './page';
import { refuse } from './problem';

export interface Place {
  readonly member: Member;
  readonly page: Page;
  readonly ssh: Ssh;
  /** Runs once the answer is sent: what a stream says first must not overtake it. */
  after(act: () => void): void;
  renew(token: string): Promise<void>;
  leave(): Promise<void>;
}

type Handlers = {
  readonly [C in Exclude<Call, 'hello'>]: (
    place: Place,
    input: Input<C>,
  ) => Output<C> | Promise<Output<C>>;
};

const MOST_FOLLOWS = 32;

/** Holds what a stream says until its request is answered. */
const gate = (place: Place): ((act: () => void) => void) => {
  let waiting: (() => void)[] | null = [];
  place.after(() => {
    const acts = waiting ?? [];
    waiting = null;
    for (const act of acts) act();
  });
  return (act) => {
    if (waiting === null) act();
    else waiting.push(act);
  };
};

const termOf = (page: Page, term: number) => {
  const open = page.terms.get(term);
  if (open === undefined) throw refuse('not_found', 'This terminal is closed.');
  return open;
};

export const useKey = async (member: Member, pair: KeyPair): Promise<Output<'key.set'>> => {
  await member.changeKey(pair);
  const { privateKey: _, ...shown } = pair;
  return shown;
};

export const calls: Handlers = {
  renew: async (place, { token }) => {
    await place.renew(token);
    return null;
  },
  leave: (place) => {
    place.after(() => void place.leave());
    return null;
  },

  'box.add': ({ member }, input) => member.addBox(input),
  'box.edit': ({ member }, { box, ...change }) => member.editBox(box, change),
  'box.remove': async ({ member }, { box }) => {
    await member.removeBox(box);
    return null;
  },
  'box.setup': ({ member }, { box }) => {
    member.host(box).setup();
    return null;
  },
  'box.reconnect': ({ member }, { box, ...given }) => {
    member.host(box).open(given);
    return null;
  },
  'box.watch': ({ member, page }, { boxes }) => {
    page.watching = new Set(boxes);
    member.rewatch();
    return null;
  },
  'box.history': ({ member }, { box }) => member.history(box),
  'box.dirs': ({ member }, { box }) => member.host(box).dirs(),
  'box.clone': ({ member }, { box, repo }) => member.host(box).clone(repo),
  'files.list': ({ member }, { box, dir }) => member.host(box).files.list(dir),
  'files.changed': ({ member }, { box, dir }) => member.host(box).files.changed(dir),
  'files.find': ({ member }, { box, dirs, paths }) => member.host(box).files.find(dirs, paths),
  'files.names': ({ member, page }, { box, dir }) => {
    const { files } = member.host(box);
    return page.large(() => files.names(dir));
  },
  'files.read': ({ member }, { box, path }) => member.host(box).files.read(path),
  'files.bytes': ({ member, page }, { box, path, ...part }) => {
    const { files } = member.host(box);
    return page.large(() => whenRead(page, () => files.bytes(path, part)));
  },
  'files.write': ({ member }, { box, path, text, stamp }) =>
    member.host(box).files.write(path, text, stamp),
  'box.reclaim': ({ member }, { box }) => member.host(box).reclaim(),
  'box.clean': ({ member }, { box, ids }) => member.host(box).clean(ids),
  'box.github': ({ member }, { box }) => member.host(box).github(),

  'session.start': ({ member }, { box, ...input }) => {
    const host = member.host(box);
    for (const other of [input.beside, input.like]) {
      if (other === undefined || member.hostOf(other) === host) continue;
      throw refuse('not_found', 'That session is on another server.');
    }
    return host.start(input);
  },
  'session.open': async (place, { session, from }) => {
    const { member, page } = place;
    const host = member.hostOf(session);
    if (page.follows.size >= MOST_FOLLOWS) {
      throw refuse('too_many', `At most ${MOST_FOLLOWS} sessions open at once.`);
    }
    const turn = page.turn(session);
    const run = gate(place);
    try {
      const follow = await host.follow(session, from, {
        events: (start, to, events) =>
          run(() => page.stream({ t: 'events', session, from: start, to, events })),
      });
      page.follow(session, turn, follow);
      return { from: follow.from, todo: follow.todo };
    } catch (thrown) {
      page.giveUp(session, turn);
      throw thrown;
    }
  },
  'session.leave': ({ member, page }, { session }) => {
    member.hostOf(session);
    page.unfollow(session);
    return null;
  },
  'session.earlier': ({ member }, { session, before }) =>
    member.hostOf(session).earlier(session, before),
  'session.say': async ({ member }, { session, text }) => {
    await member.hostOf(session).say(session, text);
    return null;
  },
  'session.esc': async ({ member }, { session }) => {
    await member.hostOf(session).esc(session);
    return null;
  },
  'session.answer': async ({ member }, { session, picks }) => {
    await member.hostOf(session).answer(session, picks);
    return null;
  },
  'session.reset': async ({ member }, { session }) => {
    await member.hostOf(session).reset(session);
    return null;
  },
  'session.resume': ({ member }, { session }) => member.hostOf(session).resume(session),
  'session.seen': ({ member }, { session }) => {
    member.hostOf(session).seen(session);
    return null;
  },
  'session.look': ({ page }, { sessions }) => {
    page.looking = new Set(sessions);
    return null;
  },
  'session.close': async ({ member }, { session, startedAt }) => {
    await member.hostOf(session).end(session, startedAt);
    return null;
  },

  'term.open': async (place, { session, cols, rows }) => {
    const { member, page } = place;
    const host = member.hostOf(session);
    member.pages.checkTerminals(page);
    const term = page.nextTerm();
    const run = gate(place);
    try {
      const terminal = await host.terminal(session, cols, rows, {
        data: (bytes) => run(() => page.data(term, bytes)),
        end: (how) => run(() => page.ended(term, how)),
      });
      page.attach(term, { session, terminal });
    } catch (thrown) {
      page.detach(term);
      throw thrown;
    }
    return { term };
  },
  'term.size': ({ page }, { term, cols, rows }) => {
    termOf(page, term).terminal.resize(cols, rows);
    return null;
  },
  'term.seen': ({ page }, { term, bytes }) => {
    termOf(page, term).terminal.seen(bytes);
    return null;
  },
  'term.close': ({ page }, { term }) => {
    termOf(page, term);
    page.detach(term);
    return null;
  },

  'provider.set': ({ member }, input) => member.providers.set(input),
  'provider.remove': ({ member }, { name }) => {
    member.providers.remove(name);
    return null;
  },
  'provider.connect': ({ member }, input) => member.providers.connect(input),
  'provider.models': ({ member, page }) => page.large(() => member.providers.models()),
  'defaults.set': ({ member }, { model }) => {
    member.store.setModel(model);
    return { model };
  },

  'key.set': async ({ member, ssh }, { privateKey, passphrase }) =>
    useKey(member, await ssh.readKey(privateKey, passphrase)),
  'key.make': async ({ member, ssh }) => useKey(member, await ssh.makeKey()),
  'key.forget': ({ member }) => {
    member.forgetOldKeys();
    return null;
  },
};
