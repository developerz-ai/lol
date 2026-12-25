// Markdown that streams in, read as it grows: blocks that are over are not read again, or a long
// reply would cost its length with every few words of it. The answer is the one the whole text gives.
import { MARKDOWN_MAX_CHARS, parseMarkdown } from '@ultimat3/ui';

export type Blocks = ReturnType<typeof parseMarkdown>;

/**
 * After a blank line, a line at the edge that is no item of a list and cannot become one: whatever
 * came before it is over, but for a fence that is still open.
 */
const AFRESH = /\n[ \t]*\n(?=[^\s\d*+-]|\*\*)/g;

export const createReader = (
  parse: (text: string) => Blocks = parseMarkdown,
): ((text: string) => Blocks) => {
  let over = '';
  let blocks: Blocks = [];
  return (text) => {
    // Beyond that the parser reads no further, and cuts where only the whole text can tell.
    if (text.length > MARKDOWN_MAX_CHARS || text.includes('\r')) return parse(text);
    if (!text.startsWith(over)) {
      over = '';
      blocks = [];
    }
    const rest = text.slice(over.length);
    const last = [...rest.matchAll(AFRESH)].at(-1);
    const cut = last === undefined ? 0 : last.index + last[0].length;
    const ended = cut === 0 ? [] : parse(rest.slice(0, cut));
    const end = ended.at(-1);
    if (cut === 0 || (end?.kind === 'code' && end.open)) return [...blocks, ...parse(rest)];
    over = text.slice(0, over.length + cut);
    blocks = [...blocks, ...ended];
    return [...blocks, ...parse(rest.slice(cut))];
  };
};
