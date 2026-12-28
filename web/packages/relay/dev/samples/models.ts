// One model in the five formats that are drawn.
import { type Bytes, bytesOf, joined, number32 } from './bytes';
import { png } from './pictures';

type Point = readonly [number, number, number];

/** A ring with a twist, as corners, normals and faces. */
const ring = (around = 72, across = 18) => {
  const positions: Point[] = [];
  const normals: Point[] = [];
  const faces: Point[] = [];
  for (let i = 0; i < around; i += 1) {
    const u = (i / around) * 2 * Math.PI;
    for (let j = 0; j < across; j += 1) {
      const v = (j / across) * 2 * Math.PI + u;
      const [side, up] = [Math.cos(v) * 0.42, Math.sin(v) * 0.24];
      positions.push([Math.cos(u) * (1 + side), up, Math.sin(u) * (1 + side)]);
      const normal: Point = [Math.cos(v) * 0.24, Math.sin(v) * 0.42, 0];
      const long = Math.hypot(...normal);
      normals.push([
        (Math.cos(u) * normal[0]) / long,
        normal[1] / long,
        (Math.sin(u) * normal[0]) / long,
      ]);
      const [a, b] = [i * across + j, i * across + ((j + 1) % across)];
      const [c, d] = [
        ((i + 1) % around) * across + j,
        ((i + 1) % around) * across + ((j + 1) % across),
      ];
      faces.push([a, b, c], [b, d, c]);
    }
  }
  return { positions, normals, faces };
};

const floats = (points: readonly Point[]): Bytes =>
  new Uint8Array(Float32Array.from(points.flat()).buffer);

const gltfOf = (buffer: { readonly byteLength: number; readonly uri?: string }, image?: string) => {
  const { positions, normals, faces } = ring();
  const [at, length] = [positions.length * 12, normals.length * 12];
  const bounds = (pick: (...all: number[]) => number) =>
    [0, 1, 2].map((axis) => pick(...positions.map((point) => point[axis] ?? 0)));
  return {
    asset: { version: '2.0' },
    scene: 0,
    scenes: [{ nodes: [0] }],
    nodes: [{ mesh: 0 }],
    meshes: [{ primitives: [{ attributes: { POSITION: 0, NORMAL: 1 }, indices: 2, material: 0 }] }],
    materials: [
      {
        pbrMetallicRoughness: {
          baseColorFactor: [0.22, 0.45, 0.72, 1],
          metallicFactor: 0.1,
          roughnessFactor: 0.35,
        },
      },
    ],
    buffers: [buffer],
    bufferViews: [
      { buffer: 0, byteOffset: 0, byteLength: at },
      { buffer: 0, byteOffset: at, byteLength: length },
      { buffer: 0, byteOffset: at + length, byteLength: faces.length * 12 },
    ],
    accessors: [
      {
        bufferView: 0,
        componentType: 5126,
        count: positions.length,
        type: 'VEC3',
        min: bounds(Math.min),
        max: bounds(Math.max),
      },
      { bufferView: 1, componentType: 5126, count: normals.length, type: 'VEC3' },
      { bufferView: 2, componentType: 5125, count: faces.length * 3, type: 'SCALAR' },
    ],
    ...(image === undefined ? {} : { images: [{ uri: image }], textures: [{ source: 0 }] }),
  };
};

const ringBytes = (): Bytes => {
  const { positions, normals, faces } = ring();
  return joined(
    floats(positions),
    floats(normals),
    new Uint8Array(Uint32Array.from(faces.flat()).buffer),
  );
};

export const glb = (): Bytes => {
  const data = ringBytes();
  const text = JSON.stringify(gltfOf({ byteLength: data.length }));
  const json = bytesOf(text.padEnd(Math.ceil(text.length / 4) * 4));
  return joined(
    ...[0x46546c67, 2, 28 + json.length + data.length, json.length, 0x4e4f534a].map((value) =>
      number32(value, true),
    ),
    json,
    number32(data.length, true),
    number32(0x004e4942, true),
    data,
  );
};

/** With its numbers in a file beside it, and a picture at an address that must not be asked. */
export const gltf = (): { readonly 'ring.gltf': Bytes; readonly 'ring parts.bin': Bytes } => {
  const data = ringBytes();
  const model = gltfOf(
    { byteLength: data.length, uri: 'ring%20parts.bin' },
    'https://example.com/who-looks.png',
  );
  return { 'ring.gltf': bytesOf(JSON.stringify(model, null, 1)), 'ring parts.bin': data };
};

/** With all of it in the one file, as many programs write it: its numbers and its picture as text. */
export const gltfInOne = (): Bytes => {
  const data = ringBytes();
  const inPlace = (type: string, bytes: Uint8Array): string =>
    `data:${type};base64,${Buffer.from(bytes).toString('base64')}`;
  const dots = png(8, 8, (x, y) => [250 * x, 180, 250 * y, 255]);
  const model = gltfOf(
    { byteLength: data.length, uri: inPlace('application/octet-stream', data) },
    inPlace('image/png', dots),
  );
  const [material] = model.materials;
  Object.assign(material?.pbrMetallicRoughness ?? {}, { baseColorTexture: { index: 0 } });
  return bytesOf(JSON.stringify(model));
};

export const stl = (): Bytes => {
  const { positions, faces } = ring();
  const out = new Uint8Array(84 + faces.length * 50);
  const data = new DataView(out.buffer);
  data.setUint32(80, faces.length, true);
  faces.forEach((face, at) => {
    face.forEach((corner, nth) => {
      const [x, y, z] = positions[corner] ?? [0, 0, 0];
      // Its up is the third number, as a printer has it.
      [x, -z, y].forEach((value, axis) => {
        data.setFloat32(84 + at * 50 + 12 + nth * 12 + axis * 4, value, true);
      });
    });
  });
  return out;
};

export const obj = (): Bytes => {
  const { positions, faces } = ring(24, 8);
  const rows = [
    ...positions.map((point) => `v ${point.map((value) => value.toFixed(4)).join(' ')}`),
    ...faces.map((face) => `f ${face.map((corner) => corner + 1).join(' ')}`),
  ];
  return bytesOf(`# a ring\n${rows.join('\n')}\n`);
};

/** A cloud of points with colours, as a scanner writes one. */
export const ply = (): Bytes => {
  const { positions } = ring(140, 40);
  const rows = positions.map(
    ([x, y, z]) =>
      `${x.toFixed(4)} ${y.toFixed(4)} ${z.toFixed(4)} ${[x, y * 3, z].map((value) => Math.round(140 + 80 * value)).join(' ')}`,
  );
  const properties = [
    ...['x', 'y', 'z'].map((name) => `property float ${name}`),
    ...['red', 'green', 'blue'].map((name) => `property uchar ${name}`),
  ];
  return bytesOf(
    `ply\nformat ascii 1.0\nelement vertex ${rows.length}\n${properties.join('\n')}\nend_header\n${rows.join('\n')}\n`,
  );
};
