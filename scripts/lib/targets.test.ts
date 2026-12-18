import { expect, test } from 'bun:test';
import { targetsFor } from './scope';

test("the caller's ctest args may pick any test: everything is built", () => {
  expect(targetsFor(['-R', 'embed'], true)).toBeUndefined();
});

test('module labels need only the unit binary; the fast tests also lol and the kernel bench', () => {
  expect(targetsFor(['-LE', 'slow|e2e', '-L', '^(net|store)$'], false)).toEqual(['lol_tests']);
  expect(targetsFor(['-LE', 'slow|e2e'], false)).toEqual(['lol_tests', 'lol', 'lol_bench_kernels']);
});
