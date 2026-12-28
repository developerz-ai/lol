// What a glTF needs beside itself. Its files stand next to it on the server and come from there; an
// address on the net is never followed, or a model could tell its maker who looks at it.
import { dataIn, isData } from '../data';
import { because, toldIn } from '../errors';
import type { Bytes, Source } from '../source';

interface Named {
  readonly uri?: string;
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
const MOST_FILES = 200;
/** What a picture on a model may be; whatever else is called one is only bytes. */
const PICTURE = /^image\/(?:png|jpeg|webp|avif)$/;

export const readGltf = (bytes: Bytes): Gltf => {
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const isBinary = bytes.length > GLB_HEAD && data.getUint32(0, true) === GLB;
  const text = isBinary ? bytes.subarray(GLB_HEAD, GLB_HEAD + data.getUint32(12, true)) : bytes;
  const gltf = JSON.parse(new TextDecoder().decode(text)) as Gltf;
  if (gltf.extensionsRequired?.some((name) => PACKED.has(name))) throw because('packedModel');
  return gltf;
};

/** A name of a file beside it, `undefined` for what is none: data in place, or an address. */
const nameIn = ({ uri = '' }: Named): string | undefined =>
  uri === '' || uri.startsWith('/') || /^[a-z][a-z\d+.-]*:/i.test(uri) ? undefined : uri;

const plain = (uri: string): string => {
  try {
    return decodeURIComponent(uri);
  } catch {
    return uri;
  }
};

/** Of a blob that nobody made: it is there for no page. */
const NOTHING = 'blob:nothing';

export interface Beside extends Disposable {
  /** What to load in place of an address in the file. */
  addressOf(uri: string): string;
}

export const loadBeside = async (gltf: Gltf, source: Source): Promise<Beside> => {
  const urls = new Map<string, string>();
  let left = MOST_BESIDE;
  const load = async (named: Named, isNeeded: boolean): Promise<void> => {
    const { uri: address = '' } = named;
    if (isData(address) && !urls.has(address)) {
      const { type, bytes } = dataIn(address);
      const blob = new Blob([bytes], { type: PICTURE.test(type) ? type : '' });
      urls.set(address, URL.createObjectURL(blob));
    }
    const uri = nameIn(named);
    if (uri === undefined || urls.has(uri) || urls.size >= MOST_FILES) return;
    try {
      const from = source.beside(plain(uri));
      const size = await from.size();
      left -= size;
      if (left < 0) throw because('tooBig', { most: `${MOST_BESIDE / 1024 ** 2} MB` });
      urls.set(uri, URL.createObjectURL(await from.blob(MOST_BESIDE, '')));
    } catch (error) {
      const { problem } = toldIn(error);
      if (problem?.code !== 'not_found') throw error;
      // Without a picture it still has its form.
      if (isNeeded) throw because('missing', { name: plain(uri) });
    }
  };
  const end = (): void => {
    for (const url of urls.values()) URL.revokeObjectURL(url);
  };
  try {
    for (const buffer of gltf.buffers ?? []) await load(buffer, true);
    for (const image of gltf.images ?? []) await load(image, false);
  } catch (error) {
    end();
    throw error;
  }
  return {
    addressOf: (uri) => urls.get(uri) ?? (uri.startsWith('blob:') ? uri : NOTHING),
    [Symbol.dispose]: end,
  };
};
