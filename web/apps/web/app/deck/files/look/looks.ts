// Which files are looked at and not read, by their ending. This much the files window knows; what
// draws each of them is in `viewers.ts`, and is not loaded before somebody opens such a file.

/** The icons (`kinds.ts`) and the links in a terminal (`term/paths.ts`) go by the same lists. */
export const ENDINGS = {
  image: 'png jpg jpeg gif webp avif ico bmp',
  drawing: 'svg',
  markdown: 'md markdown mdown mkd',
  pdf: 'pdf',
  word: 'docx docm dotx doc',
  model: 'glb gltf stl obj ply',
  film: 'mp4 m4v webm mov ogv',
  sound: 'mp3 wav ogg oga opus m4a aac flac',
  table: 'csv tsv xlsx xlsm ods parquet',
  notebook: 'ipynb',
  database: 'db db3 sqlite sqlite3',
  archive: 'zip jar war whl vsix tar tgz gz',
  font: 'ttf otf woff woff2',
} as const;

export type LookName = keyof typeof ENDINGS;

export interface Look {
  readonly name: LookName;
  /** Whether it is text as well. */
  readonly isText: boolean;
}

/** Of the kinds above these are text as well. What is none in the end is said by its reader. */
const TEXT = ` ${ENDINGS.drawing} ${ENDINGS.markdown} ${ENDINGS.notebook} gltf stl obj ply csv tsv `;

export const lookOf = (file: string): Look | undefined => {
  const ending = file.slice(file.lastIndexOf('.') + 1).toLowerCase();
  const isIn = (endings: string): boolean => ` ${endings} `.includes(` ${ending} `);
  const found = Object.entries(ENDINGS).find(([, endings]) => isIn(endings));
  return found && { name: found[0] as LookName, isText: isIn(TEXT) };
};
