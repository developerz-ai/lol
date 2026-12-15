# Support width, fill and alignment when displaying a `Version`

`semver::Version` implements `Display`, but it ignores the formatter's width, fill and
alignment, so versions cannot be lined up in tables:

```rust
let v = Version::parse("1.2.3-rc1").unwrap();
format!("{:20}|", v)   // "1.2.3-rc1|"   expected "1.2.3-rc1           |"
```

Make `Display for Version` honour them the way `str` does:

```rust
assert_eq!(format!("{:20}", v),   "1.2.3-rc1           ");  // default: left-aligned
assert_eq!(format!("{:>20}", v),  "           1.2.3-rc1");
assert_eq!(format!("{:*^20}", v), "*****1.2.3-rc1******");
```

The padding applies to the whole rendered version (major.minor.patch, pre-release and build
metadata). Without a width the output must stay exactly as it is today. Avoid allocating a
temporary `String` when no width is requested.

Implement it in `src/display.rs` and add a test `test_align` to `tests/test_version.rs`.
`cargo test` must pass.
