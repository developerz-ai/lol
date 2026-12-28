// What a glTF needs beside itself. Its files stand next to it on the server and come from there; an
// address on the net is never followed, or a model could tell its maker who looks at it.
import { dataIn, dataType, isPictureType } from '../data';
import { because, toldIn } from '../errors';
import type { Bytes, Source } from '../source';

interface Named {
  uri?: string;
}
export interface Gltf {
  readonly buffers?: readonly Named[];
  readonly images?: readonly Named[];
  readonly extensionsRequired?: readonly string[];
}

const GLB = 0x46546c67;
const GLB_HEAD = 20;
/** Both would need a decoder of their own, larger than the viewer. */
const PACKED = new Set(['KHR_draco_mesh_compression', 'KHR_texture_basisu']);
/** Of all of them together. */
const MOST_BESIDE = 256 * 1024 * 1024;
/** Some programs write one for each part of each shape. */
const MOST_FILES = 2000;

export const readGltf = (bytes: Bytes): Gltf => {
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const isBinary = bytes.length > GLB_HEAD && data.getUint32(0, true) === GLB;
  const text = isBinary ? bytes.subarray(GLB_HEAD, GLB_HEAD + data.getUint32(12, true)) : bytes;
  const gltf = JSON.parse(new TextDecoder().decode(text)) as Gltf;
  if (gltf.extensionsRequired?.some((name) => PACKED.has(name))) throw because('packedModel');
  return gltf;
};

/** Of a file beside it: neither data in place nor an address. */
const isName = (uri: string): boolean =>
  uri !== '' && !uri.startsWith('/') && !/^[a-z][a-z\d+.-]*:/i.test(uri);

const plain = (uri: string): string => {
  // As a browser has it, and as it is written on Windows.
  const path = uri.replaceAll('\\', '/');
  try {
    return decodeURIComponent(path);
  } catch {
    return path;
  }
};

/** Of a blob that nobody made: it is there for no page. */
const NOTHING = 'blob:nothing';
/** For whatever else in the file has an address. */
export const ownOnly = (uri: string): string => (uri.startsWith('blob:') ? uri : NOTHING);

const namedIn = ({ buffers, images }: Gltf): readonly Named[] => [
  ...(buffers ?? []),
  ...(images ?? []),
];

export interface Beside extends Disposable {
  /**
   * Puts what was loaded in place of the addresses, in the same file read once more. The library gets
   * to see none of them: it holds each against a pattern that takes the square of its length.
   */
  into(gltf: Gltf): void;
}

export const loadBeside = async (gltf: Gltf, source: Source): Promise<Beside> => {
  // A picture that is named again is loaded once.
  if (new Set(namedIn(gltf).flatMap(({ uri }) => uri ?? [])).size > MOST_FILES) {
    throw because('tooLong');
  }
  const made: string[] = [];
  const urlOf = (blob: Blob): string => {
    const url = URL.createObjectURL(blob);
    made.push(url);
    return url;
  };
  const files = new Map<string, string>();
  let left = MOST_BESIDE;
  const load = async ({ uri = '' }: Named, isNeeded: boolean): Promise<string> => {
    const known = files.get(uri);
    if (known !== undefined) return known;
    const type = dataType(uri);
    if (type !== undefined) {
      // Whatever else is called a picture is only bytes.
      const url = urlOf(new Blob([dataIn(uri)], { type: isPictureType(type) ? type : '' }));
      files.set(uri, url);
      return url;
    }
    if (!isName(uri)) return NOTHING;
    try {
      const from = source.beside(plain(uri));
      const size = await from.size();
      left -= size;
      if (left < 0) throw because('tooBig', { most: `${MOST_BESIDE / 1024 ** 2} MB` });
      const url = urlOf(await from.blob(MOST_BESIDE, ''));
      files.set(uri, url);
      return url;
    } catch (error) {
      const { problem } = toldIn(error);
      if (problem?.code !== 'not_found') throw error;
      // Without a picture it still has its form.
      if (isNeeded) throw because('missing', { name: plain(uri) });
      files.set(uri, NOTHING);
      return NOTHING;
    }
  };
  const end = (): void => {
    for (const url of made) URL.revokeObjectURL(url);
  };
  const loaded: string[] = [];
  try {
    for (const buffer of gltf.buffers ?? []) loaded.push(await load(buffer, true));
    for (const image of gltf.images ?? []) loaded.push(await load(image, false));
  } catch (error) {
    end();
    throw error;
  }
  return {
    into: (again) => {
      for (const [at, named] of namedIn(again).entries()) {
        if (named.uri !== undefined) named.uri = loaded[at] ?? NOTHING;
      }
    },
    [Symbol.dispose]: end,
  };
};
