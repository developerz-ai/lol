import { describe, expect, test } from 'bun:test';
import { boundAwaits } from './awaited';

const found = (text: string): string[] =>
  boundAwaits(new Map([['src/a.cpp', text]])).map((one) => one.split(': ')[0] ?? '');

describe('boundAwaits', () => {
  test('a structured binding of a co_await is named with its line, however it is written', () => {
    expect(found('\nauto [ec, n] = co_await read(c);\n')).toEqual(['src/a.cpp:2']);
    expect(found('const auto [ec] =\n    co_await timer.async_wait(kTuple);')).toHaveLength(1);
    expect(found('auto&& [a, b] = co_await (one() && two());')).toHaveLength(1);
    expect(found('if (auto [ec] = co_await dial(); ec) {')).toHaveLength(1);
    expect(found('auto [a, b] = split(co_await line());')).toHaveLength(1);
  });

  test('the value first is right, and so is a co_await that is not of the binding', () => {
    expect(found('auto awaited = co_await read(c);\nauto& [ec, n] = awaited;')).toEqual([]);
    expect(found('auto [a, b] = pair();\nco_await done();')).toEqual([]);
    expect(
      found('const auto [a, b] = with([](H& h) -> awaitable<R> { co_return co_await h.run(); });'),
    ).toEqual([]);
  });
});
