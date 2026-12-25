// From an environment to a relay that answers: in what order things start, and stop.
import { rmSync, writeFileSync } from 'node:fs';
import { type Config, joinLink } from './config';
import type { Front, FrontOptions } from './front/front';
import { hostsFor, remember } from './front/hosts';
import type { Fetch } from './providers/models';
import type { Relay } from './server';

export interface RunParts {
  readonly config: Config;
  readonly openRelay: (origin: string) => Relay;
  readonly startFront: (options: FrontOptions) => Front;
  readonly fetch: Fetch;
  readonly tmp: string;
  readonly joinFile: string;
  readonly whyFile: string;
  readonly log: (line: string) => void;
}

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
  // Of the container before a restart: its link may name another host.
  for (const file of [joinFile, whyFile]) rmSync(file, { force: true });

  const announce = (origin: string): void => {
    writeFileSync(joinFile, `${joinLink(hub, origin, password)}\n`, { mode: 0o600 });
    log(`relay ${version} answers at ${origin}, for ${hub}`);
  };

  /** In an object, as a promise in a promise would be waited for as one. */
  const start = async (): Promise<{ readonly ready: Promise<void> }> => {
    if (!config.tls) {
      const origin = config.origin ?? '';
      relay = parts.openRelay(origin);
      announce(origin);
      return { ready: Promise.resolve() };
    }
    const hosts = await hostsFor(config, parts.fetch);
    // A settled host needs no certificate to look after the servers of its members.
    if (hosts.length === 1) relay = parts.openRelay(`https://${hosts[0]}`);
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
      relay ??= parts.openRelay(`https://${host}`);
      announce(`https://${host}`);
    });
    return { ready };
  };

  return {
    ...(await start()),
    async stop() {
      stopping = true;
      log('stopping: what runs on the servers goes on');
      await relay?.stop();
      await front?.stop();
    },
  };
};
