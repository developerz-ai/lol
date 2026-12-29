// What a file is by its first bytes: a name can say anything.
import type { AppCatalog } from '@web/i18n';

type TypeName = keyof AppCatalog['look']['type'];

export interface Sniffed {
  readonly is: TypeName;
  /** As those who know it call it: `PNG`, `ELF`. */
  readonly called?: string;
  /** For the browser; only of what it may draw by itself. */
  readonly mime?: string;
}

/** The one whose sign is letters and nothing else. No text has a zero in it, and such a file has soon. */
const PARQUET = 'Parquet';

/** `?` stands for any byte. */
const SIGNS: readonly (readonly [start: string, is: TypeName, called: string, mime?: string])[] = [
  ['\x89PNG\r\n\x1a\n', 'image', 'PNG', 'image/png'],
  ['\xff\xd8\xff', 'image', 'JPEG', 'image/jpeg'],
  ['GIF8', 'image', 'GIF', 'image/gif'],
  ['RIFF????WEBP', 'image', 'WebP', 'image/webp'],
  ['????ftypavi', 'image', 'AVIF', 'image/avif'],
  ['????ftyphei', 'image', 'HEIC', 'image/heic'],
  ['\0\0\x01\0', 'image', 'ICO', 'image/x-icon'],
  ['BM', 'image', 'BMP', 'image/bmp'],
  ['II*\0', 'image', 'TIFF', 'image/tiff'],
  ['MM\0*', 'image', 'TIFF', 'image/tiff'],
  ['8BPS', 'image', 'Photoshop'],
  ['%PDF-', 'document', 'PDF'],
  ['\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1', 'document', 'Office 97–2003'],
  ['????ftypM4A', 'sound', 'M4A', 'audio/mp4'],
  ['????ftypqt', 'video', 'QuickTime', 'video/quicktime'],
  ['????ftyp', 'video', 'MP4', 'video/mp4'],
  ['\x1aE\xdf\xa3', 'video', 'WebM', 'video/webm'],
  ['OggS', 'sound', 'Ogg', 'audio/ogg'],
  ['ID3', 'sound', 'MP3', 'audio/mpeg'],
  ['\xff\xfb', 'sound', 'MP3', 'audio/mpeg'],
  ['\xff\xf3', 'sound', 'MP3', 'audio/mpeg'],
  ['\xff\xf1', 'sound', 'AAC', 'audio/aac'],
  ['RIFF????WAVE', 'sound', 'WAV', 'audio/wav'],
  ['fLaC', 'sound', 'FLAC', 'audio/flac'],
  ['PK\x03\x04', 'archive', 'ZIP'],
  ['PK\x05\x06', 'archive', 'ZIP'],
  ['\x1f\x8b', 'archive', 'gzip'],
  ['BZh', 'archive', 'bzip2'],
  ['\xfd7zXZ\0', 'archive', 'xz'],
  ['(\xb5/\xfd', 'archive', 'zstd'],
  ["7z\xbc\xaf'\x1c", 'archive', '7-Zip'],
  ['Rar!', 'archive', 'RAR'],
  ['\x7fELF', 'program', 'ELF'],
  ['MZ', 'program', 'Windows'],
  ['\xcf\xfa\xed\xfe', 'program', 'macOS'],
  ['\0asm', 'code', 'WebAssembly'],
  ['\xca\xfe\xba\xbe', 'code', 'Java'],
  ['SQLite format 3\0', 'database', 'SQLite'],
  ['PAR1', 'data', PARQUET],
  // One with a password.
  ['PARE', 'data', PARQUET],
  ['\0\x01\0\0', 'font', 'TrueType'],
  // With the byte after it: a text can begin with the word.
  ['true\0', 'font', 'TrueType'],
  ['ttcf\0', 'font', 'TrueType Collection'],
  ['OTTO', 'font', 'OpenType'],
  ['wOFF', 'font', 'WOFF'],
  ['wOF2', 'font', 'WOFF2'],
];

const fits = (bytes: Uint8Array, start: string): boolean =>
  bytes.length >= start.length &&
  [...start].every((sign, at) => sign === '?' || bytes[at] === sign.charCodeAt(0));

/** Cut anywhere, so its last letter may be half of one. */
const isText = (bytes: Uint8Array): boolean => {
  if (bytes.includes(0)) return false;
  try {
    new TextDecoder('utf-8', { fatal: true }).decode(bytes, { stream: true });
    return true;
  } catch {
    return false;
  }
};

export const sniff = (head: Uint8Array): Sniffed => {
  if (head.length === 0) return { is: 'empty' };
  const sign = SIGNS.find(
    ([start, , called]) => fits(head, start) && (called !== PARQUET || head.includes(0)),
  );
  if (sign !== undefined) {
    const [, is, called, mime] = sign;
    return mime === undefined ? { is, called } : { is, called, mime };
  }
  return { is: isText(head) ? 'text' : 'data' };
};
