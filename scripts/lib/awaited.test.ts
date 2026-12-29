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

test.each([
  'while (c and co_await b()) {',
  'while ((c)and co_await b()) {',
  'out = c or(co_await b());',
  'const bool x = not co_await b();',
])('an operator spelled as a word is asked for as a sign, which the rule reads: %s', (text) => {
  expect(wrongAwaits(new Map([['src/a.cpp', text]]))).toEqual([
    expect.stringContaining('src/a.cpp:1: write `&&`, `||` and `!`'),
  ]);
});

test('and as a word of a comment, of a text or of a name it is none', () => {
  expect(found('co_await b("this and that"); // or not\nauto band = or_else(is_not);')).toEqual([]);
  expect(found('co_await b();\nreturn c and d;')).toEqual([]); // beside no co_await it is right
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
    'const bool x = c && (co_await s()).empty();',
    'if (c && co_await b()) {',
    'if (c || !co_await b()) {',
    '} else if (c && co_await b()) {',
    'if (const auto x = c ? co_await s() : v; x.empty()) {',
    'if (const auto x = get(); x && co_await b()) {',
    'if (c && take(co_await s()).empty()) {',
    'if (c &&\n    co_await b()) {',
    'out = co_await s();',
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

// Each form built and run by itself, at -O0 and -O2, with GCC 13.3, 15.2 (Alpine 3.23, the release's)
// and 16.0.1, and Clang 19, which gets all of them right. `make()` and the co_awaits count how often
// they ran, `c` rules out what it guards.
describe('what a condition guards, in a statement with a co_await', () => {
  test.each([
    // Beside the co_await, on either side of it, and in what it awaits.
    'out = take(c ? one(make()) : b, co_await s());',
    'out = take(co_await s(), c ? one(make()) : b);',
    'out = (c ? one(make()) : b) + co_await s();',
    'k = both(c && full(make()), co_await s());',
    'k = sum(co_await n(), c ? lent(make()) : 2) > 0;',
    'out = join(T{c ? one(make()) : b, co_await s()});',
    'out = grid[c ? one(make()) : b, co_await s()];',
    'out = co_await of(c ? make() + "x" : "none");',
    'const auto x = co_await of(c ? make() + "x" : "none");',
    'if (const int r = co_await length(c ? make() + "x" : "none"); r) {',
    'co_return co_await of(c ? make() + "x" : "none");',
    'k = co_await flag(c && h.lazy == by);', // makes a By of h.lazy
    'if (co_await t() && c && full(make())) {',
    'out = co_await (c ? of(one(make())) : s());',
    // Behind it, where the condition is not turned into statements as a whole.
    'while (c && len(make()) > 0 && co_await t()) {',
    'if (c && co_await t() && d) {',
    'if (c && co_await t() || k) {',
    'if (c && co_await t() || co_await t()) {',
    'if (c || !co_await t() || co_await t()) {',
    'const bool x = c && co_await t() && d;',
    'if (k = c && co_await t()) {',
    'if (out = c ? co_await s() : b; d) {',
    'const auto x = y = c ? co_await s() : b;',
    'const auto x = co_await t() ? c ? co_await s() : a : b;',
    // The value is converted, or copied: what is asked too late is what that is made of.
    'const std::optional<S> x = c ? co_await s() : b;',
    'const std::optional<bool> x = c && co_await t();',
    'const bool x = c ? co_await length(a) : 0;',
    'const auto x = c ? a : *co_await at(b);',
    'const auto x = c ? a : deref(co_await at(b));',
    'const auto x = c ? a : co_await t() ? b : v;',
    'auto&& x = c ? co_await s() : b;', // with GCC 15 and 16, as the next one
    'const auto& x = c ? co_await s() : b;',
  ])('GCC makes it all the same: %s', (text) => {
    expect(found(`${text}\n`)).toHaveLength(1);
  });

  test.each([
    'out = co_await of(c ? make() : b);',
    'out = co_await of(c ? std::move(a) : b);',
    'out = co_await of(c ? "a" + a : "none");',
    'k = co_await flag(c && h.num > 0);',
    'n = co_await length(a, c ? std::min(m, 7) : 0);',
    'out = co_await of(c && (d || k) ? a : b);',
    'if (co_await t() && c && !v.empty()) {',
    'const S x = c ? co_await s() : b;',
    'static const bool x = c && co_await t();',
    'if (c ? co_await t() : k) {',
    'const auto x = c ? d ? co_await s() : a : b;',
    'out = co_await (c ? s() : t());',
  ])('GCC is right, but the text does not tell this from the forms above: %s', (text) => {
    expect(found(`${text}\n`)).toHaveLength(1);
  });

  test.each([
    'out = take(c ? a : b, co_await s());',
    'out = take(co_await s(), c ? a : b);',
    'out = (c ? a : b) + co_await s();',
    'out = co_await of(c ? h.text : "none");',
    'out = co_await of(c ? *p : q->text);',
    'out = co_await of(c && !d ? a : b);',
    'out = co_await of(c ? d ? a : b : "z");',
    'out = co_await of(full(make()) ? a : b);',
    'k = co_await seen(c ? &h : nullptr) > 0;',
    'k = both(c && d, co_await s());',
    'while (co_await t() && c) {',
    'co_return co_await t() ? a : b;',
    'if (c && co_await length(make() + "x")) {',
    'if (!c || !co_await flag(full(make()))) {',
    'if (c && d && co_await t() && co_await flag(full(make()))) {',
    'if (c || d && co_await t()) {',
    'if (c && take(one(make()), co_await s()).empty()) {',
    'const bool x = c && co_await flag(full(make()));',
    'const auto x = c ? co_await of(make() + "x") : b;',
    'const auto x = c ? one(make()) : co_await s();',
    'const auto x = c ? co_await s() : S{};',
    'const auto x = c ? d && co_await flag(full(make())) : v == a;',
    'const auto x = c ? one(make()) : b;\nout = co_await of(x);',
  ])('GCC asks first: %s', (text) => {
    expect(found(`${text}\n`)).toEqual([]);
  });

  test("Asio's && and || of two awaitables are calls: nothing is asked", () => {
    expect(found('co_await (a() || b(1));\nco_await ((a() && b(1)) || c());\n')).toEqual([]);
    expect(found('co_await (a(c ? one(make()) : b) || b());\n')).toEqual(['src/a.cpp:1']);
  });

  test("a lambda's body is not the statement it stands in, which goes on after it", () => {
    const body =
      '[&](int x) {\n    if (x) {\n        y();\n    }\n    return c && full(make());\n}';
    expect(found(`out = co_await of(${body}, a);\n`)).toEqual([]);
    expect(found(`out = co_await of(${body}, c ? one(make()) : b);\n`)).toEqual(['src/a.cpp:6']);
    expect(found(`out = of(${body}, c ? one(make()) : b,\n    co_await s());\n`)).toHaveLength(1);
    expect(found('out = co_await of([x = c ? one(make()) : b] { return x; });\n')).toHaveLength(1);
    expect(found(`auto f = ${body};\nout = c ? one(make()) : b;\nco_await s();\n`)).toEqual([]);
    expect(found('go([&] {\n    out = c ? co_await s() : b;\n}, c ? one(make()) : b);\n')).toEqual([
      'src/a.cpp:2',
    ]);
  });

  test('each statement by itself, whatever stands before it', () => {
    const wrong = 'out = co_await of(c ? one(make()) : b);\n';
    const right = 'const auto x = c ? co_await s() : b;\n';
    for (const before of [
      'void f() {\n',
      'if (c && full(make())) {\n    g();\n}\n',
      'for (int i = c ? 1 : g(); i < n && h(i); i++) {\n',
      'const S t{c ? one(make()) : b,\n    {a, b}};\n',
      '#if defined(A) && defined(B)\n',
      '#endif // (\n',
      'struct T : U {\n    bool k = c && g();\n};\n',
    ]) {
      const line = before.split('\n').length;
      expect(found(before + right + wrong)).toEqual([`src/a.cpp:${line + 1}`]);
    }
    expect(found('if (x) out = c ? co_await s() : b;\n')).toHaveLength(1);
    expect(found('out = c ? pick<A, B>(1) : co_await s();\n')).toHaveLength(1);
  });
});
