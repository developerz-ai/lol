// One attempt to sign in at a server: a ready client, or a `Problem` that says what to do.
import { connect as connectTcp } from 'node:net';
import type { HostKeyType, Problem } from '@web/protocol';
import type { AuthHandlerMiddleware, Client as ClientType, ConnectConfig } from 'ssh2';
import { Client } from 'ssh2';
import { problemIn, refuse } from '../../problem';

export interface Attempt {
  /** An IP address, from `BoxEnv.dial`. */
  readonly address: string;
  readonly port: number;
  readonly user: string;
  readonly privateKey: string;
  readonly publicKey: string;
  /** The private key before it, tried first: the server may not have the new one yet. */
  readonly before?: string;
  /** Ends the attempt, for a reason made by `refuse`. */
  readonly ends?: AbortSignal;
  readonly password?: string;
  /** The host key this server had, `ssh-ed25519 AAAA…`; `null`: nobody has said yes to one. */
  readonly pinned: string | null;
  /** The fingerprint a person has said yes to, for a server that is new or not the one it was. */
  readonly accept?: string;
  readonly timeoutMs?: number;
}

export interface Opened {
  readonly client: ClientType;
  /** Says goodbye, and lets go of the socket a moment later whatever the server does. */
  hangUp(): void;
  readonly hostKey: string;
  readonly by: 'key' | 'password';
}

/** A refused sign-in is not tried again by itself; anything else is, after a pause. */
export interface Failure {
  readonly why: Problem;
  readonly refused: boolean;
  /** How many failed sign-ins the server has counted. */
  readonly failures: number;
  /** The host key that was accepted, also when the sign-in after it failed. */
  readonly accepted?: string;
}

/**
 * For the goodbye to get out. ssh2 itself waits after it until the server hangs up too, and one
 * that stands still, or means harm, never does.
 */
const GOODBYE_MS = 1000;

const HOST_KEY_ALGORITHMS = [
  'ssh-ed25519',
  'ecdsa-sha2-nistp256',
  'ecdsa-sha2-nistp384',
  'ecdsa-sha2-nistp521',
  'rsa-sha2-512',
  'rsa-sha2-256',
  'ssh-rsa',
] as const;

/** As ssh-keygen shows it. */
export const fingerprintOf = (blob: Buffer): string =>
  `SHA256:${new Bun.CryptoHasher('sha256').update(blob).digest('base64').replace(/=+$/, '')}`;

/** `<type> <base64>`, as in known_hosts, from the key as it comes over the wire. */
export const hostKeyText = (blob: Buffer): string => {
  const type = blob.subarray(4, 4 + blob.readUInt32BE(0)).toString('latin1');
  return `${type} ${blob.toString('base64')}`;
};

/** As ssh names its kind when it asks: `ED25519 key fingerprint is SHA256:…`. */
export const keyTypeOf = (hostKey: string): HostKeyType => {
  if (hostKey.startsWith('ecdsa-')) return 'ECDSA';
  return hostKey.startsWith('ssh-rsa') ? 'RSA' : 'ED25519';
};

/** The type of the pinned key first: a server that got a second key later is still the same one. */
const algorithmsFor = (pinned: string | null): string[] => {
  const type = pinned?.split(' ')[0];
  const same = HOST_KEY_ALGORITHMS.filter((name) =>
    type === 'ssh-rsa' ? name.includes('rsa') : name === type,
  );
  return [...same, ...HOST_KEY_ALGORITHMS.filter((name) => !same.includes(name))];
};

/**
 * The password first when there is one, and nothing after a wrong one: each refused method counts
 * for a server that bans. Without one the key before it, where there is one, then the key.
 */
const authOrder = (attempt: Attempt, tried: string[]): AuthHandlerMiddleware => {
  const { user: username, password, privateKey: key, before } = attempt;
  return (left, _partial, next) => {
    // ssh2 takes `false` for "nothing left"; its types do not know it.
    const stop = () => (next as unknown as (none: false) => void)(false);
    // biome-ignore lint/suspicious/noConfusingVoidType: ssh2 gives null on the first call, whatever its types say
    const allowed = left as readonly string[] | null | void;
    const last = tried.at(-1);
    if (last === undefined) {
      tried.push(password === undefined ? 'publickey' : 'password');
      return next(
        password === undefined
          ? { type: 'publickey', username, key: before ?? key }
          : { type: 'password', username, password },
      );
    }
    const isBefore = password === undefined && before !== undefined && tried.length === 1;
    if (isBefore && allowed?.includes('publickey')) {
      tried.push('publickey');
      return next({ type: 'publickey', username, key });
    }
    if (last !== 'password' || password === undefined || allowed?.includes('password')) {
      return stop();
    }
    // No password sign-in here at all: the same question in its other form, or the key.
    if (allowed?.includes('keyboard-interactive')) {
      tried.push('keyboard-interactive');
      return next({
        type: 'keyboard-interactive',
        username,
        prompt: (_name, _text, _lang, prompts, finish) => finish(prompts.map(() => password)),
      });
    }
    if (!allowed?.includes('publickey')) return stop();
    tried.push('publickey');
    return next({ type: 'publickey', username, key });
  };
};

type Refusal = ReturnType<typeof refuse>;

const refusedLogin = (attempt: Attempt, tried: readonly string[]): Refusal => {
  const { user, publicKey } = attempt;
  const byHand = `Add this line to the authorized_keys file of ${user} there: ${publicKey}`;
  if (attempt.password === undefined) {
    return refuse(
      'refused_key',
      `The server does not accept your key for ${user}.`,
      `${byHand}. Or connect once with its password.`,
    );
  }
  if (tried.at(-1) === 'publickey') {
    return refuse('no_password_login', 'The server takes no passwords, only keys.', byHand);
  }
  return refuse(
    'bad_box_password',
    `The server does not accept this password for ${user}.`,
    `Try it again. ${byHand}, and no password is needed.`,
  );
};

/** Nobody has said that this key is the server's: nothing was signed, and no password was sent. */
const unknownKey = (isFirst: boolean): Refusal =>
  isFirst
    ? refuse(
        'host_key_changed',
        'Nobody has said yet that this is your server.',
        'Compare its host key and say yes on its page.',
      )
    : refuse(
        'host_key_changed',
        'This is not the server it was: its host key changed.',
        'If you installed it anew, accept the new key. If not, somebody may stand in between: ask who runs it.',
      );

const lost = (attempt: Attempt, error: NodeJS.ErrnoException): Refusal => {
  const at = `port ${attempt.port}`;
  if (error.code === 'ECONNREFUSED') {
    return refuse(
      'no_ssh',
      `The server is there, but no SSH answers at ${at}.`,
      'Check the port, and that sshd runs.',
    );
  }
  if (error.code === 'ENETUNREACH' || error.code === 'EHOSTUNREACH') {
    return refuse(
      'unreachable',
      'There is no way to this address from the relay.',
      'Check the address. An IPv6 address needs a relay that has IPv6.',
    );
  }
  if (/timed? ?out/i.test(`${error.code} ${error.message}`)) {
    return refuse(
      'timeout',
      'The server does not answer.',
      `Check that it runs and that its firewall lets the relay in at ${at}.`,
    );
  }
  return refuse(
    'cut',
    'The server closed the connection before the sign-in.',
    'It may be starting up, or it blocks this relay for a while.',
  );
};

/** Rejects with `refuse(…)`; `onFailure` hears first what kind it was. */
export const connect = (
  attempt: Attempt,
  onFailure: (failure: Failure) => void = () => undefined,
): Promise<Opened> =>
  new Promise((resolve, reject) => {
    const client = new Client();
    const socket = connectTcp({ host: attempt.address, port: attempt.port });
    const tried: string[] = [];
    let hostKey = '';
    /** From here on a connection that ends without a sign-in is one a server may count. */
    let met = false;
    /** What it shows, when a person has to say yes to that first. */
    let asks: Pick<Problem, 'seen' | 'keyType' | 'isFirst'> | undefined;
    let accepted = false;
    let settled = false;

    const fail = (error: Refusal, refused: boolean, failures: number): void => {
      if (settled) return;
      settled = true;
      socket.destroy();
      const why = { ...(problemIn(error) as Problem), ...asks };
      onFailure({ why, refused, failures, ...(accepted ? { accepted: hostKey } : {}) });
      reject(error);
    };

    const { ends } = attempt;
    ends?.addEventListener('abort', () => fail(ends.reason, false, met ? 1 : 0));

    client.on('error', (error: Error & { level?: string; code?: string }) => {
      if (asks !== undefined) return fail(unknownKey(asks.isFirst === true), true, 1);
      if (error.level === 'client-authentication') {
        const failures = Math.max(1, tried.length);
        // The visit at which it was asked about is counted already, and it is one with this.
        return fail(refusedLogin(attempt, tried), true, accepted ? failures - 1 : failures);
      }
      fail(lost(attempt, error), false, met ? 1 : 0);
    });
    client.on('connect', () => {
      met = true;
    });
    client.on('close', () => {
      fail(lost(attempt, { name: 'Error', message: 'closed' }), false, met ? 1 : 0);
    });
    client.on('ready', () => {
      if (settled) return;
      settled = true;
      client.setNoDelay(true);
      const hangUp = (): void => {
        client.end();
        const timer = setTimeout(() => socket.destroy(), GOODBYE_MS);
        socket.once('close', () => clearTimeout(timer));
      };
      resolve({ client, hangUp, hostKey, by: tried.at(-1) === 'publickey' ? 'key' : 'password' });
    });

    const config: ConnectConfig = {
      sock: socket,
      username: attempt.user,
      privateKey: attempt.privateKey,
      readyTimeout: attempt.timeoutMs ?? 20_000,
      // A connection that died without a word is known after 30 s.
      keepaliveInterval: 10_000,
      keepaliveCountMax: 3,
      algorithms: {
        serverHostKey: algorithmsFor(attempt.pinned) as NonNullable<
          NonNullable<ConnectConfig['algorithms']>['serverHostKey']
        >,
      },
      hostVerifier: (blob: Buffer) => {
        hostKey = hostKeyText(blob);
        const seen = fingerprintOf(blob);
        const { pinned, accept } = attempt;
        accepted = pinned !== hostKey && accept === seen;
        // Before anything is signed or a password is sent.
        if (pinned === hostKey || accepted) return true;
        // Another one than somebody has just said yes to is no first one.
        const isFirst = pinned === null && accept === undefined;
        asks = { seen, keyType: keyTypeOf(hostKey), ...(isFirst ? { isFirst } : {}) };
        return false;
      },
      authHandler: authOrder(attempt, tried),
      ...(attempt.password === undefined ? {} : { password: attempt.password }),
    };
    client.connect(config);
  });
