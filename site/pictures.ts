// Draws the two pictures that have to be PNG: og.png, which chats and social sites show beside a
// link (they take no SVG), and apple-touch-icon.png.
// Usage: bun site/pictures.ts     needs Chrome or Chromium; look at both, commit them
//
// Committed and not made by the build: that would put a browser into the deploy for two pictures
// that change with the words on them. Each carries the hash of what it was drawn from, and a test
// fails when that has changed.

import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const read = (path: string) => readFileSync(join(import.meta.dir, path), "utf8");

// What each picture is drawn from: its size and its page. The words are the landing page's own.
export function sources(): { file: string; width: number; height: number; html: string }[] {
  const landing = read("landing.html");
  const words = (what: RegExp) => landing.match(what)?.[1] ?? "";
  const [line, command] = [words(/<h1>(.*?)<\/h1>/), words(/<code id="cmd">(.*?)<\/code>/).replace("{{site}}", "https://developerz-ai.github.io/lol/")];
  if (!line || !command) throw new Error("site/landing.html: no headline or no install command for the picture");
  const page = (css: string, body: string) => `<!doctype html><meta charset="utf-8"><style>*{margin:0;box-sizing:border-box}html{overflow:hidden}body{background:#131317;color:#ececf1;${css}</style>${body}`;
  return [
    {
      file: join(import.meta.dir, "og.png"), width: 1200, height: 630,
      html: page(
        'height:630px;padding:76px 80px;display:flex;flex-direction:column;justify-content:space-between;font-family:Inter,Roboto,sans-serif}svg{height:140px;align-self:flex-start}h1{font-size:88px;line-height:1.12;letter-spacing:-.03em;font-weight:800}p{font:26px "JetBrains Mono","DejaVu Sans Mono",monospace;padding:20px 26px;border:2px solid #55555f;border-radius:10px;align-self:flex-start}',
        `${read("../docs/assets/logo-dark.svg")}<h1>${line.replace(". ", ".<br>")}</h1><p>${command}</p>`,
      ),
    },
    { file: join(import.meta.dir, "apple-touch-icon.png"), width: 180, height: 180, html: page("background:#18181d;height:180px;display:grid;place-items:center}svg{width:126px}", read("../docs/assets/logo-dark.svg")) },
  ];
}

export const hashOf = (html: string) => new Bun.CryptoHasher("sha256").update(html).digest("hex").slice(0, 16);

// A PNG with a text chunk after its header: IHDR is always the first, 25 bytes behind the signature.
export function stamped(png: Uint8Array, text: string): Uint8Array {
  const body = Buffer.from(`tEXtSource\0${text}`, "latin1");
  const chunk = Buffer.alloc(body.length + 8);
  chunk.writeUInt32BE(body.length - 4, 0);
  body.copy(chunk, 4);
  chunk.writeUInt32BE(Bun.hash.crc32(body), body.length + 4);
  return Buffer.concat([png.subarray(0, 33), chunk, png.subarray(33)]);
}

if (import.meta.main) {
  for (const { file, width, height, html } of sources()) {
    await using view = new Bun.WebView({ width, height, backend: "chrome" });
    await view.navigate(`data:text/html;base64,${Buffer.from(html).toBase64()}`);
    // The size of the window has its frame in it; the picture's is that of the page.
    await view.cdp("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: false });
    const shot = await view.screenshot({ format: "png" });
    const png = stamped(new Uint8Array(await new Response(shot).arrayBuffer()), hashOf(html));
    writeFileSync(file, png);
    console.log(`site: ${(png.length / 1024).toFixed(0)} KB → ${file}`);
  }
}
