// What the samples are put together from.

export type Bytes = Uint8Array<ArrayBuffer>;

export const bytesOf = (text: string): Bytes => new TextEncoder().encode(text);

export const joined = (...parts: readonly Uint8Array[]): Bytes => {
  const out = new Uint8Array(parts.reduce((sum, { length }) => sum + length, 0));
  let at = 0;
  for (const part of parts) {
    out.set(part, at);
    at += part.length;
  }
  return out;
};

export const number32 = (value: number, isLittle: boolean): Bytes => {
  const out = new Uint8Array(4);
  new DataView(out.buffer).setUint32(0, value, isLittle);
  return out;
};
