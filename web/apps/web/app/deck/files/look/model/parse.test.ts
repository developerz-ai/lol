import { expect, test } from '@ultimat3/testing';
import { obj, ply, stl } from '../../../../../../../packages/relay/dev/samples/make';
import { stillIn } from '../still';
import { parse, parseAside, serve } from './parse';

const text = (words: string) => new TextEncoder().encode(words).buffer;

test('triangles of an STL get the light of their own side, whatever it says of them', async () => {
  const [shape] = await parse('stl', stl().buffer);
  expect([shape?.is, shape?.position.length]).toEqual(['mesh', 72 * 18 * 2 * 9]);
  // The file has zeros there, as many programs write.
  const [x = 0, y = 0, z = 0] = shape?.normal ?? [];
  expect(Math.hypot(x, y, z)).toBeCloseTo(1);
});

test('an OBJ has meshes, lines and points', async () => {
  expect((await parse('obj', obj().buffer)).map(({ is }) => is)).toEqual(['mesh']);
  const [lines] = await parse('obj', text('v 0 0 0\nv 1 0 0\nv 1 1 0\nl 1 2 3\n'));
  expect([lines?.is, lines?.position.length]).toEqual(['lines', 12]);
  const [points] = await parse('obj', text('v 0 0 0\nv 1 0 0\np 1\np 2\n'));
  expect(points?.is).toBe('points');
  // A compiled one has the same ending, and enough of a face in it now and then.
  const compiled = text('\x7fELF\0\nv 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\n');
  expect(await parse('obj', compiled)).toEqual([]);
});

test('a PLY without faces is a cloud with its colours, one with faces a mesh', async () => {
  const [cloud] = await parse('ply', ply().buffer);
  expect([cloud?.is, cloud?.normal, cloud?.index]).toEqual(['points', undefined, undefined]);
  // From 0 to 1, however the file counts them.
  expect(Math.max(...(cloud?.color ?? []))).toBeLessThanOrEqual(1);
  expect(Math.max(...(cloud?.color ?? []))).toBeGreaterThan(0.5);
  const head = 'ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\n';
  const file = `${head}property float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n`;
  const [mesh] = await parse('ply', text(file));
  expect([mesh?.is, [...(mesh?.index ?? [])]]).toEqual(['mesh', [0, 1, 2]]);
  expect([...(mesh?.normal ?? [])]).toEqual([0, 0, 1, 0, 0, 1, 0, 0, 1]);
});

/** A worker that is this script in the same thread. */
class HereWorker {
  static ended = 0;
  onmessage: ((event: { readonly data: unknown }) => void) | null = null;
  onerror: (() => void) | null = null;
  readonly scope: Parameters<typeof serve>[0] = {
    onmessage: null,
    postMessage: (data) => this.onmessage?.({ data }),
  };
  constructor() {
    serve(this.scope);
  }
  postMessage(data: never): void {
    this.scope.onmessage?.({ data });
  }
  terminate(): void {
    HereWorker.ended += 1;
  }
}

test('it is parsed in a worker, which ends with the answer, with a failure and with the window', async () => {
  const { Worker: before } = globalThis;
  HereWorker.ended = 0;
  globalThis.Worker = HereWorker as never;
  try {
    const { signal } = new AbortController();
    const shapes = await parseAside('obj', obj().buffer, stillIn(signal));
    expect([shapes.length, HereWorker.ended]).toEqual([1, 1]);
    await expect(parseAside('ply', text('nothing'), stillIn(signal))).rejects.toThrow();
    expect(HereWorker.ended).toBe(2);

    globalThis.Worker = class extends HereWorker {
      override postMessage(): void {}
    } as never;
    const closing = new AbortController();
    const never = parseAside('stl', text(''), stillIn(closing.signal));
    closing.abort(new RangeError('closed'));
    await expect(never).rejects.toThrow('closed');
    expect(HereWorker.ended).toBe(3);

    globalThis.Worker = class extends HereWorker {
      override postMessage(): void {
        this.onerror?.();
      }
    } as never;
    await expect(parseAside('stl', text(''), stillIn(signal))).rejects.toThrow('stl');
  } finally {
    globalThis.Worker = before;
  }
});
