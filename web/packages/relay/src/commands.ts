// What the container's program does beside running: for whoever runs the relay, through
// `docker exec` or `kubectl exec`. Each gives its exit code: 0 done, 1 could not, 2 not understood.
import { existsSync, readFileSync } from 'node:fs';
import { type Config, databaseOf, type Env, readConfig } from './config';
import type { Fetch } from './providers/models';
import { backup, type Listed, Store } from './store/store';

export interface CommandParts {
  readonly env: Env;
  readonly fetch: Fetch;
  readonly out: (line: string) => void;
  readonly err: (line: string) => void;
  /** Where the running relay leaves its join link, and why it has none yet. */
  readonly joinFile: string;
  readonly whyFile: string;
}

export const HELP = `relay                    run
relay join               print the link that lets somebody join
relay members            who is in
relay remove <login>     take somebody out, with their keys and servers; also by the gh:… of
                         \`relay members\`
relay backup <file>      a whole copy of the data, while it runs
relay health             0 when it answers`;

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
  `${login}\t${uid}\t${boxes} servers\tsince ${new Date(joinedAt).toISOString().slice(0, 10)}`;

const members = ({ env, out }: CommandParts): number => {
  for (const one of withStore(readConfig(env), (store) => store.listed())) out(row(one));
  return 0;
};

/**
 * The running relay finds the row gone and closes what the member had open, within a second. A
 * login is only a name: GitHub gives one that was let go to somebody else, so it may be here twice.
 */
const remove = ({ env, out, err }: CommandParts, who: string): number => {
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
  const wants = command === 'remove' || command === 'backup';
  if (command !== undefined && more.length === 0 && (value !== undefined) === wants) {
    switch (command) {
      case 'join':
        return join(parts);
      case 'members':
        return members(parts);
      case 'remove':
        return remove(parts, value ?? '');
      case 'backup':
        backup(databaseOf(readConfig(parts.env)), value ?? '');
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
