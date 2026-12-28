// A notebook as a document: its words, its code, and what that gave when it last ran. Nothing of it
// runs here. https://nbformat.readthedocs.io/en/latest/format_description.html
import { decimal } from '../../../parts/format';
import { make } from '../dom';
import { showNear } from '../markdown/pictures';
import { styles } from '../styles.gen';
import type { Viewer } from '../viewer';
import { type Book, bookIn } from './book';
import { Sheet } from './draw';

/** It is one page of JSON, so all of it has to come; its pictures are a third longer in there. */
const MOST = 64 * 1024 * 1024;

const EMPTY: Book = { cells: [], language: '', ending: '' };

export const notebook: Viewer = async (stage) => {
  const { source, t } = stage;
  const text = new TextDecoder().decode(await source.whole(MOST, stage.progress));
  const { cells, language, ending } = text.trim() === '' ? EMPTY : bookIn(text);
  const many = decimal(t.locale, cells.length, 0);
  const size = t('look.notebook.cells', { count: cells.length, many });
  stage.facts(language === '' ? size : `${size} · ${language}`);

  const sheet = new Sheet(stage, ending);
  const drawn = sheet.draw(cells);
  const page = make(
    'div',
    'document',
    drawn.length === 0 ? [make('p', 'note', [t('look.other.none')])] : drawn,
  );
  page.className += ` ${styles.notebook}`;
  const scroller = make('div', 'reader', [page]);
  stage.el.append(scroller);
  return { scroller, dispose: showNear(stage, scroller, sheet.pictures) };
};
