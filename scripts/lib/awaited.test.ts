import { describe, expect, test } from 'bun:test';
import { boundAwaits } from './awaited';

const found = (text: string): string[] =>
  boundAwaits(new Map([['src/a.cpp', text]])).map((one) => one.split(': ')[0] ?? '');

describe('boundAwaits', () => {
  test('each structured binding of a co_await is named with its line', () => {
    const one = '\nauto [ec, n] = co_await read(c);\n';
    expect(found(one)).toEqual(['src/a.cpp:2']);
    expect(found(`/* a\nb */${one}ok();${one}`)).toEqual(['src/a.cpp:3', 'src/a.cpp:5']);
    expect(found(`// a \\\nb${one}`)).toEqual(['src/a.cpp:3']);
    // Lines joined before it, within it and after it.
    expect(found(`a \\\nb \\ \n${one}c \\\nd${one}`)).toEqual(['src/a.cpp:4', 'src/a.cpp:7']);
    expect(found('ok();\nauto [a, \\\n b] = co_await f();\n')).toEqual(['src/a.cpp:2']);
  });

  test.each([
    'const auto [ec] =\n    co_await timer.async_wait(kTuple);',
    'auto&& [a, b] = co_await (one() && two());',
    'if (auto [ec] = co_await dial(); ec) {',
    'auto [a, b] = split(co_await line());',
    'auto [a, b] = Pair{co_await one(), 2};',
    'auto [a, b]{co_await f()};',
    'auto const [a, b] = co_await f();',
    'auto const volatile& [a, b] = co_await f();',
    'static auto\n[a, b] = co_await f();',
    'auto [a [[maybe_unused]], b] = co_await f();',
    '// C:\\dir\nauto [a, b] = co_await f();',
    'auto [a, b] = f("\\\r\n", co_await g());',
    'auto [a, b] = co_\\\nawait f();',
    'auto [a, b](co_await f());',
    'auto [a, b] /* result */ = co_await f();',
    "auto [a, b] = at(1'000, co_await f());",
    'auto [a, b] = co_await run([] { stop(); });',
  ])('it is found however it is written: %s', (text) => {
    expect(found(text)).toHaveLength(1);
  });

  test.each([
    'auto awaited = co_await read(c);\nauto& [ec, n] = awaited;',
    'auto [a, b] = pair();\nco_await done();',
    'const auto [a, b] = with([](H& h) -> awaitable<R> { co_return co_await h.run(); });',
    'auto [a, b] = with([] { if (x) { co_await y(); } });',
    'auto [a, b] = split("co_await");',
    'auto [a, b] = split(R"x(" co_await )x");',
    "auto [a, b] = split('\"', co_awaited, '\"');",
    '// Avoid auto [a, b] = co_await read();',
    '/* auto [a, b] =\n co_await read(); */',
    '// kept on: \\\nauto [a, b] = co_await read();',
    '// kept on: \\\r\nauto [a, b] = co_await read();',
    '// kept on: \\ \t\nauto [a, b] = co_await read();',
    'say("kept on \\ \nauto [a, b] = co_await read();");',
    'say("two \\\\ \nn auto [a, b] = co_await read();");',
    'say("two \\\\\nn auto [a, b] = co_await read();");',
    "at('\\\\\nn', a); // auto [a, b] = co_await read();",
    'say("two \\\\ \n" auto [a, b] = co_await read();");',
    '/\\\n/ auto [a, b] = co_await read();',
    'autos[a] = co_await f();',
  ])('what is right is left alone: %s', (text) => {
    expect(found(text)).toEqual([]);
  });
});
