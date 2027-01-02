import { expect, test } from 'bun:test';
import { run } from './exec';
import { canFixAddresses, fixedAddresses } from './fixed-addresses';

const ADDR_NO_RANDOMIZE = 0x0040000;

test.if(canFixAddresses())('what it starts starts its own at fixed addresses too', async () => {
  const own = ['sh', '-c', 'cat /proc/self/personality'];
  const flags = async (argv: readonly string[]): Promise<number> =>
    Number.parseInt((await run(argv)).stdout, 16) & ADDR_NO_RANDOMIZE;
  expect(await flags(fixedAddresses(own))).toBe(ADDR_NO_RANDOMIZE);
});

test("the exit code stays the command's own", async () => {
  expect((await run(fixedAddresses(['sh', '-c', 'exit 7']))).code).toBe(7);
});
