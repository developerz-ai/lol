# `Shellwords.shellsplit` keeps backslash-newline line continuations

A POSIX shell removes a backslash followed by a newline (a line continuation) entirely, both
outside quotes and inside double quotes. Inside single quotes nothing is special, so the
backslash and the newline stay. `Shellwords.shellsplit` (also `shellwords`, `String#shellsplit`)
gets this wrong:

```ruby
Shellwords.shellsplit("foo\\\nbar")     #=> ["foo\\\nbar"]  expected ["foobar"]
Shellwords.shellsplit("\"foo\\\nbar\"") #=> ["foo\nbar"]    expected ["foobar"]
Shellwords.shellsplit("foo \\\n")       #=> ["foo", "\\\n"] expected ["foo"]
```

Expected behaviour:

- `"foo\\\nbar"` splits to `["foobar"]`, and `"\"foo\\\nbar\""` to `["foobar"]`.
- A continuation between words joins nothing: `"foo \\\n bar"` and `"foo\\\n bar"` both give
  `["foo", "bar"]`.
- A continuation on its own produces no word: `"foo \\\n"` gives `["foo"]`, `"\\\n"` gives `[]`.
- Single quotes keep it verbatim: `"'foo\\\nbar'"` gives `["foo\\\nbar"]`; a quoted newline
  such as `"foo'\n'bar"` still gives `["foo\nbar"]`.

Fix it in `lib/shellwords.rb` and add a regression test `test_backslash_newline` to
`test/test_shellwords.rb`. Existing tests must keep passing
(`ruby -Ilib test/test_shellwords.rb`).
