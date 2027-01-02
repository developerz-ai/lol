// The one line to lol: a goal or a message when it is free, a word to its work when not. Files go
// along as `@path`, `/` offers its commands, Escape stops it.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconArrowUp } from '@ultimat3/ui/icons/arrow-up';
import { iconPaperclip } from '@ultimat3/ui/icons/paperclip';
import { iconSquare } from '@ultimat3/ui/icons/square';
import { iconX } from '@ultimat3/ui/icons/x';
import { createMemo, createSignal, createUniqueId, For, onCleanup, Show } from 'solid-js';
import { Button, IconButton } from '../parts/button';
import { percent } from '../parts/format';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import { useActions } from './actions';
import {
  type As,
  type Draft,
  lineOf,
  readDraft,
  situationOf,
  together,
  usualAs,
  withPath,
  writeDraft,
} from './compose';
import styles from './composer.module.scss';
import { useSession } from './feed-context';
import { OfferList, offerId } from './offer-list';
import { type Model, meantBy, type Offer, offered, wantsModels } from './offers';
import { fieldOf, onWay, sayOn } from './on-way';
import { type Upload, uploadsOf } from './uploads';

export interface ComposerHandle {
  /** For a goal: the cursor behind what stands in the field. */
  compose(): void;
  add(files: readonly File[]): void;
}

export interface ComposerProps {
  readonly ref: (handle: ComposerHandle) => void;
  /** Rejects when the line did not reach lol; it is then back in the field. */
  readonly onSend: (line: string) => Promise<void>;
}

const stored = (): Storage => localStorage;

/** With a finger Enter is a new line and a button sends. */
const byFinger = (): boolean => matchMedia('(pointer: coarse)').matches;

/** What stands over the field, until it is put away. */
const Chip = (props: {
  readonly words: string;
  readonly name: string;
  readonly isBad?: boolean;
  readonly children?: JSX.Element;
  readonly onDrop: () => void;
}): JSX.Element => {
  const t = useT();
  return (
    <li class={[styles.file, { [styles.bad ?? '']: props.isBad === true }] as string[]}>
      <span class={styles.fileName} title={props.words}>
        {props.words}
      </span>
      {props.children}
      <IconButton
        small
        icon={iconX}
        label={t('session.compose.cancel', { name: props.name })}
        onClick={() => props.onDrop()}
      />
    </li>
  );
};

export function Composer(props: ComposerProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const actions = useActions();
  const { id, session } = useSession();
  const listId = createUniqueId();
  const kept = readDraft(stored, id);
  // What an earlier page has sent and had no answer to. Of a line of this one the answer comes yet.
  const unsure = kept.sent.filter((line) => !onWay(id).includes(line));
  const first = together([...unsure, kept.text]);
  const [text, setText] = createSignal(first.text);
  // Beside the signal, which is written later.
  let unsaid = first.apart;
  const [apart, setApart] = createSignal(unsaid);
  const [chosen, setChosen] = createSignal<As | undefined>(kept.as);
  const [at, setAt] = createSignal(0);
  const [shut, setShut] = createSignal(false);
  let field: HTMLTextAreaElement | undefined;
  let picker: HTMLInputElement | undefined;

  const situation = createMemo(() => situationOf(session()));
  const as = (): As => chosen() ?? usualAs(situation());
  const [models, setModels] = createSignal<readonly Model[] | undefined>();
  const offers = createMemo(() => (shut() ? [] : offered(text(), models() ?? [])));
  const marked = (): Offer | undefined => offers()[Math.min(at(), offers().length - 1)];

  const keep = (next: string, nextAs: As | undefined): void =>
    writeDraft(stored, id, { text: next, as: nextAs, sent: [...unsaid, ...onWay(id)] });
  const type = (next: string): void => {
    setText(next);
    setAt(0);
    setShut(false);
    keep(next, chosen());
    if (wantsModels(next) && models() === undefined) void readModels();
  };
  const readModels = async (): Promise<void> => {
    // Asked once: a list that does not come is no reason to ask with every letter.
    setModels([]);
    try {
      setModels(await deck.call(id, 'provider.models', {}));
    } catch (error) {
      toast.fail(error);
    }
  };
  /** The field has what was written when the signal is; the cursor goes behind it then. */
  const toEnd = (): void =>
    queueMicrotask(() => {
      field?.focus();
      field?.setSelectionRange(field.value.length, field.value.length);
    });
  const write = (next: string): void => {
    type(next);
    toEnd();
  };
  const choose = (next: As): void => {
    setChosen(next);
    keep(text(), next);
  };

  const uploads = uploadsOf(deck, id, toast.fail);
  onCleanup(
    uploads.into((path) => {
      // Read from the field: several may end in one turn, before a signal is written.
      const next = withPath(field?.value ?? '', path);
      if (field !== undefined) field.value = next;
      type(next);
    }),
  );

  let isGone = false;
  const typed = (): string => field?.value ?? '';
  const leaveApart = (lines: readonly string[]): void => {
    unsaid = lines;
    setApart(lines);
  };
  /** Those that were refused go before what was typed since: that is the reader's. */
  const ended = (refused: readonly string[]): void => {
    // Of one who is gone: as it was left, maybe by another who was here after them.
    const since: Draft = isGone ? readDraft(stored, id) : { text: typed(), as: chosen() };
    if (isGone) unsaid = unsaid.filter((line) => since.sent?.includes(line));
    if (refused.length === 0) {
      // What is written since keeps what was chosen for it.
      const next = since.text === '' ? undefined : since.as;
      setChosen(next);
      keep(since.text, next);
      return;
    }
    const next = together([...refused, since.text]);
    leaveApart([...unsaid, ...next.apart]);
    type(next.text);
    keep(next.text, since.as);
  };
  const leave = fieldOf(id, ended);
  onCleanup(() => {
    isGone = true;
    leave();
  });

  const say = async (line: string): Promise<void> => {
    const said = sayOn(id, line, () => props.onSend(line), ended);
    keep(typed(), chosen());
    await said.catch(toast.fail);
  };
  const drop = (line: string): void => {
    leaveApart(unsaid.toSpliced(unsaid.indexOf(line), 1));
    keep(typed(), chosen());
  };
  const send = async (): Promise<void> => {
    const line = lineOf(field?.value ?? '', as(), situation());
    if (line === '' || uploads.busy()) return;
    const meant = meantBy(line);
    if (meant === 'word') {
      write(`${line} `);
      return;
    }
    type('');
    if (field !== undefined) field.value = '';
    if (meant === 'close') {
      actions.close();
      return;
    }
    if (meant === 'terminal') {
      toast.say(t('session.compose.onTerminal', { command: line }), {
        label: t('session.compose.toTerminal'),
        run: actions.terminal,
      });
      return;
    }
    await say(line);
  };

  const take = (offer: Offer | undefined): void => {
    if (offer === undefined) return;
    write(offer.line);
    if (offer.is === 'command') {
      // One that takes nothing stands there whole, and is sent by hand.
      if (!offer.line.endsWith(' ')) setShut(true);
      return;
    }
    if (field !== undefined) field.value = offer.line;
    void send();
  };

  /** What the list under `/` does with a key; false: it is the field's. */
  const listKey = (key: string): boolean => {
    const all = offers().length;
    if (all === 0) return false;
    if (key === 'ArrowDown') setAt((was) => (was + 1) % all);
    else if (key === 'ArrowUp') setAt((was) => (was - 1 + all) % all);
    else if (key === 'Tab') take(marked());
    else if (key === 'Escape') setShut(true);
    else if (key === 'Enter') {
      if (text() === marked()?.line) return false;
      take(marked());
    } else return false;
    return true;
  };

  const onKeyDown = (event: KeyboardEvent): void => {
    if (event.isComposing) return;
    if (listKey(event.key)) {
      event.preventDefault();
      // Here Escape closes the list, and stops nothing.
      event.stopPropagation();
      return;
    }
    if (
      event.key !== 'Enter' ||
      event.shiftKey ||
      (byFinger() && !event.ctrlKey && !event.metaKey)
    ) {
      return;
    }
    event.preventDefault();
    void send();
  };

  const holds = (): string => {
    if (session().state === 'asking') return t('session.compose.answer');
    if (situation() === 'running') return t('session.compose.running');
    return as() === 'goal' ? t('session.compose.goal') : t('session.compose.message');
  };
  const hint = (): string => {
    switch (situation()) {
      case 'running':
        if (session().state === 'asking') return t('session.compose.hintAsking');
        return t('session.compose.hintRunning');
      case 'paused':
        return as() === 'goal' ? t('session.compose.hintGoal') : t('session.compose.hintPaused');
      case 'ended':
        return t('session.compose.hintEnded');
      case 'free':
        return as() === 'goal' ? t('session.compose.hintGoal') : t('session.compose.hintMessage');
    }
  };

  const fileSays = ({ why, name, sent, size }: Upload): string => {
    if (why !== undefined) return `${name}: ${why.message}`;
    const part = percent(t.locale, size === 0 ? 0 : (sent / size) * 100);
    return t('session.compose.uploading', { name, percent: part });
  };

  props.ref({
    compose: () => {
      choose('goal');
      toEnd();
    },
    add: (files) => uploads.add(files),
  });

  return (
    // A notice rests above it: under one lie Stop and what the line is sent as.
    <div class={styles.composer} data-edge-bar>
      <div class={styles.box}>
        <Show when={offers().length > 0}>
          <OfferList id={listId} offers={offers()} marked={marked()} onTake={take} />
        </Show>
        <Show when={uploads.all().length + apart().length > 0}>
          <ul class={styles.files}>
            <For each={apart()}>
              {(line) => (
                <Chip
                  words={t('session.compose.unsure', { line })}
                  name={line}
                  onDrop={() => drop(line)}
                >
                  <Button
                    small
                    kind="quiet"
                    onClick={() => {
                      drop(line);
                      void say(line);
                    }}
                  >
                    {t('session.compose.sendAgain')}
                  </Button>
                </Chip>
              )}
            </For>
            <For each={uploads.all()} keyed={(file) => file.id}>
              {(file) => (
                <Chip
                  words={fileSays(file())}
                  name={file().name}
                  isBad={file().why !== undefined}
                  onDrop={() => uploads.drop(file().id)}
                />
              )}
            </For>
          </ul>
        </Show>
        <textarea
          ref={(el) => {
            field = el;
            // Not `onKeyDown`: Solid hears that at the document, after the view around the field,
            // which would stop lol with an Escape that was for the list.
            el.addEventListener('keydown', onKeyDown);
          }}
          class={styles.field}
          data-kept
          rows={1}
          value={text()}
          placeholder={holds()}
          aria-label={t('session.compose.label')}
          aria-autocomplete="list"
          aria-controls={offers().length > 0 ? listId : undefined}
          aria-activedescendant={((it) => (it === undefined ? undefined : offerId(listId, it)))(
            marked(),
          )}
          enterkeyhint={byFinger() ? 'enter' : 'send'}
          onInput={(event) => type(event.currentTarget.value)}
          onPaste={(event) => {
            const files = [...(event.clipboardData?.files ?? [])];
            if (files.length === 0) return;
            event.preventDefault();
            uploads.add(files);
          }}
        />
        <div class={styles.bar}>
          <input
            ref={(el) => {
              picker = el;
            }}
            type="file"
            multiple
            hidden
            onChange={(event) => {
              uploads.add([...(event.currentTarget.files ?? [])]);
              event.currentTarget.value = '';
            }}
          />
          <IconButton
            small
            icon={iconPaperclip}
            label={t('session.compose.attach')}
            onClick={() => picker?.click()}
          />
          <Show when={situation() !== 'running' && situation() !== 'ended'}>
            <fieldset class={styles.as} aria-label={t('session.compose.as')}>
              <For each={['goal', 'message'] as const}>
                {(each) => (
                  <button
                    type="button"
                    class={styles.way}
                    aria-pressed={as() === each ? 'true' : 'false'}
                    onClick={() => {
                      choose(each);
                      field?.focus();
                    }}
                  >
                    {each === 'goal' ? t('session.compose.asGoal') : t('session.compose.asMessage')}
                  </button>
                )}
              </For>
            </fieldset>
          </Show>
          <span class={styles.hint}>{hint()}</span>
          <Show when={['working', 'asking', 'parked'].includes(session().state)}>
            <button
              type="button"
              class={styles.stop}
              title={t('session.compose.stopTitle')}
              onClick={() => {
                actions.stop();
                // The button goes with the work, and the next words are for lol.
                if (!byFinger()) field?.focus();
              }}
            >
              <Icon glyph={iconSquare} />
              {t('session.compose.stop')}
            </button>
          </Show>
          <button
            type="button"
            class={styles.send}
            aria-label={t('session.compose.send')}
            title={t('session.compose.send')}
            disabled={text().trim() === '' || uploads.busy()}
            onClick={() => void send()}
          >
            <Icon glyph={iconArrowUp} />
          </button>
        </div>
      </div>
    </div>
  );
}
