import { describe, expect, test } from 'bun:test';
import { wrongAwaits } from './awaited';

const found = (text: string): string[] =>
  wrongAwaits(new Map([['src/a.cpp', text]])).map((one) => one.split(': ')[0] ?? '');

describe('a structured binding of a co_await', () => {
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

// Built and run at -O0 and -O2: the forms up to `co_return c && co_await b()` with GCC 13.3, 14.4,
// 15.2, 16.0.1 and 16.2, those after it with 13.3 and 14.4 (15 and 16 end with an internal error on
// them). GCC runs the await of each although `c` rules it out; Clang 19 and 22 of none.
describe('a co_await behind a condition', () => {
  test.each([
    'out = c ? co_await s() : v;',
    'out = c ? v : co_await s();',
    'out = c ? co_await of(out + v) : v;',
    'out = take(c ? co_await s() : v);',
    'out += c ? co_await s() : v;',
    'out = (c ? co_await s() : v) + "y";',
    'while (c && co_await b()) {',
    'while (c && !co_await b()) {',
    'for (; c && co_await b();) {',
    '} while (c && co_await b());',
    'while (!(c || co_await b())) {',
    'switch (c ? co_await b() : false) {',
    'co_return c ? co_await s() : v;',
    'co_return c && co_await b();',
    'const auto x = take(c ? co_await s() : v);',
    'const S x = (c ? co_await s() : v) + "y";',
    'const bool x = take(c ? co_await s() : v).empty();',
    'if (take(c ? co_await s() : v).empty()) {',
    'if ((c ? co_await s() : v).empty()) {',
    'k |= c && co_await b();',
    'const bool y = f(c && co_await b());',
    'if (f(c && co_await b())) {',
    'static_cast<void>(c ? co_await s() : v);',
    'const std::pair<S, bool> x{c ? co_await s() : v, true};',
    'const std::pair<S, bool> x(c ? co_await s() : v, true);',
    'const auto x = std::pair{c ? co_await s() : v, true};',
    'looks.at->last = clean ?\n                     co_await merged(own, *out, *clean) :\n                     clean;',
    'case 1:\n    out = c ? co_await s() : v;',
    'if (x) {\n}\nout = c ? co_await s() : v;',
    'run([&]() -> awaitable<S> { co_return c ? co_await s() : v; });',
  ])('GCC runs it whatever the condition says: %s', (text) => {
    expect(found(`${text}\n`)).toHaveLength(1);
  });

  test.each([
    'const auto x = c ? co_await s() : v;',
    'const auto x = c ? v : co_await s();',
    'const bool x = c && co_await b();',
    'const std::expected<S, E> x = c || co_await b();',
    'auto&& x = c ? co_await s() : v;',
    'const auto& x = c ? co_await s() : v;',
    'const bool x = c && (co_await s()).empty();',
    'if (c && co_await b()) {',
    'if (c || !co_await b()) {',
    '} else if (c && co_await b()) {',
    'if (S x = c ? co_await s() : v; x.empty()) {',
    'if (const auto x = get(); x && co_await b()) {',
    'if (c && take(co_await s()).empty()) {',
    'if (c &&\n    co_await b()) {',
    'out = co_await s();',
    'out = co_await (c ? s() : t());',
    'out = co_await of(c ? a : b, d && e);',
    'for (;;) {\n    if (c && d) {\n    }\n    out = co_await s();\n}',
    'const bool c = a && b;\nout = co_await s();',
    'auto&& x = f();\nco_await g(std::move(x));',
    'const auto f = c ? [] { return 1; } : g;\nco_await b();',
    'ok = c && run([&]() -> awaitable<S> { co_return co_await s(); });',
    '// out = c ? co_await s() : v;',
    'while (co_await b()) {',
  ])('it is right, or stands behind none: %s', (text) => {
    expect(found(`${text}\n`)).toEqual([]);
  });
});
