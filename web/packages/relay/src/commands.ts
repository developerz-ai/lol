// What the container's program does beside running: for whoever runs the relay, through
// `docker exec` or `kubectl exec`. Each gives its exit code: 0 done, 1 could not, 2 not understood.
import { existsSync, readFileSync } from 'node:fs';
import { type Config, databaseOf, type Env, readConfig } from './config';
import type { Said } from './console';
import type { Fetch } from './providers/models';
import {
  backup,
  forgetKept,
  goBack,
  keep,
  keptOf,
  type Listed,
  NOT_YET,
  Store,
} from './store/store';

export interface CommandParts {
  readonly env: Env;
  readonly fetch: Fetch;
  readonly out: (line: string) => void;
  readonly err: (line: string) => void;
  /** Where the running relay leaves its join link, and why it has none yet. */
  readonly joinFile: string;
  readonly whyFile: string;
  /** The socket file on which the running relay hears `relay setup`. */
  readonly console: string;
  readonly stdin: () => Promise<string>;
}

export const HELP = `relay                    run
relay join               print the link that lets somebody join
relay members            who is in
relay remove <login>     take somebody out, with their keys and servers; also by the gh:… of
                         \`relay members\`
relay setup <gh:id>      set a member up, or bring them up to date, from JSON on stdin; also by
                         login. {"key": "…", "model": "…",
                         "providers": [{"kind": "openrouter", "name": "…", "url": "…", "key": "…"}],
                         "boxes": [{"host": "…", "user": "…", "port": 22, "name": "…"}]}
relay backup <file>      a whole copy of the data, while it runs
relay keep               what relay.sh does before an update: a copy of the data beside it
relay back               after one that did not work, with no relay running: that copy counts
                         again, where the relay from before cannot read the data any more
relay forget             after one that works: that copy goes
relay health             0 when it answers`;

/** Why nobody comes or goes while the copy of an update is there. */
const ON_TRIAL =
  'an update may still be taken back. Try again in five minutes; with no update under way, run `relay forget` first';

const withStore = <T>(config: Config, act: (store: Store) => T): T => {
  const store = Store.open(databaseOf(config), config.secret);
  try {
    return act(store);
  } finally {
    store.close();
  }
};

const join = ({ joinFile, whyFile, out, err }: CommandParts): number => {
  if (existsSync(joinFile)) {
    out(readFileSync(joinFile, 'utf8').trim());
    return 0;
  }
  err(existsSync(whyFile) ? readFileSync(whyFile, 'utf8').trim() : 'the relay is starting');
  return 1;
};

const row = ({ login, uid, boxes, joinedAt }: Listed): string =>
  `${login}\t${uid}\t${boxes} servers\t${
    joinedAt === NOT_YET
      ? 'has not joined yet'
      : `since ${new Date(joinedAt).toISOString().slice(0, 10)}`
  }`;

const members = ({ env, out }: CommandParts): number => {
  for (const one of withStore(readConfig(env), (store) => store.listed())) out(row(one));
  return 0;
};

/**
 * The running relay finds the row gone and closes what the member had open, within a second. A
 * login is only a name: GitHub gives one that was let go to somebody else, so it may be here twice.
 */
const remove = ({ env, out, err }: CommandParts, who: string): number => {
  if (keptOf(databaseOf(readConfig(env))) !== null) {
    // Taken back, the update would bring the member back as well.
    err(`${who} is still a member: ${ON_TRIAL}`);
    return 1;
  }
  const wanted = who.replace(/^@/, '').toLowerCase();
  const found = withStore(readConfig(env), (store) => {
    const all = store
      .listed()
      .filter(({ login, uid }) => uid === wanted || login.toLowerCase() === wanted);
    if (all.length === 1) for (const { uid } of all) store.leave(uid);
    return all;
  });
  if (found.length === 1) {
    out(`${who} is out. Whoever knows the password can join again: change RELAY_PASSWORD too.`);
    return 0;
  }
  if (found.length === 0) err(`${who} is no member`);
  else {
    err(`${who} is the login of ${found.length} members, so nobody was removed. Say which one:`);
    for (const one of found) err(row(one));
  }
  return 1;
};

/** The running relay does it, so that its pages and servers have it at once. */
const setup = async (parts: CommandParts, who: string): Promise<number> => {
  const init = { method: 'POST', body: await parts.stdin(), unix: parts.console };
  let code = 0;
  try {
    const response = await parts.fetch(`http://relay/?who=${encodeURIComponent(who)}`, init);
    if (!response.ok) {
      parts.err(
        { 413: 'the document is too large', 503: `nothing was set up: ${ON_TRIAL}` }[
          response.status
        ] ?? 'the relay failed at this',
      );
      return 1;
    }
    let rest = '';
    const decoder = new TextDecoder();
    for await (const bytes of response.body ?? []) {
      const lines = (rest + decoder.decode(bytes, { stream: true })).split('\n');
      rest = lines.pop() ?? '';
      for (const text of lines) {
        const { line, bad } = JSON.parse(text) as Said;
        if (bad) code = 1;
        parts.out(line);
      }
    }
  } catch {
    parts.err('the relay does not answer: it is starting, stopping, or not running here');
    return 1;
  }
  return code;
};

const health = async ({ env, fetch: get }: CommandParts): Promise<number> => {
  try {
    const signal = AbortSignal.timeout(3_000);
    const response = await get(`http://127.0.0.1:${env.PORT || '8080'}/healthz`, { signal });
    return response.ok ? 0 : 1;
  } catch {
    return 1;
  }
};

/** The exit code; `null` when there is no command, so that the relay runs. */
export const runCommand = async (
  args: readonly string[],
  parts: CommandParts,
): Promise<number | null> => {
  const [command, value, ...more] = args;
  const wants = command === 'remove' || command === 'backup' || command === 'setup';
  if (command !== undefined && more.length === 0 && (value !== undefined) === wants) {
    switch (command) {
      case 'join':
        return join(parts);
      case 'members':
        return members(parts);
      case 'remove':
        return remove(parts, value ?? '');
      case 'setup':
        return setup(parts, value ?? '');
      case 'backup':
        backup(databaseOf(readConfig(parts.env)), value ?? '');
        return 0;
      case 'keep':
        keep(databaseOf(readConfig(parts.env)));
        return 0;
      case 'back':
        parts.out(
          goBack(databaseOf(readConfig(parts.env)))
            ? 'the data is as it was before the update'
            : 'the data can stay as it is',
        );
        return 0;
      case 'forget':
        forgetKept(databaseOf(readConfig(parts.env)));
        return 0;
      case 'health':
        return health(parts);
      case 'help':
      case '--help':
        parts.out(HELP);
        return 0;
      default:
    }
  }
  if (command === undefined) return null;
  parts.err(HELP);
  return 2;
};
