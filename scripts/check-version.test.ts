// ci/check-version.sh: which tags the release build refuses before it starts.

import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { run } from './lib/exec';

const script = join(import.meta.dir, '..', 'ci', 'check-version.sh');
const code = async (version: string) => (await run(['sh', script, version])).code;

test.each([
  '0.2.0-rc.01',
  '01.2.3',
  '1.2',
  '1.2.3-',
  '1.2.3-a..b',
  '1.2.3-rc.1;id',
  '1.2.3\njunk',
  'v1.2.3',
  '',
])('refuses %p', async (version) => {
  expect(await code(version)).toBe(1);
});

test.each(['0.1.0', '0.2.0-rc.1', '0.0.0-ci.12', '1.0.0-0', '1.0.0-01a', '1.0.0-x-y.7a'])(
  'accepts %p',
  async (version) => {
    expect(await code(version)).toBe(0);
  },
);
