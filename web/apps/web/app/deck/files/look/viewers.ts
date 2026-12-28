// What draws each kind of file. A new viewer is one line here and its endings in `looks.ts`; one of
// the two alone does not compile. Each is a script of its own, fetched when such a file is opened.
import type { LookName } from './looks';
import type { Viewer } from './viewer';

export const VIEWERS: Readonly<Record<LookName | 'other', () => Promise<Viewer>>> = {
  image: async () => (await import('./image/image')).image,
  drawing: async () => (await import('./image/image')).drawing,
  markdown: async () => (await import('./markdown/markdown')).markdown,
  pdf: async () => (await import('./pdf/pdf')).pdf,
  word: async () => (await import('./word/word')).word,
  model: async () => (await import('./model/model')).model,
  film: async () => (await import('./play/play')).film,
  sound: async () => (await import('./play/play')).sound,
  table: async () => (await import('./table/table')).table,
  notebook: async () => (await import('./notebook/notebook')).notebook,
  database: async () => (await import('./database/database')).database,
  archive: async () => (await import('./archive/archive')).archive,
  font: async () => (await import('./font/font')).font,
  other: async () => (await import('./other')).other,
};
