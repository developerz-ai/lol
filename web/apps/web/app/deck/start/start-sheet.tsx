// A new task in as few steps as there can be: what to do, and Start. The server and the folder
// are chosen already, and each is one tap away from another.
import type { JSX } from '@solidjs/web';
import type { Dir, Input, Problem } from '@web/protocol';
import { createEffect, createMemo, createSignal, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import type { Place } from '../nav/place';
import { stays } from '../nav/stays';
import { Button } from '../parts/button';
import { Empty } from '../parts/empty';
import { Choice, SelectField } from '../parts/field';
import { percent } from '../parts/format';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { type As, lineOf, readDraft, writeDraft } from '../session/compose';
import { modelName } from '../session/words';
import { PushSwitch } from '../setup/push-switch';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { FolderField } from './folder-field';
import {
  type BoxLoad,
  byFreedom,
  firstTarget,
  loadOf,
  nameOf,
  readLast,
  type Target,
  writeLast,
} from './pick';
import styles from './start-sheet.module.scss';

export interface StartSheetProps {
  readonly box?: DeckId | undefined;
  /** Absolute, as `Dir.path`. */
  readonly dir?: string | undefined;
  /** In place of the draft, which stays for the next time. */
  readonly text?: string | undefined;
  readonly onClose: () => void;
}

type How = As | 'shell';

/** What was typed here and not started, through a closed sheet. */
const DRAFT = 'new';
const HOME: Dir = { path: '~', name: '~', branch: null, usedAt: 0 };

export function StartSheet(props: StartSheetProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const toast = useToast();
  const last = readLast(() => localStorage);
  const kept = readDraft(() => localStorage, DRAFT);

  const [text, setText] = createSignal(props.text ?? kept.text);
  const [how, setHow] = createSignal<How>(props.text === undefined ? (kept.as ?? 'goal') : 'goal');
  const [picked, setPicked] = createSignal<DeckId | undefined>();
  const [chosen, setChosen] = createSignal<readonly Target[]>([]);
  /** The folder chosen by hand here, by its name: it goes along to another server. */
  let byHand: string | undefined;
  const [dirs, setDirs] = createSignal<readonly Dir[] | undefined>();
  const [models, setModels] = createSignal<
    readonly { readonly ref: string; readonly name: string }[] | undefined
  >();
  const [model, setModel] = createSignal(last.model ?? '');
  const [busy, setBusy] = createSignal(false);
  const [trouble, setTrouble] = createSignal<Problem | undefined>();

  const loads = createMemo((): readonly BoxLoad[] => {
    const sessions = deck
      .sessionIds()
      .map((id) => deck.session(id))
      .filter((session) => session !== undefined);
    const boxes = deck
      .boxIds()
      .map((id) => deck.box(id))
      .filter((box) => box !== undefined)
      // One that somebody opened this sheet from is offered, whatever its state: it says why not.
      .filter(({ id, state }) => state === 'online' || id === props.box || id === picked());
    return byFreedom(boxes.map((box) => loadOf(box, sessions, deck.vitals(box.id))));
  });
  /** Chosen once, when there is something to choose from: it does not change under the hand. */
  const usual = createMemo((before: DeckId | undefined): DeckId | undefined => {
    if (before !== undefined && loads().some(({ box }) => box.id === before)) return before;
    const asked = loads().find(({ box }) => box.id === props.box);
    const again = loads().find(({ box, hasPlace }) => box.id === last.box && hasPlace);
    return (asked ?? again ?? loads()[0])?.box.id;
  });
  const boxId = (): DeckId | undefined => picked() ?? usual();
  const load = createMemo(() => loads().find(({ box }) => box.id === boxId()));
  const online = (): boolean => load()?.box.state === 'online';
  /** Where it would start at once. */
  const elsewhere = createMemo(() => {
    const here = load();
    if (here === undefined || here.hasPlace) return undefined;
    return loads().find(({ box, hasPlace }) => hasPlace && box.state === 'online');
  });

  /** Chosen without asking the server: it told before where work was started there. */
  const guess = (box: DeckId): readonly Target[] => {
    const recent = deck.box(box)?.recent ?? [];
    const dir =
      byHand !== undefined
        ? recent.find(({ name }) => name === byHand)
        : props.dir !== undefined
          ? recent.find(({ path }) => path === props.dir)
          : recent[0];
    return dir === undefined ? [] : [{ is: 'dir', dir: { ...dir, branch: null, usedAt: 0 } }];
  };
  const readDirs = async (box: DeckId): Promise<void> => {
    try {
      const found = await deck.call(box, 'box.dirs', { box });
      if (boxId() !== box) return;
      setDirs(found);
      const asked = props.dir ?? deck.box(box)?.recent?.[0]?.path;
      const first =
        byHand === undefined
          ? firstTarget(found, asked, last.folder)
          : firstTarget(found, undefined, byHand);
      setChosen(first === undefined ? [] : [first]);
    } catch (error) {
      if (boxId() !== box) return;
      setDirs([]);
      setTrouble(problemOf(error));
    }
  };
  // Another one, and not only looked at again: what was chosen stays while the relay talks.
  const asked = createMemo(() => (online() ? boxId() : undefined));
  createEffect(asked, (box) => {
    if (box === undefined) return;
    setDirs(undefined);
    setTrouble(undefined);
    setChosen(guess(box));
    void readDirs(box);
  });

  const keep = (next: string, as: How): void => {
    if (props.text !== undefined || as === 'shell') return;
    writeDraft(() => localStorage, DRAFT, { text: next, as: next === '' ? undefined : as });
  };
  const type = (next: string): void => {
    setText(next);
    keep(next, how());
  };
  const isShell = (): boolean => how() === 'shell';
  /** A terminal needs no folder: without one it opens at home. */
  const targets = (): readonly Target[] => {
    if (chosen().length > 0) return isShell() ? chosen().slice(0, 1) : chosen();
    return isShell() ? [{ is: 'dir', dir: HOME }] : [];
  };
  const ready = (): boolean =>
    online() && targets().length > 0 && (isShell() || text().trim() !== '');

  const startIn = async (
    box: DeckId,
    target: Target,
    what: Pick<Input<'session.start'>, 'kind' | 'line' | 'model'>,
  ): Promise<DeckId> => {
    const dir =
      target.is === 'dir'
        ? target.dir
        : await deck.call(box, 'box.clone', { box, repo: target.repo });
    return (await deck.call(box, 'session.start', { box, dir: dir.path, ...what })).id;
  };

  const start = async (): Promise<void> => {
    const box = boxId();
    if (box === undefined || !ready() || busy()) return;
    setBusy(true);
    setTrouble(undefined);
    const isHere = stays(nav);
    // All of it read now: the sheet can be changed while a folder is cloned.
    const wanted = targets();
    const words = text();
    const as = how();
    const ref = model() === '' ? undefined : model();
    const what =
      as === 'shell'
        ? { kind: 'shell' as const }
        : { kind: 'lol' as const, line: lineOf(words, as, 'free'), ...(ref && { model: ref }) };
    const done: DeckId[] = [];
    try {
      // One after the other: the queue then stands in the order they were chosen.
      for (const target of wanted) {
        done.push(await startIn(box, target, what));
        setChosen((all) => (all.length > 1 ? all.filter((each) => each !== target) : all));
      }
    } catch (error) {
      setBusy(false);
      if (isHere()) setTrouble(problemOf(error));
      else toast.fail(error);
      return;
    }
    const [target] = wanted;
    if (as !== 'shell' && target !== undefined) {
      writeLast(() => localStorage, { box, folder: nameOf(target), model: ref });
    }
    // Those that were started, and a terminal takes none; what was written or chosen since, here or
    // in this sheet opened again, stays.
    const draft = readDraft(() => localStorage, DRAFT);
    if (draft.text === words && (draft.as ?? 'goal') === as) keep('', as);
    setBusy(false);
    const [only, more] = done;
    const isOne = only !== undefined && more === undefined;
    const place: Place = isOne ? { at: 'session', session: only } : { at: 'box', box };
    const there = isHere();
    const said = (): string => {
      const name = target === undefined ? '' : nameOf(target);
      if (!isOne) return t('start.started', { count: done.length });
      if (as === 'shell') return t('start.isOpen', { name });
      return deck.session(only)?.state === 'queued'
        ? t('start.waits', { box: deck.box(box)?.name ?? '' })
        : t('start.isStarted', { name });
    };
    if (!there) toast.say(said(), { label: t('start.openIt'), run: () => nav.go(place) });
    else {
      if (!isOne) toast.say(said());
      nav.go(place);
    }
  };

  /** How busy it is, for the choice between them. */
  const boxWords = ({ box, tasks, hasPlace, cpu, mem }: BoxLoad): string =>
    [
      deck.relays().length > 1 ? deck.relayOf(box.id)?.name : undefined,
      box.state === 'online' ? undefined : t('deck.box.offline'),
      hasPlace
        ? tasks === 0
          ? t('start.free')
          : t('start.works', { count: tasks })
        : t('start.full'),
      cpu === null ? undefined : `${t('deck.meter.cpu')} ${percent(t.locale, cpu)}`,
      mem === null ? undefined : `${t('deck.meter.memory')} ${percent(t.locale, mem)}`,
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  const usualModel = (): string => {
    const ref = deck.relayOf(boxId() ?? '')?.defaults()?.model;
    return ref == null ? t('setup.model.own') : modelName(ref);
  };
  const readModels = async (): Promise<void> => {
    const box = boxId();
    if (box === undefined) return;
    try {
      setModels(await deck.call(box, 'provider.models', {}));
    } catch (error) {
      toast.fail(error);
    }
  };
  const verb = (): string => {
    if (isShell()) return t('start.openShell');
    if (load()?.hasPlace === false) return t('start.queue');
    return targets().length > 1
      ? t('start.startMany', { count: targets().length })
      : t('start.start');
  };

  return (
    <Sheet
      title={t('deck.newTask')}
      onClose={props.onClose}
      footer={
        loads().length === 0 ? undefined : (
          <Button kind="primary" busy={busy()} disabled={!ready()} onClick={() => void start()}>
            {verb()}
          </Button>
        )
      }
    >
      <Show
        when={loads().length > 0}
        fallback={
          <Empty
            title={t('start.noServer.title')}
            action={
              <Button kind="primary" onClick={() => nav.open({ name: 'add-box' })}>
                {t('setup.server.title')}
              </Button>
            }
          >
            {t('start.noServer.words')}
          </Empty>
        }
      >
        <div class={styles.form}>
          <Show when={!isShell()}>
            <textarea
              class={styles.what}
              // The dialog looks for this one when it opens, and a phone then shows its keyboard.
              autofocus
              rows={3}
              value={text()}
              aria-label={t('session.compose.goal')}
              placeholder={t('session.compose.goal')}
              onInput={(event) => type(event.currentTarget.value)}
              onKeyDown={(event) => {
                const byFinger = matchMedia('(pointer: coarse)').matches;
                if (event.key !== 'Enter' || event.shiftKey || event.isComposing || byFinger)
                  return;
                event.preventDefault();
                void start();
              }}
            />
          </Show>
          <Choice<How>
            bare
            label={t('start.as.label')}
            value={how()}
            options={[
              { value: 'goal', label: t('session.compose.asGoal'), hint: t('start.as.goalHint') },
              {
                value: 'message',
                label: t('session.compose.asMessage'),
                hint: t('start.as.messageHint'),
              },
              { value: 'shell', label: t('deck.terminal'), hint: t('start.as.shellHint') },
            ]}
            onChange={(next) => {
              setHow(next);
              keep(text(), next);
            }}
          />
          <div class={styles.where}>
            <SelectField
              label={t('start.server')}
              value={boxId() ?? ''}
              options={loads().map((each) => ({
                value: each.box.id,
                label: each.box.name,
                hint: boxWords(each),
              }))}
              onChange={setPicked}
            />
            <Show when={load()?.hasPlace === false && !isShell() && online()}>
              <p class={styles.wait}>
                {t('start.waits', { box: load()?.box.name ?? '' })}{' '}
                <Show when={elsewhere()}>
                  {(other) => (
                    <Button small onClick={() => setPicked(other().box.id)}>
                      {t('start.elsewhere', { box: other().box.name })}
                    </Button>
                  )}
                </Show>
              </p>
            </Show>
          </div>
          <Show when={!online()}>
            <Trouble
              problem={load()?.box.why ?? { code: 'offline', message: t('start.notReady') }}
            />
          </Show>
          <Show when={online()}>
            <FolderField
              dirs={dirs()}
              box={load()?.box.name ?? ''}
              chosen={chosen()}
              onChange={(next) => {
                setChosen(next);
                byHand = next[0] === undefined ? undefined : nameOf(next[0]);
              }}
              single={isShell()}
            />
          </Show>
          <Show when={!isShell()}>
            <Show
              when={models()}
              fallback={
                <div class={styles.model}>
                  <Button small kind="quiet" onClick={() => void readModels()}>
                    {t('start.modelIs', {
                      model: model() === '' ? usualModel() : modelName(model()),
                    })}
                  </Button>
                </div>
              }
            >
              {(all) => (
                <SelectField
                  label={t('setup.model.label')}
                  value={model()}
                  options={[
                    { value: '', label: t('start.modelDefault', { model: usualModel() }) },
                    ...all().map((each) => ({ value: each.ref, label: each.name, hint: each.ref })),
                  ]}
                  onChange={setModel}
                />
              )}
            </Show>
          </Show>
          <Show when={!isShell()}>
            <PushSwitch offer />
          </Show>
          <Show when={trouble()}>{(problem) => <Trouble problem={problem()} />}</Show>
        </div>
      </Show>
    </Sheet>
  );
}
