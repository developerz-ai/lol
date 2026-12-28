// Models over the real library, on a graphics card that draws nothing.
import { expect, test } from '@ultimat3/testing';
import type { Camera } from 'three';
import {
  glb,
  gltf,
  gltfInOne,
  ply,
  stl,
} from '../../../../../../../packages/relay/dev/samples/make';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type FakePage } from '../testing/page';
import { loadKit } from './kit';
import { modelBy } from './model';
import { serve } from './parse';

const card = {
  drawn: 0,
  lost: 0,
  sizes: [] as (readonly [number, number])[],
  camera: undefined as Camera | undefined,
};

const kit = async () => ({
  ...(await loadKit()),
  PMREMGenerator: class {
    fromScene() {
      return { texture: null, dispose: () => undefined };
    }
    dispose(): void {}
  } as never,
  rendererFor: () =>
    ({
      render: (_: unknown, camera: Camera) => {
        card.drawn += 1;
        card.camera = camera;
      },
      setPixelRatio: () => undefined,
      setSize: (width: number, height: number) => card.sizes.push([width, height]),
      dispose: () => undefined,
      forceContextLoss: () => {
        card.lost += 1;
      },
    }) as never,
});

/** Parses in this thread. */
class HereWorker {
  static made = 0;
  constructor() {
    HereWorker.made += 1;
  }
  onmessage: ((event: { readonly data: unknown }) => void) | null = null;
  postMessage(data: never): void {
    const scope: Parameters<typeof serve>[0] = {
      onmessage: null,
      postMessage: (told) => this.onmessage?.({ data: told }),
    };
    serve(scope);
    scope.onmessage?.({ data });
  }
  terminate(): void {}
}

const parts = gltf();
const FILES: Readonly<Record<string, Uint8Array | string>> = {
  '/m/ring.glb': glb(),
  '/m/ring.gltf': parts['ring.gltf'],
  '/m/ring parts.bin': parts['ring parts.bin'],
  '/m/ring.stl': stl(),
  '/m/scan.ply': ply(),
};

const page = (): FakePage => {
  const now: FakePage = aPage({
    Worker: HereWorker,
    self: globalThis,
    ProgressEvent: Event,
    // The addresses of blobs are of this page, and of no net.
    fetch: async (asked: Request | string) =>
      new Response(now.urls.get(typeof asked === 'string' ? asked : asked.url)),
  });
  return now;
};

const shown = async (path: string, files = FILES) => {
  const at = aStage(path, files);
  const now = await modelBy(kit)(at.stage, at.hooks);
  const [canvas] = at.el.all('canvas');
  if (canvas === undefined) expect.unreachable('no canvas');
  return { ...at, shown: now, canvas };
};

test('a model says how much there is of it, and is drawn when something changes', async () => {
  using _ = page();
  card.drawn = 0;
  const it = await shown('/m/ring.glb');
  const { zoom, move } = it.shown;
  expect([it.told.facts, zoom?.value(), card.drawn]).toEqual(['2.6K triangles', '100%', 1]);
  zoom?.larger();
  expect(zoom?.value()).toBe('125%');
  move?.(1, 0);
  move?.(0, -1);
  expect(zoom?.value()).toBe('125%');
  for (let i = 0; i < 30; i += 1) zoom?.larger();
  const nearest = zoom?.value();
  zoom?.larger();
  expect(zoom?.value()).toBe(nearest as string);
  zoom?.fit();
  expect(zoom?.value()).toBe('100%');
  const drawn = card.drawn;
  await Bun.sleep(40);
  expect(card.drawn).toBe(drawn);
  it.shown.dispose();
});

test('one at a time has the graphics card, and gives it back once', async () => {
  using now = page();
  card.lost = 0;
  const first = await shown('/m/ring.stl');
  const second = await shown('/m/scan.ply');
  expect([card.lost, second.told.facts]).toEqual([1, '5.6K points']);
  // The one before is told, so that its window says so and asks the card for nothing more.
  expect(first.told.failures.map((error) => toldIn(error).reason)).toEqual(['noGraphics']);
  first.shown.dispose();
  expect(card.lost).toBe(1);
  second.canvas.clientWidth = 200;
  now.resized();
  expect(card.sizes.at(-1)).toEqual([200, 300]);
  second.canvas.clientWidth = 0;
  now.resized();
  expect(card.sizes.at(-1)).toEqual([200, 300]);
  // Turned by hand it stays so in another window.
  second.shown.zoom?.larger();
  second.canvas.clientWidth = 400;
  now.resized();
  expect(second.shown.zoom?.value()).not.toBe('100%');
  expect(second.canvas.fire('webglcontextlost')).toBe(true);
  expect(second.told.failures.map((error) => toldIn(error).reason)).toEqual(['noGraphics']);
  second.shown.dispose();
  expect([card.lost, now.watching()]).toEqual([2, 0]);
});

test('closed while the last of its parts comes, it starts no worker', async () => {
  using now = page();
  const { stage, hooks, close } = aStage('/m/ring.stl', FILES);
  HereWorker.made = 0;
  const closing = { ...stage, progress: (got: number, of: number) => got === of && close() };
  const thrown = await modelBy(kit)(closing as typeof stage, hooks).catch(
    (error: unknown) => error,
  );
  expect([(thrown as Error).name, HereWorker.made, now.watching()]).toEqual(['AbortError', 0, 0]);
});

test('all of it is in sight at first, also a tower', async () => {
  using _ = page();
  const tower = 'v 0 -9 0\nv 0 9 0\nv 0.1 9 0\nf 1 2 3\n';
  const it = await shown('/m/tower.obj', { '/m/tower.obj': tower });
  const { Vector3 } = await import('three');
  const camera = card.camera ?? expect.unreachable('not drawn');
  camera.updateMatrixWorld();
  for (const end of [-9, 9]) {
    const { x, y } = new Vector3(0, end, 0).project(camera);
    expect(Math.max(Math.abs(x), Math.abs(y))).toBeLessThan(1);
  }
  it.shown.dispose();
});

test('files beside it come from the server, an address on the net is not asked', async () => {
  using now = page();
  const it = await shown('/m/ring.gltf');
  expect(it.told.facts).toBe('2.6K triangles');
  expect(new Set(it.asked.map(({ path }) => path))).toEqual(
    new Set(['/m/ring.gltf', '/m/ring parts.bin']),
  );
  expect(now.urls.size).toBe(0);
  it.shown.dispose();
});

test('one with its numbers and its picture in the file needs no other', async () => {
  using now = page();
  const pictures: number[] = [];
  Object.assign(globalThis, {
    createImageBitmap: async (blob: Blob) => {
      pictures.push(blob.size);
      return { width: 8, height: 8, close: () => undefined };
    },
  });
  const it = await shown('/m/one.gltf', { '/m/one.gltf': gltfInOne() });
  expect([it.told.facts, pictures.length, now.urls.size]).toEqual(['2.6K triangles', 1, 0]);
  expect(pictures[0]).toBeGreaterThan(50);
  it.shown.dispose();
});

test('what is missing beside it is named, and what is packed for a decoder is said', async () => {
  using now = page();
  const told = async (file: string, files: typeof FILES) => {
    const thrown = await shown(file, files).catch((error: unknown) => error);
    return toldIn(thrown);
  };
  expect(await told('/m/ring.gltf', { '/m/ring.gltf': parts['ring.gltf'] })).toEqual({
    reason: 'missing',
    vars: { name: 'ring parts.bin' },
  });
  const packed = JSON.stringify({ extensionsRequired: ['KHR_draco_mesh_compression'] });
  expect((await told('/a.gltf', { '/a.gltf': packed })).reason).toBe('packedModel');
  expect((await told('/a.gltf', { '/a.gltf': '{' })).reason).toBe('broken');
  expect(now.urls.size).toBe(0);
});

test('without a graphics card it says that', async () => {
  using _ = page();
  const { stage, hooks } = aStage('/m/ring.glb', FILES);
  const none = async () => ({
    ...(await kit()),
    rendererFor: () => {
      throw new RangeError('no WebGL');
    },
  });
  const thrown = await modelBy(none)(stage, hooks).catch((error: unknown) => error);
  expect(toldIn(thrown).reason).toBe('noGraphics');
});
