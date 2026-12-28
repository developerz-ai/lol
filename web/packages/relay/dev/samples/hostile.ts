// Files that mean no good to whoever looks at them, and one that is not what it is called: what a
// viewer of the page has to stand. Each is small, and none can be told by its name.
import { type Bytes, zip } from './make';

const bytesOf = (text: string): Bytes => new TextEncoder().encode(text);

/** A square drawn a billion times: nine groups, each ten times the one before. */
export const again = (): Bytes => {
  const groups = Array.from({ length: 9 }, (_, at) => {
    const inside = `<use href="#a${at}"/>`.repeat(10);
    return `<g id="a${at + 1}">${inside}</g>`;
  });
  return bytesOf(
    `<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100"><defs><g id="a0"><rect width="1" height="1"/></g>${groups.join('')}</defs><use href="#a9"/></svg>`,
  );
};

const W = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main';
const R = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
const A = 'http://schemas.openxmlformats.org/drawingml/2006/main';
const PACKAGE = 'http://schemas.openxmlformats.org/package/2006';

/** What stands in the name of its font would lay the page over the whole window. */
export const overAll = (): Bytes => {
  const style = ['position:fixed', 'inset:0', 'contain:none', 'z-index:2147483647']
    .concat('background:red url(https://example.com/seen.png)')
    .map((one) => `${one} !important`)
    .join(';');
  const relation = (id: number, type: string, target: string) =>
    `<Relationships xmlns="${PACKAGE}/relationships"><Relationship Id="rId${id}" Type="${R}/${type}" Target="${target}"/></Relationships>`;
  return zip({
    '[Content_Types].xml': `<Types xmlns="${PACKAGE}/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/></Types>`,
    '_rels/.rels': relation(1, 'officeDocument', 'word/document.xml'),
    'word/_rels/document.xml.rels': relation(2, 'theme', 'theme/theme1.xml'),
    'word/theme/theme1.xml': `<a:theme xmlns:a="${A}"><a:themeElements><a:fontScheme name="x"><a:majorFont><a:latin typeface="x;} :host{${style}} a{b:c"/></a:majorFont></a:fontScheme></a:themeElements></a:theme>`,
    'word/document.xml': `<w:document xmlns:w="${W}"><w:body><w:p><w:r><w:t>Your session has ended. Sign in at example.com</w:t></w:r></w:p><w:sectPr><w:pgSz w:w="11906" w:h="16838"/></w:sectPr></w:body></w:document>`,
  });
};

/** What Git leaves in place of a large file that was not fetched. */
export const pointer = (): Bytes =>
  bytesOf(
    `version https://git-lfs.github.com/spec/v1\noid sha256:${'4d7a2146'.repeat(8)}\nsize 12345\n`,
  );

export const HOSTILE: Readonly<Record<string, () => Bytes>> = {
  'assets/again.svg': again,
  'assets/over all.docx': overAll,
  'assets/pointer.png': pointer,
};
