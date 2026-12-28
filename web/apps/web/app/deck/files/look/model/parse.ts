// STL, OBJ and PLY into lists of numbers, in a worker: a scan has millions of corners, and a terminal
// beside it must not wait for them. The worker is this very script: it knows its own address.
import type { BufferGeometry, Mesh, Object3D } from 'three';

export type Format = 'stl' | 'obj' | 'ply';

type Numbers = Float32Array<ArrayBuffer> | Uint32Array<ArrayBuffer>;

export interface Shape {
  readonly is: 'mesh' | 'lines' | 'points';
  readonly position: Numbers;
  readonly normal?: Numbers;
  readonly color?: Numbers;
  readonly index?: Numbers;
}

const shapeOf = (is: Shape['is'], geometry: BufferGeometry): Shape => {
  if (is === 'mesh' && geometry.getAttribute('normal') === undefined) {
    geometry.computeVertexNormals();
  }
  const numbers = (name: string): Numbers | undefined => {
    const attribute = geometry.getAttribute(name);
    if (attribute === undefined) return undefined;
    // A copy of its own: it is handed over, and one buffer may hold several. Some are kept as bytes.
    const { itemSize } = attribute;
    return Float32Array.from({ length: attribute.count * itemSize }, (_, at) =>
      attribute.getComponent(Math.floor(at / itemSize), at % itemSize),
    );
  };
  const [normal, color] = [is === 'mesh' ? numbers('normal') : undefined, numbers('color')];
  const index = geometry.getIndex();
  return {
    is,
    position: numbers('position') ?? new Float32Array(),
    ...(normal === undefined ? {} : { normal }),
    ...(color === undefined ? {} : { color }),
    ...(index === null ? {} : { index: Uint32Array.from(index.array) }),
  };
};

const PARSERS: Readonly<Record<Format, (bytes: ArrayBuffer) => Promise<readonly Shape[]>>> = {
  stl: async (bytes) => {
    const { STLLoader } = await import('three/examples/jsm/loaders/STLLoader.js');
    const geometry = new STLLoader().parse(bytes);
    // Many a program writes zeros for them.
    geometry.deleteAttribute('normal');
    return [shapeOf('mesh', geometry)];
  },
  ply: async (bytes) => {
    const { PLYLoader } = await import('three/examples/jsm/loaders/PLYLoader.js');
    const geometry = new PLYLoader().parse(bytes);
    return [shapeOf(geometry.getIndex() === null ? 'points' : 'mesh', geometry)];
  },
  obj: async (bytes) => {
    // What a compiler writes has this ending, too.
    if (new Uint8Array(bytes).includes(0)) return [];
    const { OBJLoader } = await import('three/examples/jsm/loaders/OBJLoader.js');
    const shapes: Shape[] = [];
    new OBJLoader().parse(new TextDecoder().decode(bytes)).traverse((one: Object3D) => {
      const { type, geometry } = one as Mesh;
      if (type === 'Mesh') shapes.push(shapeOf('mesh', geometry));
      else if (type === 'LineSegments') shapes.push(shapeOf('lines', geometry));
      else if (type === 'Points') shapes.push(shapeOf('points', geometry));
    });
    return shapes;
  },
};

export const parse = (format: Format, bytes: ArrayBuffer): Promise<readonly Shape[]> =>
  PARSERS[format](bytes);

interface Asked {
  readonly format: Format;
  readonly bytes: ArrayBuffer;
}
type Told = { readonly shapes: readonly Shape[] } | { readonly failed: true };

interface Scope {
  onmessage: ((event: { readonly data: Asked }) => void) | null;
  postMessage(told: Told, handed: ArrayBuffer[]): void;
}

export const serve = (scope: Scope): void => {
  scope.onmessage = async ({ data }) => {
    try {
      const shapes = await parse(data.format, data.bytes);
      // What is no such file at all is one with nothing in it for some of them.
      if (shapes.every(({ position }) => position.length === 0)) {
        scope.postMessage({ failed: true }, []);
        return;
      }
      const handed = shapes.flatMap(({ is: _, ...lists }) =>
        Object.values(lists).map(({ buffer }) => buffer),
      );
      scope.postMessage({ shapes }, handed);
    } catch {
      scope.postMessage({ failed: true }, []);
    }
  };
};

/** In a worker of its own, which ends with the answer or with `signal`. */
export const parseAside = (
  format: Format,
  bytes: ArrayBuffer,
  signal: AbortSignal,
): Promise<readonly Shape[]> =>
  new Promise((resolve, reject) => {
    const worker = new Worker(import.meta.url, { type: 'module' });
    const end = (act: () => void) => () => {
      worker.terminate();
      act();
    };
    signal.addEventListener(
      'abort',
      end(() => reject(signal.reason)),
      { once: true },
    );
    worker.onerror = end(() => reject(new RangeError(format)));
    worker.onmessage = ({ data }: MessageEvent<Told>) =>
      end(() => ('shapes' in data ? resolve(data.shapes) : reject(new RangeError(format))))();
    worker.postMessage({ format, bytes } satisfies Asked, [bytes]);
  });

if ('WorkerGlobalScope' in globalThis && !('document' in globalThis)) {
  serve(globalThis as unknown as Scope);
}
