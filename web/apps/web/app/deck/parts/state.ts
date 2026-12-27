// What a session's state means to a person.
import type { Session, SessionState } from '@web/protocol';

/** A question, a run that ended and was not looked at, or one only a person can move. */
export const needsYou = (session: Pick<Session, 'state' | 'unseen'>): boolean =>
  session.state === 'asking' || session.state === 'blocked' || session.unseen;

const RUNNING: ReadonlySet<SessionState> = new Set(['starting', 'working', 'asking', 'parked']);

/** Its work goes on, or will by itself. */
export const isRunning = (session: Pick<Session, 'state'>): boolean => RUNNING.has(session.state);

/** Something is going on there: a task's work, or a program in a terminal. */
export const isActive = (session: Pick<Session, 'state' | 'kind' | 'runs'>): boolean =>
  session.kind === 'shell' ? typeof session.runs === 'string' : isRunning(session);

const TAKES_PLACE: ReadonlySet<SessionState> = new Set([
  'starting',
  'idle',
  'working',
  'asking',
  'parked',
  'paused',
  'blocked',
  'stopped',
]);

/** Counts against `Box.limit`: a lol whose process is there. */
export const takesPlace = (session: Pick<Session, 'state' | 'kind' | 'external'>): boolean =>
  session.kind === 'lol' && !session.external && TAKES_PLACE.has(session.state);

/** The goal without the command it was typed with, on one line. */
export const goalOf = (session: Pick<Session, 'goal'>): string | null => {
  const words = session.goal
    ?.replace(/^\/(?:goal|feature|planx)\s+/, '')
    .replaceAll(/\s+/g, ' ')
    .trim();
  return words === undefined || words === '' ? null : words;
};

/** What a terminal is called: by the program that runs in it, at its prompt by its folder. */
export const terminalName = (shell: Pick<Session, 'runs' | 'name'>): string =>
  shell.runs ?? shell.name;
