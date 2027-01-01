// What is to be said of a file as a whole, in lines of their own over its text: why something did not
// go through, that somebody else has written it meanwhile, that it can only be read.

import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import { Button } from '../../parts/button';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import styles from './file.module.scss';
import type { Held } from './held';

export function Notes(props: {
  readonly held: Held;
  /** The text of somebody beside the one of the server is what is shown. */
  readonly isCompared: boolean;
  readonly onCompare: (isOn: boolean) => void;
  /** The file is gone, and so is what was typed in it. */
  readonly onThrowAway: () => void;
}): JSX.Element {
  const t = useT();
  const openTheirs = (): JSX.Element => (
    <Button small onClick={() => void props.held.read(props.held.draft())}>
      {t('deck.files.anew')}
    </Button>
  );
  const compare = (): JSX.Element => (
    <Button small onClick={() => props.onCompare(true)}>
      {t('edit.difference')}
    </Button>
  );
  return (
    <>
      <Show when={props.held.why()}>
        {(problem) => (
          <Trouble
            problem={problem()}
            action={
              <Show when={props.held.draft()}>
                <Show
                  when={props.held.known()}
                  fallback={
                    <Button small onClick={() => props.onThrowAway()}>
                      {t('deck.files.throwAway')}
                    </Button>
                  }
                >
                  <Show when={problem().code === 'changed'}>
                    {compare()}
                    {openTheirs()}
                  </Show>
                </Show>
              </Show>
            }
          />
        )}
      </Show>
      <Show when={props.held.isBehind() && props.held.why()?.code !== 'changed'}>
        <div class={styles.note}>
          <span class={styles.words} role="status">
            {t('edit.changed')}
          </span>
          <Show when={props.isCompared} fallback={compare()}>
            <Button small onClick={() => props.onCompare(false)}>
              {t('edit.back')}
            </Button>
            <Button
              small
              onClick={() => {
                props.held.keepMine();
                props.onCompare(false);
              }}
            >
              {t('edit.keepMine')}
            </Button>
          </Show>
          {openTheirs()}
        </div>
      </Show>
      <Show when={props.held.isThere() && props.held.ends() === null}>
        <p class={styles.note}>{t('deck.files.mixed')}</p>
      </Show>
    </>
  );
}
