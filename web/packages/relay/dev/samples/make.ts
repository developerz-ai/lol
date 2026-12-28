// Small files of the kinds the page can show, made here byte by byte: a picture, a PDF, a Word file,
// a model in five formats, a sound. For a scripted server, and for tests of the viewers.
// The two clips beside this file were made with ffmpeg from its own test picture:
//   ffmpeg -f lavfi -i testsrc2=size=480x270:rate=15:duration=8 -f lavfi -i sine=frequency=330 clip.mp4
import { deflateSync } from 'node:zlib';

export type Bytes = Uint8Array<ArrayBuffer>;

const bytesOf = (text: string): Bytes => new TextEncoder().encode(text);

const joined = (...parts: readonly Uint8Array[]): Bytes => {
  const out = new Uint8Array(parts.reduce((sum, { length }) => sum + length, 0));
  let at = 0;
  for (const part of parts) {
    out.set(part, at);
    at += part.length;
  }
  return out;
};

const number32 = (value: number, isLittle: boolean): Bytes => {
  const out = new Uint8Array(4);
  new DataView(out.buffer).setUint32(0, value, isLittle);
  return out;
};

/** `draw` says the red, green, blue and what covers, each to 255, at a place from 0 to 1. */
export const png = (
  width: number,
  height: number,
  draw: (x: number, y: number) => readonly [number, number, number, number],
): Bytes => {
  const chunk = (type: string, data: Uint8Array): Bytes => {
    const body = joined(bytesOf(type), data);
    return joined(number32(data.length, false), body, number32(Bun.hash.crc32(body), false));
  };
  const rows = new Uint8Array((width * 4 + 1) * height);
  for (let y = 0; y < height; y += 1) {
    for (let x = 0; x < width; x += 1) {
      rows.set(draw(x / width, y / height), y * (width * 4 + 1) + 1 + x * 4);
    }
  }
  const head = joined(
    number32(width, false),
    number32(height, false),
    new Uint8Array([8, 6, 0, 0, 0]),
  );
  return joined(
    new Uint8Array([0x89, 0x50, 0x4e, 0x47, 13, 10, 26, 10]),
    chunk('IHDR', head),
    chunk('IDAT', new Uint8Array(deflateSync(rows))),
    chunk('IEND', new Uint8Array()),
  );
};

/** Hills under a sun, clear at the top. */
export const picture = (): Bytes =>
  png(960, 600, (x, y) => {
    const hill = 0.62 + 0.12 * Math.sin(x * 7) + 0.03 * Math.sin(x * 31);
    if (y > hill) return [40 + 60 * x, 110 - 40 * (y - hill), 80, 255];
    if (Math.hypot(x - 0.72, (y - 0.3) * 0.62) < 0.07) return [250, 200, 90, 255];
    return [120 + 90 * y, 170 + 40 * y, 230, Math.min(255, 700 * y)];
  });

export const drawing = (): Bytes =>
  bytesOf(`<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 240 160" width="240" height="160">
  <script>document.documentElement.dataset.ran = 'yes'; top.ran = true</script>
  <rect x="20" y="30" width="90" height="60" rx="8" fill="#3b6fb5"/>
  <rect x="130" y="70" width="90" height="60" rx="8" fill="#3f8f5b"/>
  <path d="M110 60h10a10 10 0 0 1 10 10v30" fill="none" stroke="#888" stroke-width="3"/>
  <text x="65" y="65" fill="#fff" font-family="sans-serif" font-size="14" text-anchor="middle">order</text>
  <text x="175" y="105" fill="#fff" font-family="sans-serif" font-size="14" text-anchor="middle">refund</text>
</svg>
`);

/** In white and in black on nothing: neither may be lost, by day or by night. */
export const mark = (): Bytes =>
  bytesOf(`<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100" width="200" height="100">
  <circle cx="55" cy="50" r="32" fill="none" stroke="#fff" stroke-width="10"/>
  <path d="M120 18v64h48" fill="none" stroke="#000" stroke-width="10"/>
</svg>
`);

export const guide = (): Bytes =>
  bytesOf(`---
title: Refunds
owner: orders
---
# Refunds

How an order goes back, and what the [code](../src/refund.ts#L2) does for it. The *whole* story is in
[the report](report.pdf); **the short one** is here. See also [what is left](#what-is-left-to-do),
[the shop](https://example.com/shop) and \`refund()\`.

![An order and its refund](orders.svg)

## Who pays

| Reason        | Who     |   Share |
|---------------|:-------:|--------:|
| Damaged       | carrier |  100 %  |
| Wrong size    | shop    |   50 %  |
| Changed minds | nobody  |     –   |

> A refund is final. Ask before you send one.

## How it is done

1. Look the order up.
2. Send the money:

   \`\`\`ts
   // At most once, whoever asks.
   const refund = async (id: string): Promise<number> => {
     const order = await find(id);
     return order.paid ? send(order, 100) : 0;
   };
   \`\`\`

3. Tell the customer.

\`\`\`bash
bun run refund --order 1204   # asks first
\`\`\`

## What is left to do

- [x] Refund to a card
- [ ] Refund to an account
  - [ ] in another currency

![Hills behind the shop](./hills.png)

![build](https://example.com/who-looks.svg)
<p align="center"><img src="https://example.com/raw.png" onerror="ran = true"> <b>raw</b></p>
<script>ran = true</script>
`);

/** Pages of words with a link on the first one, to a page and to the net. */
export const pdf = (pages = 5): Bytes => {
  const objects: string[] = [];
  const add = (body: string): number => objects.push(body);
  const kids = Array.from({ length: pages }, (_, at) => `${5 + at * 2} 0 R`).join(' ');
  add('<< /Type /Catalog /Pages 2 0 R >>');
  add(`<< /Type /Pages /Kids [${kids}] /Count ${pages} >>`);
  add('<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>');
  add('<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>');
  const line = 'Orders that were sent back, and what became of them.';
  for (let page = 1; page <= pages; page += 1) {
    const text = Array.from({ length: 24 }, (_, row) => `(${row + 1}. ${line}) Tj T*`).join('\n');
    const stream = `BT /F2 24 Tf 72 720 Td (Report, page ${page}) Tj ET
BT /F1 12 Tf 72 680 Td 20 TL
${text}
ET
0.25 0.45 0.7 rg 72 90 ${80 + page * 60} 24 re f`;
    const links =
      page === 1
        ? `/Annots [
  << /Type /Annot /Subtype /Link /Rect [72 676 300 692] /Border [0 0 0] /A << /S /URI /URI (https://example.com/orders) >> >>
  << /Type /Annot /Subtype /Link /Rect [72 656 300 672] /Border [0 0 0] /Dest [${5 + (pages - 1) * 2} 0 R /Fit] >>
  << /Type /Annot /Subtype /Link /Rect [72 636 300 652] /Border [0 0 0] /A << /S /JavaScript /JS (globalThis.ran = true) >> >>
]`
        : '';
    add(
      `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents ${6 + (page - 1) * 2} 0 R /Resources << /Font << /F1 3 0 R /F2 4 0 R >> >> ${links} >>`,
    );
    add(`<< /Length ${stream.length} >>\nstream\n${stream}\nendstream`);
  }
  let out = '%PDF-1.7\n';
  const places = objects.map((body, at) => {
    const place = out.length;
    out += `${at + 1} 0 obj\n${body}\nendobj\n`;
    return place;
  });
  const table = out.length;
  const rows = places.map((place) => `${String(place).padStart(10, '0')} 00000 n \n`).join('');
  out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n${rows}trailer\n<< /Size ${objects.length + 1} /Root 1 0 R >>\nstartxref\n${table}\n%%EOF\n`;
  return bytesOf(out);
};

/** Packed, with what a zip says of each: the reader of the page has to unpack it. */
export const zip = (files: Readonly<Record<string, Uint8Array | string>>): Bytes => {
  const heads: Uint8Array[] = [];
  const list: Uint8Array[] = [];
  let at = 0;
  for (const [name, content] of Object.entries(files)) {
    const bytes = typeof content === 'string' ? bytesOf(content) : content;
    const packed = new Uint8Array(Bun.deflateSync(bytes as Bytes));
    const named = bytesOf(name);
    const head = new DataView(new ArrayBuffer(30));
    head.setUint32(0, 0x04034b50, true);
    head.setUint16(4, 20, true);
    head.setUint16(8, 8, true);
    head.setUint32(14, Bun.hash.crc32(bytes), true);
    head.setUint32(18, packed.length, true);
    head.setUint32(22, bytes.length, true);
    head.setUint16(26, named.length, true);
    heads.push(new Uint8Array(head.buffer), named, packed);
    const row = new DataView(new ArrayBuffer(46));
    row.setUint32(0, 0x02014b50, true);
    row.setUint16(6, 20, true);
    row.setUint16(10, 8, true);
    row.setUint32(16, head.getUint32(14, true), true);
    row.setUint32(20, packed.length, true);
    row.setUint32(24, bytes.length, true);
    row.setUint16(28, named.length, true);
    row.setUint32(42, at, true);
    list.push(new Uint8Array(row.buffer), named);
    at += 30 + named.length + packed.length;
  }
  const rows = joined(...list);
  const end = new DataView(new ArrayBuffer(22));
  const count = Object.keys(files).length;
  end.setUint32(0, 0x06054b50, true);
  end.setUint16(8, count, true);
  end.setUint16(10, count, true);
  end.setUint32(12, rows.length, true);
  end.setUint32(16, at, true);
  return joined(...heads, rows, new Uint8Array(end.buffer));
};

const W = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main';
const R = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
const PACKAGE = 'http://schemas.openxmlformats.org/package/2006';

export const docx = (): Bytes => {
  const paragraph = (text: string, properties = '', run = ''): string =>
    `<w:p><w:pPr>${properties}</w:pPr><w:r><w:rPr>${run}</w:rPr><w:t xml:space="preserve">${text}</w:t></w:r></w:p>`;
  const heading = (level: number, text: string) =>
    paragraph(text, `<w:pStyle w:val="Heading${level}"/>`);
  const item = (text: string, list: number) =>
    paragraph(text, `<w:numPr><w:ilvl w:val="0"/><w:numId w:val="${list}"/></w:numPr>`);
  const row = (...cells: readonly string[]): string =>
    `<w:tr>${cells.map((cell) => `<w:tc><w:tcPr><w:tcW w:w="3000" w:type="dxa"/></w:tcPr>${paragraph(cell)}</w:tc>`).join('')}</w:tr>`;
  const edges = ['top', 'left', 'bottom', 'right', 'insideH', 'insideV']
    .map((edge) => `<w:${edge} w:val="single" w:sz="4" w:color="999999"/>`)
    .join('');
  const image = `<w:p><w:r><w:drawing><wp:inline xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"><wp:extent cx="3810000" cy="2381250"/><a:graphic xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main"><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:pic xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:blipFill><a:blip r:embed="rId3"/></pic:blipFill><pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="3810000" cy="2381250"/></a:xfrm></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>`;
  const link = (id: string, text: string) =>
    `<w:p><w:hyperlink r:id="${id}"><w:r><w:t>${text}</w:t></w:r></w:hyperlink></w:p>`;
  const style = (level: number, size: number) =>
    `<w:style w:type="paragraph" w:styleId="Heading${level}"><w:name w:val="heading ${level}"/><w:pPr><w:spacing w:before="240" w:after="120"/><w:outlineLvl w:val="${level - 1}"/></w:pPr><w:rPr><w:b/><w:sz w:val="${size}"/></w:rPr></w:style>`;
  const list = (id: number, format: string, text: string) =>
    `<w:abstractNum w:abstractNumId="${id}"><w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="${format}"/><w:lvlText w:val="${text}"/><w:pPr><w:ind w:left="720" w:hanging="360"/></w:pPr></w:lvl></w:abstractNum>`;
  return zip({
    '[Content_Types].xml': `<Types xmlns="${PACKAGE}/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Default Extension="png" ContentType="image/png"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>`,
    '_rels/.rels': `<Relationships xmlns="${PACKAGE}/relationships"><Relationship Id="rId1" Type="${R}/officeDocument" Target="word/document.xml"/></Relationships>`,
    'word/_rels/document.xml.rels': `<Relationships xmlns="${PACKAGE}/relationships"><Relationship Id="rId1" Type="${R}/styles" Target="styles.xml"/><Relationship Id="rId2" Type="${R}/numbering" Target="numbering.xml"/><Relationship Id="rId3" Type="${R}/image" Target="media/image1.png"/><Relationship Id="rId4" Type="${R}/hyperlink" Target="https://example.com/orders" TargetMode="External"/><Relationship Id="rId5" Type="${R}/hyperlink" Target="javascript:void(globalThis.ran=true)" TargetMode="External"/></Relationships>`,
    'word/styles.xml': `<w:styles xmlns:w="${W}"><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri"/><w:sz w:val="22"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after="160" w:line="259" w:lineRule="auto"/></w:pPr></w:pPrDefault></w:docDefaults>${style(1, 40)}${style(2, 28)}</w:styles>`,
    'word/numbering.xml': `<w:numbering xmlns:w="${W}">${list(1, 'bullet', '•')}${list(2, 'decimal', '%1.')}<w:num w:numId="1"><w:abstractNumId w:val="1"/></w:num><w:num w:numId="2"><w:abstractNumId w:val="2"/></w:num></w:numbering>`,
    'word/media/image1.png': picture(),
    'word/document.xml': `<w:document xmlns:w="${W}" xmlns:r="${R}"><w:body>
${heading(1, 'Refunds in the first quarter')}
${paragraph('Of 1,204 orders 37 came back. Most of them were damaged on their way, and two were never sent.')}
${heading(2, 'What we do')}
${item('The parcel is weighed when it leaves.', 1)}${item('A photo shows how it was packed.', 1)}${item('The money goes back the same day.', 1)}
${heading(2, 'In this order')}
${item('Ask for a photo.', 2)}${item('Send the new one.', 2)}
${heading(2, 'By month')}
<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/><w:tblBorders>${edges}</w:tblBorders></w:tblPr><w:tblGrid><w:gridCol w:w="3000"/><w:gridCol w:w="3000"/><w:gridCol w:w="3000"/></w:tblGrid>
${row('Month', 'Orders', 'Back')}${row('January', '380', '14')}${row('February', '402', '12')}${row('March', '422', '11')}</w:tbl>
${paragraph('')}${image}
${link('rId4', 'All orders on the web')}${link('rId5', 'A link that is none')}
<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1417" w:right="1417" w:bottom="1134" w:left="1417"/></w:sectPr>
</w:body></w:document>`,
  });
};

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

/** Three notes, a second each. */
export const wav = (): Bytes => {
  const rate = 8000;
  const samples = Int16Array.from({ length: rate * 3 }, (_, at) => {
    const note = [262, 330, 392][Math.floor(at / rate)] ?? 0;
    return 8000 * Math.sin((2 * Math.PI * note * at) / rate) * (1 - (at % rate) / rate);
  });
  const data = new Uint8Array(samples.buffer);
  const head = new DataView(new ArrayBuffer(44));
  const text = (at: number, letters: string): void =>
    [...letters].forEach((letter, nth) => void head.setUint8(at + nth, letter.charCodeAt(0)));
  text(0, 'RIFF');
  head.setUint32(4, 36 + data.length, true);
  text(8, 'WAVEfmt ');
  head.setUint32(16, 16, true);
  head.setUint16(20, 1, true);
  head.setUint16(22, 1, true);
  head.setUint32(24, rate, true);
  head.setUint32(28, rate * 2, true);
  head.setUint16(32, 2, true);
  head.setUint16(34, 16, true);
  text(36, 'data');
  head.setUint32(40, data.length, true);
  return joined(new Uint8Array(head.buffer), data);
};

const clip = async (name: string): Promise<Bytes> =>
  Bun.file(new URL(name, import.meta.url)).bytes();

/** All of them, by the names they have on a scripted server; each is made when it is asked for. */
export const SAMPLES: Readonly<Record<string, () => Bytes | Promise<Bytes>>> = {
  'assets/hills.png': picture,
  'assets/orders.svg': drawing,
  'assets/mark.svg': mark,
  'assets/guide.md': guide,
  'assets/clip.mp4': () => clip('clip.mp4'),
  'assets/clip.webm': () => clip('clip.webm'),
  'assets/notes.wav': wav,
  'assets/report.pdf': pdf,
  'assets/refunds.docx': docx,
  'assets/ring.glb': glb,
  'assets/ring.gltf': () => gltf()['ring.gltf'],
  'assets/ring parts.bin': () => gltf()['ring parts.bin'],
  'assets/ring in one.gltf': gltfInOne,
  'assets/ring.stl': stl,
  'assets/ring.obj': obj,
  'assets/scan.ply': ply,
};
