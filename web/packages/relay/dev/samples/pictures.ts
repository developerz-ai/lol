// Pictures: of hills, and two that are drawn with words.
import { deflateSync } from 'node:zlib';
import { type Bytes, bytesOf, joined, number32 } from './bytes';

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
export const picture = (width = 960, height = 600): Bytes =>
  png(width, height, (x, y) => {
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
