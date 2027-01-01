// What whoever runs the relay reads of a bad connection: when a server was lost, why, how long it
// had been there, and how long it was away. One line a change, and none for each try in between.
import type { Box, Millis } from '@web/protocol';

const MINUTE = 60_000;
const HOUR = 60 * MINUTE;

/** `40 s`, `34 min`, `5 h 20 min`. */
export const span = (ms: number): string => {
  if (ms < 2 * MINUTE) return `${Math.max(0, Math.round(ms / 1000))} s`;
  const minutes = Math.round(ms / MINUTE);
  if (ms < 2 * HOUR) return `${minutes} min`;
  return `${Math.floor(minutes / 60)} h ${minutes % 60} min`;
};

/** Hears every change of one server and tells those of its connection. */
export const wayOf = (
  login: () => string,
  log: (line: string) => void,
  now: () => Millis,
): ((box: Pick<Box, 'name' | 'state' | 'why'>) => void) => {
  let was: 'up' | 'down' | null = null;
  let why: string | undefined;
  let since = now();
  return (box) => {
    const is = { online: 'up', offline: 'down', refused: 'down' }[box.state as string];
    // Between the two: it is on its way, is set up, or is new and waits for a yes to its key.
    if ((is !== 'up' && is !== 'down') || box.why?.isFirst) return;
    if (is === was && (is === 'up' || box.why?.code === why)) return;
    const lasted = span(now() - since);
    const who = `${login()}: ${box.name}`;
    if (is === 'up') log(`${who} is online, after ${lasted}`);
    else {
      const how = box.state === 'refused' ? 'lets nobody in' : 'is offline';
      const before = was === 'up' ? `, was online for ${lasted}` : '';
      log(`${who} ${how}${before}: ${box.why?.message ?? 'no reason is known'}`);
    }
    if (is !== was) since = now();
    was = is;
    why = box.why?.code;
  };
};
