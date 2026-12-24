import { expect, test } from 'bun:test';
import { join } from 'node:path';

// libc++ 22, linked into lol on macOS (docs/decisions/022-macos-arm64.md), overruns the 256 bytes
// format_to(back_inserter(s), …) writes through when a string argument ends right at their end. No
// test on Linux shows it: its library is another. std::format has no such buffer.
test('src/ appends with std::format, never with format_to', async () => {
  const root = join(import.meta.dir, '../..');
  const found: string[] = [];
  for await (const path of new Bun.Glob('src/**/*.{cpp,hpp}').scan(root)) {
    const text = await Bun.file(join(root, path)).text();
    text.split('\n').forEach((line, i) => {
      if (/\bformat_to(_n)?\(/.test(line)) found.push(`${path}:${i + 1}`);
    });
  }
  expect(found).toEqual([]);
});
