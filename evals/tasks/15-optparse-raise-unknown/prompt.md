# Add a `raise_unknown` flag to `OptionParser`

Wrapper scripts want to parse the options they know and hand everything else to another
program. Today `OptionParser#parse` always raises `OptionParser::InvalidOption` on the first
option it does not know, so that is impossible without rescuing and re-assembling `ARGV`.

Add a boolean accessor `OptionParser#raise_unknown` (`raise_unknown` / `raise_unknown=`):

- Default `true`: behaviour is unchanged, an unknown option raises `InvalidOption`.
- When `false`: parsing stops at the first unknown option (long or short) without raising,
  and that option and every argument after it are returned as the remaining arguments,
  untouched.

```ruby
opt = OptionParser.new
opt.on("--foo [ARG]") { |v| foo = v }
opt.raise_unknown = false
opt.parse(%w[--foo --bar])    #=> ["--bar"]   (foo is nil: --bar is not taken as its argument)
opt.parse(%w[--foo x --bar])  #=> ["--bar"]   (foo is "x")
```

Implement it in `lib/optparse.rb` (document the accessor next to `require_exact`) and add a
test `test_raise_unknown` to `test/optparse/test_optparse.rb`. The existing tests must keep
passing (`ruby -Ilib -Itest/lib test/optparse/test_optparse.rb`).
