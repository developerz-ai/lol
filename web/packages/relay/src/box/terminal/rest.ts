// What has come of a line whose end has not. Bytes are copied in once and the room doubles, so a
// line in a thousand pieces costs what it costs in one.

export interface Rest {
  readonly size: number;
  add(bytes: Uint8Array): void;
  /** All of it, for the caller to keep. What comes next begins anew. */
  take(): Uint8Array;
}

export const rest = (): Rest => {
  let room = new Uint8Array(0);
  let size = 0;
  return {
    get size() {
      return size;
    },
    add(bytes) {
      const next = size + bytes.length;
      if (next > room.length) {
        const wider = new Uint8Array(Math.max(next, room.length * 2));
        wider.set(room.subarray(0, size));
        room = wider;
      }
      room.set(bytes, size);
      size = next;
    },
    take() {
      const all = room.subarray(0, size);
      room = new Uint8Array(0);
      size = 0;
      return all;
    },
  };
};
