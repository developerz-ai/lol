// A Markdown file as a document. Its pictures come from beside it on the server.
import { parseMarkdown } from '@ultimat3/ui';
import { MAX_FILE_BYTES } from '@web/protocol';
import { asSeen } from '../../../parts/from-relay';
import { make } from '../dom';
import type { Viewer } from '../viewer';
import { Paper } from './paper';
import { showNear } from './pictures';

/** What some tools keep on top of a file: its title and its settings. */
const FRONT = /^---\n([\s\S]*?)\n---(?:\n|$)/;

export const markdown: Viewer = async (stage) => {
  const { source } = stage;
  const text = asSeen(new TextDecoder().decode(await source.whole(MAX_FILE_BYTES, stage.progress)));
  const [front = '', settings] = FRONT.exec(text) ?? [];
  const made = new Paper(stage);
  const page = make('div', 'document', [
    ...(settings === undefined ? [] : [made.code(settings, 'yaml')]),
    ...made.blocks(parseMarkdown(text.slice(front.length))),
  ]);
  const scroller = make('div', 'reader', [page]);
  stage.el.append(scroller);
  return { scroller, dispose: showNear(stage, scroller, made.pictures) };
};
