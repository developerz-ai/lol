// What is in an archive, as the tree of files beside it: rows that are buttons. Those of a folder are
// made when it is opened, and of a large one not all at once.
import type { IconGlyph } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { iconFolder } from '@ultimat3/ui/icons/folder';
import { iconFolderOpen } from '@ultimat3/ui/icons/folder-open';
import { bytes, decimal } from '../../../parts/format';
import files from '../../files.module.scss';
import { kindOf } from '../../kinds';
import { make } from '../dom';
import type { LookTranslator } from '../say';
import { type FileRow, type Folder, type FolderRow, joined, rowsIn, shownName } from './folders';
import type { Item } from './held';

/** Rows of one folder that are made at once: some 6000 nodes. */
export const STEP = 500;

const SVG = 'http://www.w3.org/2000/svg';
export const drawn = (glyph: IconGlyph): Element => {
  const icon = document.createElementNS(SVG, 'svg');
  // The words are beside it.
  icon.setAttribute('aria-hidden', 'true');
  icon.setAttribute('viewBox', '0 0 24 24');
  icon.append(
    ...glyph.map(([tag, attributes]) => {
      const part = document.createElementNS(SVG, tag);
      for (const [name, value] of Object.entries(attributes)) part.setAttribute(name, value);
      return part;
    }),
  );
  return icon;
};

/** One of the classes of the files window, as its own tree has them. */
const span = (names: readonly (string | undefined)[], ...children: readonly (Node | string)[]) => {
  const element = make('span', undefined, children);
  element.className = names.join(' ');
  return element;
};
const signed = (tint: string | undefined, sign: Node | string): HTMLElement => {
  const element = span([files.sign, tint], sign);
  element.setAttribute('aria-hidden', 'true');
  return element;
};

export interface ListInput {
  readonly t: LookTranslator;
  readonly top: Folder;
  /** Somebody wants to look into it. */
  readonly onOpen: (item: Item, row: HTMLElement) => void;
}

export const listOf = ({ t, top, onOpen }: ListInput): HTMLElement => {
  /** A button, or a line where there is nothing to press. */
  const rowOf = (tag: 'button' | 'div', level: number, parts: readonly Node[]): HTMLElement => {
    const row = make(tag, 'heldRow', parts);
    row.className += ` ${files.row}`;
    row.style.setProperty('--level', String(level));
    if (tag === 'button') (row as HTMLButtonElement).type = 'button';
    else row.tabIndex = -1;
    return row;
  };

  const folderRow = (row: FolderRow, level: number, isOnly: boolean): HTMLElement => {
    const { name, folder } = joined(row);
    const fold = span([files.fold]);
    const sign = signed(files.grey, '');
    const button = rowOf('button', level, [fold, sign, span([files.name], shownName(name))]);
    const place = make('li', undefined, [button]);
    let list: HTMLElement | undefined;
    const show = (isOpen: boolean): void => {
      if (isOpen && list === undefined) {
        list = rowsOf(folder, level + 1);
        place.append(list);
      }
      if (list !== undefined) list.hidden = !isOpen;
      button.setAttribute('aria-expanded', String(isOpen));
      fold.replaceChildren(drawn(isOpen ? iconChevronDown : iconChevronRight));
      sign.replaceChildren(drawn(isOpen ? iconFolderOpen : iconFolder));
    };
    button.addEventListener('click', () => {
      show(button.getAttribute('aria-expanded') !== 'true');
    });
    // The one folder that many are packed as: nobody has to press that.
    show(isOnly);
    return place;
  };

  const fileRow = ({ name, item }: FileRow, level: number): HTMLElement => {
    const { sign, tint } = kindOf(name);
    const { is, size = 0, to, read } = item;
    const words = to === undefined ? shownName(name) : `${shownName(name)} → ${shownName(to)}`;
    // A device has none, and what is said of a link is where it leads.
    const hasSize = is === 'file' || size > 0;
    const row = rowOf(read === undefined ? 'div' : 'button', level, [
      span([files.fold]),
      signed(files[tint], typeof sign === 'string' ? sign : drawn(sign)),
      span([files.name], words),
      make('span', 'heldSize', [hasSize ? bytes(t.locale, size) : '']),
    ]);
    if (read !== undefined) row.addEventListener('click', () => onOpen(item, row));
    return make('li', undefined, [row]);
  };

  const rowsOf = (folder: Folder, level: number): HTMLElement => {
    const rows = rowsIn(folder);
    const list = make('ul');
    list.className = files.rows ?? '';
    /** Answers the first of them. */
    const more = (from: number): HTMLElement | undefined => {
      const made = rows
        .slice(from, from + STEP)
        .map((row) =>
          'folder' in row ? folderRow(row, level, rows.length === 1) : fileRow(row, level),
        );
      for (const each of made) list.append(each);
      const left = rows.length - from - made.length;
      if (left > 0) {
        const words = t('look.archive.next', {
          many: decimal(t.locale, Math.min(STEP, left), 0),
          left: decimal(t.locale, left, 0),
        });
        const button = rowOf('button', level, [
          span([files.fold]),
          signed(undefined, ''),
          span([files.name], words),
        ]);
        const place = make('li', undefined, [button]);
        button.addEventListener('click', () => {
          place.remove();
          more(from + STEP)?.focus();
        });
        list.append(place);
      }
      return made[0]?.children[0] as HTMLElement | undefined;
    };
    more(0);
    if (rows.length === 0) list.append(make('li', 'heldNote', [t('look.other.none')]));
    return list;
  };

  return make('div', 'heldList', [rowsOf(top, 0)]);
};
