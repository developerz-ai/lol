# Document the cost of retrying `parse` on `Status::Partial`

`Request::parse` and `Response::parse` return `Ok(Status::Partial)` when the buffer does not
yet hold a complete head. The parser keeps no state between calls, so streaming code that
reads more bytes and calls `parse` again re-parses the whole buffer from the start every time.
A loop that keeps retrying on an ever-growing buffer with no cap can burn a lot of CPU, which a
slow or malicious peer can trigger on purpose.

Add a warning to the rustdoc of both `Request::parse` and `Response::parse` in `src/lib.rs`
(for example a `# Warning` section) that says: when `parse` returns `Status::Partial`, do not
retry in a loop on a growing buffer without a size limit and/or a time limit, because CPU
usage can grow quickly.

Documentation only: no code changes.
