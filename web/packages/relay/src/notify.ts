// A push message through the hub, for a session that needs its member while no page looks at it.
import type { Box, Session, SessionState } from '@web/protocol';

export interface Notice {
  readonly title: string;
  readonly body: string;
  /** The hub makes the link, and a newer message about the same session replaces the older one. */
  readonly session: string;
}

/** The token is no good any more: forget it. */
export type Sent = 'sent' | 'refused' | 'dropped';

export interface Notifier {
  send(uid: string, token: string, notice: Notice): Promise<Sent>;
}

const WORDS: Partial<Record<SessionState, string>> = {
  asking: 'a question for you',
  done: 'done',
  blocked: 'it cannot go on without you',
  stopped: 'stopped',
};

export const needsYou = (state: SessionState): boolean => WORDS[state] !== undefined;

const lasted = (millis: number): string => {
  const minutes = Math.max(1, Math.round(millis / 60_000));
  const hours = Math.floor(minutes / 60);
  return hours === 0 ? `${minutes} min` : `${hours} h ${minutes % 60} min`;
};

/** As GitHub allows an owner: without a dot, so that no address of a server passes for one. */
const REPO = /^[A-Za-z0-9][A-Za-z0-9-]*\/[A-Za-z0-9._-]+/;

/**
 * What a lol is called that somebody runs in a terminal: its repo, or no name. A terminal can be in
 * any folder, and the path of one may name a server, as that of a mounted one does.
 */
const placeOf = ({ dir, name }: Session): string =>
  (dir.endsWith(`/workspace/${name}`) ? REPO.exec(name)?.[0] : undefined) ?? 'lol';

/**
 * No word of the agent and no server address: the hub sees neither (docs/idea/19-web.md). A box
 * that has only its address as a name is left out.
 */
export const noticeOf = (session: Session, box: Box): Notice => {
  const prs = session.prs.length;
  const parts = [
    box.name === box.host ? null : box.name,
    prs === 0 ? null : prs === 1 ? '1 pull request' : `${prs} pull requests`,
    // Since when a lol has worked in somebody's own terminal is not known.
    session.kind === 'shell' ? null : lasted(session.changedAt - session.startedAt),
  ];
  return {
    title: `${session.kind === 'shell' ? placeOf(session) : session.name}: ${WORDS[session.state] ?? session.state}`,
    body: parts.filter((part) => part !== null).join(' · '),
    session: session.id,
  };
};

const TRIES = 3;
const PAUSE = 5_000;
const LONGEST_PAUSE = 5 * 60_000;
/** On their way at once for one member; one more is dropped, the page shows the same. */
const MOST = 20;

export interface NotifierOptions {
  readonly hub: string;
  readonly fetch?: (url: string, init: RequestInit) => Promise<Response>;
  readonly sleep?: (millis: number) => Promise<void>;
  readonly log?: (line: string) => void;
}

export const hubNotifier = (options: NotifierOptions): Notifier => {
  const get = options.fetch ?? fetch;
  const sleep = options.sleep ?? ((millis) => Bun.sleep(millis));
  /** By member: what the hub holds up for one takes nothing from the others. */
  const busy = new Map<string, number>();

  const attempt = async (token: string, notice: Notice): Promise<Sent | number> => {
    try {
      const response = await get(`${options.hub}/api/notify`, {
        method: 'POST',
        headers: { authorization: `Bearer ${token}`, 'content-type': 'application/json' },
        body: JSON.stringify(notice),
        signal: AbortSignal.timeout(10_000),
        redirect: 'error',
      });
      await response.body?.cancel();
      if (response.ok) return 'sent';
      if (response.status === 401) return 'refused';
      if (response.status !== 429 && response.status < 500) return 'dropped';
      const after = Number(response.headers.get('retry-after'));
      return after > 0 ? Math.min(LONGEST_PAUSE, after * 1000) : PAUSE;
    } catch {
      return PAUSE; // the hub does not answer: asked again below, and given up after the last try
    }
  };

  return {
    async send(uid, token, notice) {
      const before = busy.get(uid) ?? 0;
      if (before >= MOST) return 'dropped';
      busy.set(uid, before + 1);
      try {
        for (let tried = 1; ; tried += 1) {
          const result = await attempt(token, notice);
          if (typeof result === 'string') return result;
          if (tried === TRIES) break;
          await sleep(result * tried);
        }
        options.log?.('a push message was given up: the hub does not take it');
        return 'dropped';
      } finally {
        const left = (busy.get(uid) ?? 1) - 1;
        if (left > 0) busy.set(uid, left);
        else busy.delete(uid);
      }
    },
  };
};
