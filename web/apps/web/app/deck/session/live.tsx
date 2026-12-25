// The last line of a transcript that goes on: what lol does this moment, and since when.
import type { JSX } from '@solidjs/web';
import { createMemo, Show } from 'solid-js';
import { duration } from '../parts/format';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { ToolCall } from './blocks';
import { CallWords } from './burst';
import { useFeed, useNow, useSession } from './feed-context';
import styles from './live.module.scss';

/** Shorter than this it is only a flicker. */
const SAID_FROM_S = 3;

export function Live(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { feed } = useSession();
  const now = useNow();
  const lastAt = useFeed(feed, (each) => each.transcript().lastAt());
  const call = (): ToolCall | undefined => {
    const { doing } = now();
    return doing === null || doing === 'writing' ? undefined : doing;
  };
  const since = createMemo((): string => {
    const from = call()?.at ?? lastAt();
    if (from === null) return '';
    // The server's clock and this one need not agree.
    const seconds = Math.floor((deck.now() - from) / 1000);
    return seconds < SAID_FROM_S ? '' : duration(t.locale, seconds);
  });
  const words = (): string => {
    if (now().doing === 'writing') return t('session.now.writing');
    const agents = now().agents.length;
    return agents > 0 ? t('session.now.agents', { count: agents }) : t('session.now.thinking');
  };
  return (
    <p class={styles.live}>
      <span class={styles.words}>
        <Show when={call()} fallback={words()}>
          {(it) => <CallWords call={it()} now />}
        </Show>
      </span>
      <span class={styles.since}>{since()}</span>
    </p>
  );
}
