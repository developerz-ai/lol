# Misleading error when a wildcard follows another comparator in a `VersionReq`

A wildcard (`*`, `x`, `X`) must be the only comparator in a version requirement. When it comes
first, the error says so:

```rust
"*, 0.20.0-any".parse::<VersionReq>()
// Err: wildcard req (*) must be the only comparator in the version req
```

But when the wildcard comes after another comparator, the parser reports a confusing low-level
error instead:

```rust
"0.20.0-any, *".parse::<VersionReq>()
// Err: unexpected character '*' while parsing major version number
"0.20.0-any, *, 1.0".parse::<VersionReq>()
// Err: unexpected character '*' while parsing major version number
```

Expected: both report `wildcard req (*) must be the only comparator in the version req`
(with the actual wildcard character in the parentheses), exactly like the leading case. Other
parse errors must not change.

Fix it in the parser (`src/parse.rs`, and `src/error.rs` if the error kind needs a better
name) and update `test_wildcard_and_another` in `tests/test_version_req.rs` to cover both
inputs above. `cargo test` must pass.
