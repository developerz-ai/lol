// Keys and tokens at rest: AES-256-GCM under one secret of the relay.
import { createCipheriv, createDecipheriv, hkdfSync, randomBytes } from 'node:crypto';
import { defineError } from '@ultimat3/core/page';

export const Unsealable = defineError({
  code: 'X_LOL_SECRET_WRONG',
  title: 'the relay cannot read what it stored',
  offSocket: true,
  cause: 'a stored key was sealed with another RELAY_SECRET',
  fix: 'start the relay with the RELAY_SECRET (or the /data/secret) this /data was made with',
});

const VERSION = 1;
const IV = 12;
const TAG = 16;

export interface Seal {
  /** `place` names the row it is for: a sealed value moved to another row does not open. */
  seal(place: string, text: string): Uint8Array;
  open(place: string, sealed: Uint8Array): string;
}

export const sealWith = (secret: string): Seal => {
  const key = Buffer.from(hkdfSync('sha256', secret, 'lol-relay', 'rows', 32));
  return {
    seal(place, text) {
      const iv = randomBytes(IV);
      const cipher = createCipheriv('aes-256-gcm', key, iv).setAAD(Buffer.from(place));
      const body = Buffer.concat([cipher.update(text, 'utf8'), cipher.final()]);
      return Buffer.concat([Buffer.of(VERSION), iv, cipher.getAuthTag(), body]);
    },
    open(place, sealed) {
      const bytes = Buffer.from(sealed);
      if (bytes.length < 1 + IV + TAG || bytes[0] !== VERSION) throw new Unsealable();
      const decipher = createDecipheriv('aes-256-gcm', key, bytes.subarray(1, 1 + IV))
        .setAAD(Buffer.from(place))
        .setAuthTag(bytes.subarray(1 + IV, 1 + IV + TAG));
      try {
        const body = bytes.subarray(1 + IV + TAG);
        return Buffer.concat([decipher.update(body), decipher.final()]).toString('utf8');
      } catch (thrown) {
        throw new Unsealable(undefined, { sourceError: thrown });
      }
    },
  };
};
