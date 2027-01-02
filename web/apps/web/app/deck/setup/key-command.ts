// The one line that lets the relay's key in on a server, to be run where one can sign in already:
// in a shell of the person's own. The key and the address come from the relay, which somebody else
// may run, so nothing of theirs goes into the line that is not exactly a key or an address.
import type { HostKeyType } from '@web/protocol';
import { addressOf, isServer, type Server } from './servers';

const KEY =
  /^(ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(?:256|384|521)) ([A-Za-z0-9+/]+={0,3})(?: [^\r\n]*)?$/;
/** Ours, whatever the relay says: it is how one finds the line again in `authorized_keys`. */
const COMMENT = 'lol-relay';

/** The key alone, to look for in a file: what stands behind it there may be another's word. */
export const bareKey = (sent: unknown): string | undefined => {
  const [, type, body] = (typeof sent === 'string' && KEY.exec(sent.trim())) || [];
  return type === undefined || body === undefined ? undefined : `${type} ${body}`;
};

/** The key in one line, or `undefined` for anything that is none. */
export const publicKeyLine = (sent: unknown): string | undefined => {
  const key = bareKey(sent);
  return key && `${key} ${COMMENT}`;
};

/** `cd` alone goes home, from wherever it is pasted. */
const write = (key: string): string =>
  `cd && mkdir -p .ssh && chmod 700 .ssh && echo '${key}' >> .ssh/authorized_keys && chmod 600 .ssh/authorized_keys`;

/**
 * Run on a server it prints that server's own host key, to compare with what the relay was shown:
 * all it has, when the relay did not say which.
 */
export const hostKeyCommand = (type: HostKeyType | undefined): string =>
  type === undefined
    ? 'cat /etc/ssh/ssh_host_*_key.pub | ssh-keygen -lf -'
    : `ssh-keygen -lf /etc/ssh/ssh_host_${type.toLowerCase()}_key.pub`;

/**
 * On the server itself when none is named, else from one's own machine over ssh, a line each.
 * `undefined` when the key or one of the addresses is not what it says: then there is no line.
 */
export const keyCommand = (sent: unknown, servers: readonly Server[]): string | undefined => {
  const key = publicKeyLine(sent);
  if (key === undefined || !servers.every(isServer)) return undefined;
  if (servers.length === 0) return write(key);
  return servers
    .map((server) => {
      const port = server.port === 22 ? '' : `-p ${server.port} `;
      return `ssh ${port}${addressOf({ ...server, port: 22 })} "${write(key)}"`;
    })
    .join('\n');
};
