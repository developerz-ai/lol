// What is in an archive, as a tree, and each file of it in the same place with a way back. One that is
// not read here is named, as any other file that nothing draws.
import { iconArrowLeft } from '@ultimat3/ui/icons/arrow-left';
import { bytes, decimal } from '../../../parts/format';
import { make } from '../dom';
import { other } from '../other';
import type { Shown, Stage, Viewer } from '../viewer';
import { shownName, top } from './folders';
import type { Held, Item } from './held';
import { lookInto, type Seen, whyNot } from './inside';
import { drawn, listOf } from './list';
import { openArchive } from './open';

/** A file that is there sooner says nothing of loading. */
const QUIET_MS = 400;

const one = async ({ t, el, signal, facts }: Stage, item: Item): Promise<Shown> => {
  const { nodes, size, letGo = () => undefined } = await lookInto(t, item, signal);
  const reader = make('section', 'reader', nodes);
  reader.tabIndex = 0;
  reader.setAttribute('aria-label', shownName(item.name));
  el.append(reader);
  if (size !== undefined) facts(t('look.archive.unpacked', { size: bytes(t.locale, size) }));
  return { scroller: reader, dispose: letGo };
};

const many = (stage: Stage, { items, end }: Extract<Held, { is: 'many' }>): Shown => {
  const { t, el } = stage;
  const packed = items.filter(({ is }) => is !== 'folder');
  const numbers = {
    count: packed.length,
    many: decimal(t.locale, packed.length, 0),
    size: bytes(
      t.locale,
      packed.reduce((sum, { size = 0 }) => sum + size, 0),
    ),
  };
  stage.facts(t(end === 'all' ? 'look.archive.files' : 'look.archive.first', numbers));
  /** What is looked at in place of the list. */
  let inside: { readonly reader: HTMLElement; readonly close: () => void } | undefined;

  const open = (item: Item, row: HTMLElement): void => {
    // A script or a tool can press a row that nobody sees any more.
    if (inside !== undefined) return;
    const closing = new AbortController();
    const from = list.scrollTop;
    let letGo: Seen['letGo'];
    const back = make('button', 'heldBack', [drawn(iconArrowLeft), t('look.archive.back')]);
    back.type = 'button';
    const reader = make('section', 'reader');
    reader.tabIndex = 0;
    reader.setAttribute('aria-label', shownName(item.name));
    const view = make('div', 'heldView', [
      make('div', 'heldBar', [
        back,
        make('span', 'heldName', [shownName(item.name)]),
        make('span', 'heldSize', [item.size === undefined ? '' : bytes(t.locale, item.size)]),
      ]),
      reader,
    ]);
    // A press beside the text leaves the keys here.
    view.tabIndex = -1;
    view.setAttribute('role', 'group');
    view.setAttribute('aria-label', shownName(item.name));
    const close = (): void => {
      closing.abort();
      clearTimeout(word);
      letGo?.();
      view.remove();
      inside = undefined;
    };
    const goBack = (): void => {
      close();
      list.hidden = false;
      list.scrollTop = from;
      row.focus({ preventScroll: true });
    };
    back.addEventListener('click', goBack);
    view.addEventListener('keydown', (event) => {
      if (event.key !== 'Backspace') return;
      event.preventDefault();
      goBack();
    });
    list.hidden = true;
    el.append(view);
    reader.focus();
    inside = { reader, close };
    const word = setTimeout(() => {
      reader.replaceChildren(make('p', 'heldNote', [t('look.loading')]));
    }, QUIET_MS);
    const { signal } = closing;
    lookInto(t, item, signal)
      .catch((error: unknown) => {
        signal.throwIfAborted();
        return whyNot(t, item, error);
      })
      .then(
        (seen) => {
          letGo = seen.letGo;
          clearTimeout(word);
          reader.replaceChildren(...seen.nodes);
        },
        (error: unknown) => {
          clearTimeout(word);
          if (!signal.aborted) stage.fail(error);
        },
      );
  };

  const words = { all: undefined, more: 'look.archive.more', cut: 'look.archive.cut' } as const;
  const note = words[end];
  const list = make('div', 'reader', [
    ...(note === undefined ? [] : [make('p', 'heldNote', [t(note, numbers)])]),
    listOf({ t, top: top(items), onOpen: open }),
  ]);
  el.append(list);
  return {
    get scroller() {
      return inside?.reader ?? list;
    },
    dispose: () => inside?.close(),
  };
};

export const archive: Viewer = async (stage, hooks) => {
  const held = await stage.still(openArchive(stage));
  if (held === undefined) return other(stage, hooks);
  return held.is === 'one' ? one(stage, held.item) : many(stage, held);
};
