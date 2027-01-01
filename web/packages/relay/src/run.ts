// From an environment to a relay that answers: in what order things start, and stop.
import { rmSync, writeFileSync } from 'node:fs';
import { type Config, databaseOf, joinLink } from './config';
import type { Front, FrontOptions } from './front/front';
import { hostsFor, remember } from './front/hosts';
import type { Fetch } from './providers/models';
import type { Relay } from './server';
import { forgetKept, keptOf } from './store/store';

export interface RunParts {
  readonly config: Config;
  readonly openRelay: (origin: string, isOnTrial: () => boolean) => Relay;
  readonly startFront: (options: FrontOptions) => Front;
  readonly fetch: Fetch;
  readonly tmp: string;
  readonly joinFile: string;
  readonly whyFile: string;
  readonly log: (line: string) => void;
  /** How long it has to run before the copy that an update has made is not needed any more. */
  readonly provenMs?: number;
}

/** `relay.sh` deletes the copy some ten seconds after there is a link. Where it was cut off, this does. */
const PROVEN_MS = 5 * 60_000;

export interface Running {
  /** Whoever gets the join link now reaches the relay with it. */
  readonly ready: Promise<void>;
  stop(): Promise<void>;
}

export const run = async (parts: RunParts): Promise<Running> => {
  const { config, log, joinFile, whyFile, tmp } = parts;
  const { hub, port, data, acme, password, version } = config;
  let relay: Relay | null = null;
  let front: Front | null = null;
  let stopping = false;
  let proven: ReturnType<typeof setTimeout> | undefined;
  // Of the container before a restart: its link may name another host.
  for (const file of [joinFile, whyFile]) rmSync(file, { force: true });
  // The copy of the update that has started this one. A later one is of the next update, which is
  // about to stop this relay: that is neither a trial for it nor its to delete.
  const database = databaseOf(config);
  const kept = keptOf(database);
  let isProven = kept === null;
  const isOnTrial = (): boolean => {
    isProven ||= keptOf(database) !== kept;
    return !isProven;
  };

  const announce = (origin: string): void => {
    // Not at once: one that falls over a second later still needs the way back. And not never: nobody
    // gets in until then, and the keys of a member who leaves would be in that copy as well.
    if (kept !== null)
      proven = setTimeout(() => forgetKept(database, kept), parts.provenMs ?? PROVEN_MS);
    writeFileSync(joinFile, `${joinLink(hub, origin, password)}\n`, { mode: 0o600 });
    log(`relay ${version} answers at ${origin}, for ${hub}`);
  };

  /** In an object, as a promise in a promise would be waited for as one. */
  const start = async (): Promise<{ readonly ready: Promise<void> }> => {
    if (!config.tls) {
      const origin = config.origin ?? '';
      relay = parts.openRelay(origin, isOnTrial);
      announce(origin);
      return { ready: Promise.resolve() };
    }
    const hosts = await hostsFor(config, parts.fetch);
    // A settled host needs no certificate to look after the servers of its members.
    if (hosts.length === 1) relay = parts.openRelay(`https://${hosts[0]}`, isOnTrial);
    log(`getting a certificate for ${hosts.join(', or ')}`);
    front = parts.startFront({
      hosts,
      port,
      data,
      tmp,
      acme,
      log,
      waits: (why) => writeFileSync(whyFile, `${why}\n`),
    });
    const ready = front.ready.then((host) => {
      if (stopping) return;
      remember(data, host);
      relay ??= parts.openRelay(`https://${host}`, isOnTrial);
      announce(`https://${host}`);
    });
    return { ready };
  };

  return {
    ...(await start()),
    async stop() {
      stopping = true;
      clearTimeout(proven);
      log('stopping: what runs on the servers goes on');
      await relay?.stop();
      await front?.stop();
    },
  };
};
