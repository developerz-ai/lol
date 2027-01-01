// A Markdown file as a document. Its pictures come from beside it on the server.
import { parseMarkdown } from '@ultimat3/ui';
import { MAX_FILE_BYTES } from '@web/protocol';
import { bytes as sized } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import { make } from '../dom';
import type { Viewer } from '../viewer';
import { Paper } from './paper';
import { showNear } from './pictures';

/** What some tools keep on top of a file: its title and its settings. */
const FRONT = /^---\n([\s\S]*?)\n---(?:\n|$)/;

export const markdown: Viewer = async (stage) => {
  const { source, t } = stage;
  const size = await source.size();
  const bytes = await source.read(0, MAX_FILE_BYTES);
  // Of one that is larger it is the beginning, without the line and the letter that are cut.
  const isCut = bytes.length < size;
  const begun = new TextDecoder().decode(bytes, { stream: isCut });
  const end = isCut ? begun.lastIndexOf('\n') + 1 : 0;
  const text = asSeen(end === 0 ? begun : begun.slice(0, end));
  const shown = { size: sized(t.locale, bytes.length), all: sized(t.locale, size) };
  const [front = '', settings] = FRONT.exec(text) ?? [];
  const made = new Paper(stage);
  const page = make('div', 'document', [
    ...(isCut ? [make('p', 'note', [t('look.beginning', shown)])] : []),
    ...(settings === undefined ? [] : [made.code(settings, 'yaml')]),
    ...made.blocks(parseMarkdown(text.slice(front.length))),
  ]);
  const scroller = make('div', 'reader', [page]);
  stage.el.append(scroller);
  return { scroller, dispose: showNear(stage, scroller, made.pictures) };
};
