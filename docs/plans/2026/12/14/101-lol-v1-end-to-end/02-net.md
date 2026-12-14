# 02 — Net

> Part of [overview.md](overview.md). Depends on: 01.

## Files to change (all new)
- `src/lol/net/https_client.{hpp,cpp}` — Beast+Asio coroutine client: `co_await client.request(Request) -> expected<Response>` and `co_await client.stream(Request, on_chunk)`; connection pool, TLS resumption, keep-alive, happy eyeballs, DNS cache, read-idle timeout, proxy CONNECT, redirects (max 5, cross-host allowed for GETs only), CA probe. Spec: `docs/idea/16-systems-tricks.md` § Sockets; research `cpp-stack.md` § 8.
- `src/lol/net/sse.{hpp,cpp}` — in-place SSE line parser over a fixed buffer → `event`/`data` callbacks; handles `\r\n`, multi-line `data:`, comments, partial lines across reads.
- `src/lol/net/url.{hpp,cpp}` — thin wrapper on Boost.URL for base_url joining (`/v1` handling).

## Steps
1. SSE parser first, pure, fuzzable: table-driven tests incl. chunk splits at every byte offset.
2. Client against a local Beast test server on `127.0.0.1:0` (`tests/net_server.hpp` helper): plain + TLS (self-signed cert generated in-test), chunked, keep-alive reuse count, redirect, idle timeout, cancellation mid-stream.
3. Proxy CONNECT via the test server acting as proxy.
4. libFuzzer target `tests/fuzz_sse.cpp` (built only with `-DLOL_FUZZ=ON`).

## Tests
`tests/net_sse_test.cpp`, `tests/net_client_test.cpp` (label `concurrency` for the pool tests). Failure cases first: truncated stream, server closes mid-chunk, 30x loop, bad cert.

## Done when
Stream of 10k SSE events parses with zero heap allocations after warm-up (asserted with a counting allocator); reused connection count > 0 on sequential requests; cancellation closes within 50 ms.
