// What is to be said of a file as a whole, in lines of their own over its text: why something did not
// go through, that somebody else has written it meanwhile, that it can only be read, or is not all here.

import type { JSX } from '@solidjs/web';
import type { TextPart } from '@web/protocol';
import { Show } from 'solid-js';
import { Button } from '../../parts/button';
import { bytes } from '../../parts/format';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import styles from './file.module.scss';
import type { Held, Near } from './held';

export function Notes(props: {
  readonly held: Held;
  /** The text of somebody beside the one of the server is what is shown. */
  readonly isCompared: boolean;
  readonly onCompare: (isOn: boolean) => void;
  /** What was pressed goes, and the keys with it: they are wanted in the text. */
  readonly onPressed: () => void;
  /** The file is gone, and so is what was typed in it. */
  readonly onThrowAway: () => void;
  /** To the other end of a file that is here in part, which may take its time. */
  readonly onJump: (near: Near) => void;
  readonly jumping: Near | undefined;
}): JSX.Element {
  const t = useT();
  const partOf = ({ from, to, size }: TextPart): string => {
    const is = from === 0 ? 'first' : to >= size ? 'last' : 'middle';
    const [shown, all] = [bytes(t.locale, to - from), bytes(t.locale, size)];
    return t(`edit.part.${is}`, { shown, all });
  };
  const openTheirs = (): JSX.Element => (
    <Button
      small
      onClick={() => {
        void props.held.read(props.held.draft());
        props.onPressed();
      }}
    >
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
                  when={problem().code !== 'not_found' && props.held.known()}
                  fallback={
                    <>
                      <Show when={problem().code === 'not_found'}>
                        <Button
                          small
                          onClick={() => {
                            props.held.saveAnew();
                            props.onPressed();
                          }}
                        >
                          {t('edit.saveAnew')}
                        </Button>
                      </Show>
                      <Button small onClick={() => props.onThrowAway()}>
                        {t('deck.files.throwAway')}
                      </Button>
                    </>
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
      <Show when={props.held.part()}>
        {(part) => (
          <div class={styles.note}>
            <span class={styles.words}>{partOf(part())}</span>
            <span class={styles.ends}>
              <Button
                small
                title={t('edit.start')}
                keys="fileStart"
                busy={props.jumping === 1}
                onClick={() => props.onJump(1)}
              >
                {t('edit.start')}
              </Button>
              <Button
                small
                title={t('edit.end')}
                keys="fileEnd"
                busy={props.jumping === 'end'}
                onClick={() => props.onJump('end')}
              >
                {t('edit.end')}
              </Button>
            </span>
          </div>
        )}
      </Show>
      <Show when={props.held.isThere() && !props.held.part() && props.held.ends() === null}>
        <p class={styles.note}>{t('deck.files.mixed')}</p>
      </Show>
    </>
  );
}
