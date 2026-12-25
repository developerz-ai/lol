import { refuse } from './problem';

/** A body as text, refused past `most` bytes: a server of somebody else decides its length. */
export const readBounded = async (response: Response, most: number): Promise<string> => {
  const parts: Uint8Array[] = [];
  let size = 0;
  for await (const part of response.body ?? []) {
    size += part.length;
    if (size > most) throw refuse('too_large', 'The answer is too large.');
    parts.push(part);
  }
  return Buffer.concat(parts).toString('utf8');
};
