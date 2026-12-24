import { expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { basename } from "node:path";
import { hashOf, sources, stamped } from "./pictures";

for (const { file, width, height, html } of sources()) {
  test(`${basename(file)} is drawn from the page as it is now (else: bun site/pictures.ts, look at it)`, () => {
    const png = readFileSync(file);
    expect(png.subarray(1, 4).toString()).toBe("PNG");
    expect([png.readUInt32BE(16), png.readUInt32BE(20)]).toEqual([width, height]);
    expect(png.includes(`tEXtSource\0${hashOf(html)}`)).toBe(true);
    expect(png.length).toBeLessThan(100 * 1024); // some chats skip a bigger one
  });
}

test("a stamped picture is still one", async () => {
  const dot = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==", "base64");
  const { width, height } = await new Bun.Image(stamped(dot, "x")).metadata();
  expect([width, height]).toEqual([1, 1]);
});
