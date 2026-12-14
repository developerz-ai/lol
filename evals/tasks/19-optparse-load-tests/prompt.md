# Add tests for `OptionParser#load`

`OptionParser#load(filename = nil)` has no tests. Without a filename it looks for an options
file named after the program (`File.basename($0, '.*')`, written `<prog>` below), parses the
first one it finds (one option per line) and returns `true`; it returns `false` when there is
none. The places it searches, in order:

1. `~/.options/<prog>`
2. `$XDG_CONFIG_HOME/<prog>.options`
3. `~/.config/<prog>.options`
4. `<dir>/<prog>.options` for each `<dir>` in `$XDG_CONFIG_DIRS`
5. `~/config/settings/<prog>.options` (Haiku)

Add a test file `test/optparse/test_load.rb` that covers this:

- each of the five locations on its own is found and its options are applied;
- when several exist, the earlier location in the list wins;
- with none of them present, `load` returns `false` and applies nothing.

The tests must not touch the real home directory or depend on the caller's environment:
point `HOME`, `XDG_CONFIG_HOME` and `XDG_CONFIG_DIRS` at a temporary directory (clear the ones
a test does not use) and restore them afterwards.

Only add tests: do not change anything under `lib/`. The file must pass with
`ruby -Ilib -Itest/lib test/optparse/test_load.rb`.
