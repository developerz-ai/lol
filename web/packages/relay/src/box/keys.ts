// The member's SSH key: made here, or brought and stripped of its passphrase.
import type { ParsedKey } from 'ssh2';
import { utils } from 'ssh2';
import { refuse } from '../problem';
import type { KeyPair } from './port';
import { fingerprintOf } from './ssh/connect';

const field = (bytes: Buffer): Buffer => {
  const head = Buffer.alloc(4);
  head.writeUInt32BE(bytes.length);
  return Buffer.concat([head, bytes]);
};
const word = (text: string): Buffer => field(Buffer.from(text));

/**
 * An ed25519 key as OpenSSH writes it, without a passphrase. ssh2 gives it back only as PKCS #8,
 * which it does not read itself.
 */
const openssh = (key: ParsedKey): string => {
  const der = Buffer.from(key.getPrivatePEM().replace(/-----[^-]+-----|\s/g, ''), 'base64');
  const blob = key.getPublicSSH();
  const [seed, open] = [der.subarray(der.length - 32), blob.subarray(blob.length - 32)];
  const check = Buffer.from(crypto.getRandomValues(new Uint8Array(4)));
  const secret = Buffer.concat([
    check,
    check,
    word('ssh-ed25519'),
    field(open),
    field(Buffer.concat([seed, open])),
    word(key.comment ?? ''),
  ]);
  const padding = Buffer.from(
    Array.from({ length: 8 - (secret.length % 8 || 8) }, (_, i) => i + 1),
  );
  const body = Buffer.concat([
    Buffer.from('openssh-key-v1\0'),
    word('none'),
    word('none'),
    word(''),
    Buffer.from([0, 0, 0, 1]),
    field(blob),
    field(Buffer.concat([secret, padding])),
  ]).toString('base64');
  const kind = 'OPENSSH PRIVATE KEY';
  return `-----BEGIN ${kind}-----\n${body.replace(/.{1,70}/g, '$&\n')}-----END ${kind}-----\n`;
};

const pairOf = (key: ParsedKey, privateKey: string, source: KeyPair['source']): KeyPair => {
  const blob = key.getPublicSSH();
  return {
    publicKey: `${key.type} ${blob.toString('base64')} lol`,
    fingerprint: fingerprintOf(blob),
    source,
    privateKey,
  };
};

const parsed = (text: string, passphrase?: string): ParsedKey => {
  const key = utils.parseKey(text, passphrase);
  if (key instanceof Error) throw key;
  // A key with a certificate comes as a list: the key is the first.
  return Array.isArray(key) ? (key[0] as ParsedKey) : key;
};

export const makeKey = async (): Promise<KeyPair> => {
  const pair = utils.generateKeyPairSync('ed25519', { comment: 'lol' });
  return pairOf(parsed(pair.private), pair.private, 'made');
};

export const readKey = async (text: string, passphrase?: string): Promise<KeyPair> => {
  // Pasted text loses its last line end, or gets those of Windows.
  const whole = `${text.trim().replaceAll('\r\n', '\n')}\n`;
  let key: ParsedKey;
  try {
    key = parsed(whole, passphrase);
  } catch (error) {
    const why = error instanceof Error ? error.message : '';
    if (/no passphrase/i.test(why)) {
      throw refuse('invalid', 'This key has a passphrase. Type it too.');
    }
    if (passphrase !== undefined && /bad passphrase|integrity|decrypt/i.test(why)) {
      throw refuse('invalid', 'The passphrase does not open this key.');
    }
    throw refuse(
      'invalid',
      'This is no private SSH key.',
      'Paste the whole file, from the BEGIN line to the END line.',
    );
  }
  if (!key.isPrivateKey()) {
    throw refuse(
      'invalid',
      'This is the public half.',
      'Paste the private key: the file without .pub.',
    );
  }
  return pairOf(key, key.type === 'ssh-ed25519' ? openssh(key) : key.getPrivatePEM(), 'brought');
};

/** Two texts of one key: what stands after it is only a comment. */
export const sameKey = (one: string, other: string): boolean =>
  one.split(' ', 2).join(' ') === other.split(' ', 2).join(' ');
