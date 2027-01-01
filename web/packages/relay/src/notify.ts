// A push message through the hub, for a session that needs its member while no page looks at it.
import {
  type Box,
  NOTICE_AGAIN,
  NOTICE_TITLE_MOST,
  type Session,
  type SessionState,
} from '@web/protocol';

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

/**
 * A lol that somebody runs in a terminal goes by no name: a terminal can be in any folder, and the
 * path of one may name a server, as that of a mounted one does.
 */
const nameOf = ({ kind, name }: Session): string => (kind === 'shell' ? 'lol' : name);

/** In letters, so that none is cut in two. The end of a folder says which of several it is. */
const withoutMiddle = (name: string, most: number): string => {
  const letters = [...name];
  if (letters.length <= most) return name;
  const end = Math.floor((most - 1) / 2);
  return `${letters.slice(0, most - 1 - end).join('')}…${letters.slice(-end).join('')}`;
};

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
  const words = `: ${WORDS[session.state] ?? session.state}`;
  return {
    title: withoutMiddle(nameOf(session), NOTICE_TITLE_MOST - words.length) + words,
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

/** How a try ended, or how long to wait before the next one. */
type Tried =
  | { readonly end: 'sent' }
  | { readonly end: 'refused' | 'dropped'; readonly why: string }
  | {
      readonly pause: number;
      readonly why: string;
      /** Some of the devices may have it: the hub fails as a whole when one of them cannot be reached. */
      readonly isOut: boolean;
    };

export const hubNotifier = (options: NotifierOptions): Notifier => {
  const get = options.fetch ?? fetch;
  const sleep = options.sleep ?? ((millis) => Bun.sleep(millis));
  /** By member: what the hub holds up for one takes nothing from the others. */
  const busy = new Map<string, number>();

  const attempt = async (token: string, notice: Notice, again: boolean): Promise<Tried> => {
    try {
      const response = await get(`${options.hub}/api/notify`, {
        method: 'POST',
        headers: {
          authorization: `Bearer ${token}`,
          'content-type': 'application/json',
          ...(again ? { [NOTICE_AGAIN]: '1' } : {}),
        },
        body: JSON.stringify(notice),
        signal: AbortSignal.timeout(10_000),
        redirect: 'error',
      });
      await response.body?.cancel();
      const { ok, status } = response;
      if (ok) return { end: 'sent' };
      if (status === 401)
        return { end: 'refused', why: 'the hub does not know its token any more' };
      const why = `the hub answered ${status}`;
      if (status !== 429 && status < 500) return { end: 'dropped', why };
      const after = Number(response.headers.get('retry-after'));
      const pause = after > 0 ? Math.min(LONGEST_PAUSE, after * 1000) : PAUSE;
      return { pause, why, isOut: status !== 429 };
    } catch (thrown) {
      const isLate = thrown instanceof DOMException && thrown.name === 'TimeoutError';
      return { pause: PAUSE, why: 'the hub does not answer', isOut: isLate };
    }
  };

  return {
    async send(uid, token, notice) {
      const lost = <T extends Sent>(end: T, why: string): T => {
        options.log?.(`${uid}: a push message was not sent: ${why}`);
        return end;
      };
      const before = busy.get(uid) ?? 0;
      if (before >= MOST) return lost('dropped', `${MOST} are on their way already`);
      busy.set(uid, before + 1);
      try {
        let again = false;
        for (let tried = 1; ; tried += 1) {
          const result = await attempt(token, notice, again);
          if ('end' in result) return result.end === 'sent' ? 'sent' : lost(result.end, result.why);
          if (tried === TRIES) return lost('dropped', result.why);
          again ||= result.isOut;
          await sleep(result.pause * tried);
        }
      } finally {
        const left = (busy.get(uid) ?? 1) - 1;
        if (left > 0) busy.set(uid, left);
        else busy.delete(uid);
      }
    },
  };
};
