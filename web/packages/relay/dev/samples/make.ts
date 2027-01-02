// Small files of the kinds the page can show, made here byte by byte. For a scripted server, and for
// tests of the viewers. Those of one kind are beside this file; a guide, a PDF and a sound are here.
// The two clips beside this file were made with ffmpeg from its own test picture:
//   ffmpeg -f lavfi -i testsrc2=size=480x270:rate=15:duration=8 -f lavfi -i sine=frequency=330 clip.mp4
import { type Bytes, bytesOf, joined } from './bytes';
import { ttf } from './font';
import { glb, gltf, gltfInOne, obj, ply, stl } from './models';
import { training } from './notebook';
import { budget, docx } from './office';
import { stock } from './open';
import { plugin, release } from './packed';
import { sales } from './parquet';
import { drawing, mark, picture } from './pictures';
import { database, log, orders } from './rows';

export type { Bytes } from './bytes';
export { glb, gltf, gltfInOne, obj, ply, stl } from './models';
export { docx } from './office';
export { zip } from './packed';
export { drawing, mark, picture, png } from './pictures';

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
  'assets/orders.csv': orders,
  'assets/server.log': log,
  'assets/budget.xlsx': budget,
  'assets/stock.ods': stock,
  'assets/sales.parquet': sales,
  'assets/training.ipynb': training,
  'assets/app.sqlite': () => database()['app.sqlite'],
  'assets/app.sqlite-wal': () => database()['app.sqlite-wal'],
  'assets/release.tar.gz': release,
  'assets/plugin.zip': plugin,
  'assets/brand.ttf': ttf,
};
