# 16 — Systems tricks: memory, sockets, processes, terminal

How lol stays small and fast. Each trick: what · why. Budgets they serve: [12 § Memory and speed](12-architecture.md).

## Memory
| Trick | Why |
|---|---|
| **Arenas for what dies young**: a reply's SSE lines (`std::pmr::monotonic_buffer_resource`, 64 KiB), an event's JSON (Boost.JSON `monotonic_resource`, 8 KiB on the stack), a step's bookkeeping (monotonic, over the agent's own `std::pmr::unsynchronized_pool_resource`) | a turn makes thousands of tiny allocations; bump-allocate, free all at the end in O(1), no fragmentation |
| **A pool per agent**, not shared | subagents run on separate strands: no locking, and a finished agent's memory goes back at once |
| **Only the message outlives them**: built in ordinary strings as it streams in, moved into the history | history is the only thing that grows; everything transient dies with the turn |
| **History as `provider::Messages`**: a vector of shared messages that never change | the request and a failover copy one pointer a message, not the transcript |
| **Tool output never fully in RAM** (`tools/output.hpp`): keep the first 6 KiB, the last 20 KiB or 500 lines and, of the rest, up to 20 lines that tell of a failure, in one pass; spill everything to `tmp/lol/bash/<session>/<id>.log`, 1 GiB at most | a 2 GB build log costs a few hundred KiB; a loop gone wild does not fill the disk |
| **mmap for `read` above 1 MiB** (`MAP_PRIVATE`), scanned in 4 MiB windows given back with `MADV_DONTNEED`; a truncation fault becomes an error; a line index per file stamp makes a page O(page); `munmap` via RAII | no `std::string` copy of big files; RSS stays flat on a 200 MB file |
| **`reserve` from known sizes** (a request's body, a `read` page) | avoids realloc-copy chains on big payloads |
| **SSO-friendly small types; `std::string_view` in signatures; `std::span` for buffers** | no accidental copies across module boundaries |
| **No static constructors doing work, no `<iostream>`** (`std::print` only) | startup < 3 ms; iostream init and locale cost ms |
| **Lazy everything**: OpenSSL, SQLite, catalog, MCP, skills index built on first use | `lol -v` and `lol -h` touch none of it |
| **The first digests are plain SHA-256** (`net/digest`: `sha256_of`, `hmac_sha256`), not EVP; the session's secret comes from `getrandom(2)`, not `RAND_bytes` | a process's first EVP digest names every algorithm OpenSSL has and reads `openssl.cnf`: 5.2 M instructions the first request waited for, https or not; its first random bytes build a generator: 2.3 M on the main thread |
| **The judge starts `gh` only when the run opened a PR or pushed** | the bench's six-subagent run counts every program lol starts: `gh` alone held about 40 of its 56 MB; 24.5 MB without it (CI, 2026-12-21). lol's own process went from 16.8 to 14.1 MB in that run, and from 99 to 78 MB with a 1 MB prompt per subagent |
| **ASan + LSan in `bin/check`; `bench/` tracks RSS** | leaks and regressions fail the gate, not a user's box |

## SIMD byte scanning
Every byte a provider streams, a tool prints or the UI draws is scanned at least once (SSE line ends, escapes and controls, secret prefixes, grep literals). Those scans run as SIMD kernels in `src/lol/simd/`.

| Choice | Why |
|---|---|
| **Google Highway** (vcpkg `highway`) for the kernels, `HWY_DYNAMIC_DISPATCH` over every target it compiles: SSE2 → SSSE3 → SSE4 → AVX2 → AVX-512 on x86_64, NEON → SVE/SVE2 on aarch64 | release binaries are fully static musl; musl has no ifunc, so GCC `target_clones`/function multi-versioning cannot dispatch. Highway detects the CPU itself (cpuid, `getauxval`) and keeps a table of function pointers: one binary, the CPU's full width, SSE2/NEON as the floor |
| **A scalar reference for every kernel**, same contract, selectable at run time (`simd::use_implementation("scalar")`) | the oracle: tests run every kernel on every target this CPU has *and* scalar on random input (lengths 0–4096, every alignment, hits at the first and last byte, patterns split across chunks) and require equal answers, under ASan + UBSan. The bench measures every target against it |
| Kernels only where `bench/` shows a hot path; plain `std` elsewhere | each kernel is code compiled ~6 times; one that saves nothing measurable is not worth that |
| Not used: `memchr`/`memmem` as the kernel | glibc's are vectorised but musl's are word-at-a-time (SWAR) and two-way, and the release is musl; one Highway kernel is fast on both |
| Not used: simdutf, simdjson | what leaves lol is checked by `simd::valid_utf8`, which passes over ASCII with `find_non_text` and decodes only the rest; a second JSON parser needs a profile that shows Boost.JSON hot first |

| Kernel | Used by | How |
|---|---|---|
| `find_either(s, a, b)` | SSE parser: next `\n` or `\r` (`net/sse`) | two compares per vector, OR, first set lane; 4 vectors per step |
| `find_non_text(s)` | UI `sanitize`, `width` (`ui/text`); command output (`tools/output`); `valid_utf8` | first byte outside printable ASCII (`< 0x20`, `0x7F`, `≥ 0x80`): the run before it is copied in bulk and is one column a byte |
| `find_byte(s, c)` | UI `strip_ansi` (next ESC); the line index of a mapped file (`tools/fs`) | one compare per vector |
| `find_literal(h, n)` | grep fallback literal prefilter; `edit`'s exact matches | Muła's generic SIMD search: compare the needle's first and last byte at every window, `memcmp` only where both match. Needles over 64 bytes go to libc's two-way `memmem`, so the worst case stays linear |
| `MultiLiteral` | key scrubber prefilter (`config/scrub`): from its root the automaton jumps to the next candidate; the secrets guard; a command's lines that tell of a failure | Teddy-style: the first two bytes of every pattern in 8 buckets, matched with four nibble table lookups (`pshufb`/`tbl`) per vector; a candidate is verified by the Aho–Corasick automaton, so the automaton only runs near a possible key. A start in the last byte of a chunk is a candidate, so a stream that holds back its tail never misses a split key. SSE2 has no byte shuffle (Highway emulates it at a quarter of scalar speed), so that target runs the scalar pair scan and the `multi_literal` budget does not apply to it (`except` in `bench/kernels.json`) |

Budgets (`bench/kernels.json`): the default implementation must beat the scalar reference by a minimum ratio per case. A ratio, not GB/s: it holds on any CPU. Each case runs 9 rounds that time every implementation, scalar first and last in turn so drift on a shared box hits both ends; the speedup is the median of the per-round ratios. Each budget is at most 0.75× the smallest speedup over 12 CI runs on two runner CPUs (Xeon with AVX-512, Zen 4). `bench/run.sh` grades them strictly, on a quiet box. CI's shared runners fail only on a clear regression: a case under 1.2× (a kernel gone scalar) or the scalar path dispatched while SIMD targets exist. A case between that floor and its budget is a warning in the job summary.

| Case (4 MiB input) | Budget | Measured (Xeon AVX-512 / Zen 4) |
|---|---|---|
| `find_byte`, `find_either`, `find_non_text` | ≥ 4× | 7–48×, 28–100 GB/s (glibc's AVX2 `memchr`: the same) |
| `find_literal` | ≥ 2.5× | 4–10×, ~9.5 GB/s (`string_view::find`: 2.5–2.7 GB/s) |
| `multi_literal` (11 patterns) | ≥ 8× (not on SSE2) | 19–32×, 26–34 GB/s |
| `scrub` (2 configured keys + the shapes, prose) | ≥ 4× (not on SSE2) | 8–32×; 0.11 GB/s before (one automaton step a byte) → 9.4 GB/s (Xeon) / 33 GB/s (Zen 4) |
| `sse_parse` (OpenAI-style deltas) | ≥ 2× | 3.7–4.0×, ~2 → 6.6–8.1 GB/s |
| `ui_sanitize` (prose) | ≥ 1.3× | 1.7–3.5×, 5–9 GB/s (was 0.5 GB/s decoding every byte) |
| `ui_width` (one line) | ≥ 4× | 7–16×, 0.17 → 28–80 GB/s |
| `ui_sanitize_cjk`, `ui_strip_ansi` | none | ~1×: per-code-point and per-escape work dominates (0.6–2.7 GB/s). The kernels check the first 16 bytes one by one before they dispatch, so a hit that close never pays for the dispatch |

Binary size and `lol -v` startup keep their own budgets ([12](12-architecture.md)): all kernels on all targets plus Highway's dispatch are ~30 KB of code, and dispatch is resolved on a kernel's first call, never at startup.

## Sockets and HTTP
| Trick | Why |
|---|---|
| **Connection pool per (host, port, TLS)**: HTTP/1.1 keep-alive, max 8 idle per host. How old one may be depends on the request. One that is never sent twice takes a connection idle for 20 s at most, below the keep-alive of common servers: one closed in that moment would lose it. Where the server says how long it keeps one (`Keep-Alive: timeout=5`, Node's), no request takes one in the last second of that. One that may be (a GET, a model POST) takes one idle for up to 4 min, if the peer answered the kernel's last keep-alive question (`TCP_INFO`; macOS does not say, so 20 s there) and the machine did not sleep since (`CLOCK_BOOTTIME` against the steady clock); dropped unanswered, it is replayed once on a fresh connection, as no failed try. A closed one is known by `POLLRDHUP`, session tickets still unread or not. A connection at rest gives its 128 KiB of read buffers back. After a stream's last event the body's end is read too, 50 ms at most, and an origin that never sends one is not waited for again; a reply that lol stops closes its socket at once | a turn reuses a pooled TLS connection when one is idle and eligible: one round trip instead of three, also after a test run of a minute. Measured 2026-12-25, one connection each: api.openai.com, api.anthropic.com, openrouter.ai, api.groq.com and api.mistral.ai close an idle one after 400 s, Google and DeepSeek after 240 s, api.x.ai after 200 s, GitHub after 30 s, api.z.ai after 25 s; the row on the pre-warm has those that never brought a request |
| **TLS session resumption** (`SSL_SESSION` cache per host) | a reconnect after idle skips the full handshake |
| **Certificates by subject hash first** (`/etc/ssl/certs`, Fedora's `directory-hash`), the bundle only when the directory does not vouch for a server (one more connection); a server is refused only when every set refuses it, and the one that vouched is asked first from then on | the bundle is parsed whole before the first handshake: ~110 certificates, 39 M instructions, 11 ms at best; the directory opens the one or two a chain asks for. `SSL_CERT_FILE` and `SSL_CERT_DIR` still name the trust alone |
| **On a Mac the keychain has a word on every TLS connection** (`os/trust`, `net/ca`). It is asked once per process, beside the first of them and on a thread of its own, as a DNS lookup is: mostly it has answered when the handshake ends, and a system service that hangs holds up neither another connection nor Esc. *Trust:* after the bundle refused a server, the certificates that the user or the administrator made trusted for TLS are asked, together with the bundle's; one that is only in a keychain is nothing. A setting counts when it is for TLS servers or for every use, and for every host and program; the administrator's stands before the user's, as in macOS. OpenSSL checks the rest as ever: name, dates, signatures. *Never Trust:* before the first byte of a request goes out, lol looks through the chain the server sent and the one OpenSSL built, whichever set vouched. One such certificate in them ends it: it wins over trust, and no other set is asked. A server that every set refused is told as denied too when such a certificate is in its chain or signed it: a root is seldom sent along, and unlike an unknown issuer a denial is waited out by nobody ([15 § 2](15-contracts.md)). A connection from the pool is looked at too, and a TLS session is kept only after that look, as a resumed one shows no chain. A request waits for the answer until 5 s after the question, when Apple's own call takes the service for hung. Without an answer, or when the keychain cannot be read, lol connects to what the bundle trusts and says so once in the log | a company's TLS proxy signs with a root that its administrator trusts in the System keychain, where every browser finds it; and who sets *Never Trust* means every program. Security.framework is loaded then and not linked: with CoreFoundation it costs about 2 ms and 4 MB (measured by [others](https://github.com/gkio/amy-lang/issues/103) on an M1 Max), which linked would come before the first line on the screen, and at a `lol -v` too |
| **`TCP_NODELAY` on, `SO_KEEPALIVE` after 30 s idle, every 10 s, `TCP_USER_TIMEOUT` 90 s** | requests go out immediately; a peer that is gone (Wi-Fi, NAT) is noticed in 90 s also while a model thinks, where the kernel's own 705 s came after the 10 min for a first byte. What the kernel reports then (`ETIMEDOUT`, `EHOSTUNREACH`) is a timeout like lol's own: asked again, and a request that was sent whole counts toward `--max-cost`. TLS broken mid-reply is a lost connection; only what the HTTP parser refuses is malformed HTTP |
| **Happy eyeballs** (`net/dial`: every resolved address, IPv6 first, the next one 250 ms later or once those before it failed) | broken IPv6 on a box doesn't add a 30 s stall; the address that answered is dialled first from then on, so the head start is paid once, not by every connection |
| **DNS cache** 60 s in-process, dropped at once when no address of the name answers; an address is not looked up; a running lookup is asked again after a tenth of the time waited so far (1 to 20 ms) | many subagents → one lookup; a router on this machine or the LAN needs no thread and no wait; an answer is noticed at most a tenth late |
| **Stream read timeout = no bytes for 120 s** (reset per chunk), not a total timeout; a model call waits up to 10 min for its first byte (a router gives each account 5 min); an upload's limit restarts with each piece the socket takes | long generations and a long history on a slow uplink are fine; a silently dead stream is not |
| **An early answer is heard**: when the server closes before it took the whole body, what it said is read from the socket; an error's status stands though its body is cut short, stalls or drips (10 s in all) | a 413 or a 401 sent after the head is that status, not `connection closed`, which would be asked again and again |
| **Pre-warm**: open the connection to the default provider at start, and again while the user types when that one is gone or `/model` went to another provider: at a key, with no run going on, at most every 10 s, never after a try that failed | the first request pays no round trip for TCP and none for TLS. Measured 2026-12-25, one connection each: api.openai.com, api.anthropic.com, openrouter.ai, api.groq.com, api.mistral.ai and api.x.ai close a connection that brings no request after 15 s, GitHub after 5 s, DeepSeek after 30 s |
| **Fixed 64 KB read buffer per connection, SSE parsed in place** (`string_view` lines; one that a read cut is copied to a buffer that keeps its room) | no allocations in the hot path |
| **gzip off for streams, on for whole bodies** (`HttpsClient::request()`: model lists, models.dev; `web` fetches ask by themselves), decoded in `net/decode`; a stream that comes packed all the same (a gateway passing its upstream's on) is unpacked too | compression adds latency per SSE chunk; a model list is a tenth of its size on the wire |
| **Requests written by hand**: head and body start in one write of at most 16 KiB (one TLS record), the rest of the body straight from the caller's string; Beast only parses the answer | a long history is not copied to be sent, and Beast's serializer, instantiated for two transports and two bodies, was 1.06 MB of the shipped binary and half of the client's compile time |
| **The body is written once**, into one buffer sized beforehand (`provider/json_writer`), with no JSON tree between | 17 to 31 allocations instead of 72,000 to 97,000 at 3 MB, a fifth of the memory; a golden test holds the bytes, which key the vendors' caches |
| **`HTTPS_PROXY`/`NO_PROXY` via CONNECT**; CA bundle probe order in [research/cpp-stack.md § 8](../research/cpp-stack.md) | works on corp networks and static OpenSSL |
| **Cancellation = close the socket** (per-turn `cancellation_signal` bound into reads) | Esc stops token spend immediately; the provider sees the disconnect |
| **Ignore `SIGPIPE`** (`signal(SIGPIPE, SIG_IGN)`) | a peer closing mid-write is an error code, not a dead process; a closed stdout (`lol models \| head`) ends lol quietly with status 141, never with an abort or a core dump |

## Processes
| Trick | Why |
|---|---|
| **Every child in its own session** (`setsid()` in the child: its own process group, no controlling terminal, so a tty prompt like `sudo`'s fails at once instead of reading the user's keys); kill = `kill(-pgid, SIGTERM)` to its group and to every other group of the session (`/proc`, looked up while the leader is not reaped or a member lives, so the number is never another's), 2 s, then `SIGKILL`; the same when the leader has exited and left something behind | `npm test` spawns 40 grandchildren; they all die with it. `timeout` puts its command in a group of its own: `timeout 600 npm run dev &` outlived the call. No orphaned dev servers |
| **Own `fork`/`execve`, nothing allocated between them** (`tools/process.cpp`, `proc/spawn.cpp`: plain syscalls, the plan built before the fork) | a fork in a threaded process may only call async-signal-safe functions; 200 spawns under allocating threads never hang (a test) |
| **All fds `O_CLOEXEC`; what is open from 3 up closed before exec** (`close_range`, one by one where the kernel has none) | children don't inherit the DB, sockets, or log fds |
| **stdin = `/dev/null`** for tool commands | commands that prompt (`git` credential, `npm init`) fail fast instead of hanging forever |
| **Non-interactive env** on every child: `GIT_TERMINAL_PROMPT=0`, `GIT_PAGER=cat`, `PAGER=cat`, `DEBIAN_FRONTEND=noninteractive`, `TERM=dumb`, `npm_config_yes=true`, `PYTHONUNBUFFERED=1`. Never `NO_COLOR` or `CI`: the user's own pass through | no pagers, no prompts; a Python server's ready line arrives when it is printed, not 8 KiB later. A project's own tests read the other two: with them a green suite was red under lol alone (colour tests, new snapshots), and an agent then "fixes" healthy code. Colours are stripped from the output instead |
| **Commands get `nice 5`** (heavy ones `nice 10`) | the REPL and your editor stay responsive while gates run |
| **`PR_SET_PDEATHSIG(SIGKILL)` on every child of a tool** (commands, background tasks, MCP servers); on macOS, which has none, a small keeper process that each child reports to before its exec and that kills them at the EOF of its pipe (`src/lol/os/process_macos.cpp`) | lol dying (kill -9) takes its children with it |
| **Every program lol starts, a tool's command and one outside the tools (`git`, `gh`, `!cmd`, a key command), has a session of its own, SIGPIPE as in the user's shell (lol ignores it for itself alone), and waits before its exec until the process guard knows its group** | `!sudo true` fails at once instead of painting a prompt and waiting for ever, `!yes \| head -1` ends; lol killed between the fork and the note to the guard leaves nothing running: until the exec `PR_SET_PDEATHSIG` covers the child, after it the guard covers the whole group and asks with TERM first |
| **A git that lol starts itself takes no lock it can do without** (`GIT_OPTIONAL_LOCKS=0`; `git diff` ignores that, so there also `diff.autoRefreshIndex=false`), **and one that has to end is asked first** (TERM to its group, 0.5 s, then KILL) | git removes its `.lock` files on TERM, never on KILL: a lol that stopped early left `.git/index.lock`, and the user's next commit failed |
| **Who is in a group or a session is asked by number** (`getpgid`, `getsid` for each entry of `/proc`), and only a member's `stat` is read | 0.6 ms instead of 20 with 550 processes, at the end of every command |
| **Background tasks tracked in a table; all killed on session exit** (RAII owner per task) | the "leaked dev server ate the RAM" incident class |
| **Reap through a `pidfd`** (`pidfd_open`, waited on by Asio) | no zombies, no blocking waits, no process-wide SIGCHLD handler |
| **Raise `RLIMIT_NOFILE` to the hard limit at startup; every program lol starts gets the soft limit lol was started with, set right before its exec** | many MCP servers + subagents + pooled sockets won't hit 1024; a program that walks all its descriptors took 3.9 s over a million of them, 0.3 s over the user's 65,536 |

## SQLite
| Trick | Why |
|---|---|
| `journal_mode=WAL`, `synchronous=NORMAL`, `busy_timeout=5000`, `foreign_keys=ON`, `temp_store=MEMORY` | concurrent lol processes, fast commits, safe enough for a cache of sessions |
| **The first transaction in a new WAL syncs nothing** (`store/db.cpp`): `synchronous=OFF` and no checkpoint for that one, after a look under the write lock that the WAL is still empty | a start's first save is the session's row, and the first request waited for its two fsyncs, 13 ms on a busy disk. SQLite syncs a WAL's header so that a power cut cannot bring old frames back under it; a new WAL has none. The promise is as before: a `kill -9` loses nothing, a power cut the last commits, never the database |
| `mmap_size=64MB`, `cache_size=-8000` (8 MB) | reads hit the page cache, not syscalls; bounded RAM |
| **One connection per session behind one mutex**, prepared-statement cache; the messages of a tool exchange are saved in one transaction | subagents never meet `SQLITE_BUSY` from their own process; one commit per exchange |
| **No statistics** (`PRAGMA optimize`, `ANALYZE`): the daily maintenance drops what an older lol took ([07](07-storage.md)) | every statement finds its rows by an index without them, and those of a young lol.db made SQLite read whole tables; `tests/store_scale_test.cpp` reads each statement's plan |
| **What a start asks is one step in an index**: the session used last, the typed lines of a repository; which sessions are open is read off the lock files, not off every session | with 5,000 sessions there, 49 steps of SQLite's machine instead of 7,119 on the way to the first request, and 30 for each open session instead of 100,021 in all (`tests/store_scale_test.cpp` holds the bounds) |

## Terminal
| Trick | Why |
|---|---|
| **Synchronized output** (`ESC[?2026h … ESC[?2026l`) around each status/panel repaint | no flicker in terminals that support it; harmless in others |
| **Repaint only the bottom region, diffed against the last frame**, ≤ 10 Hz | scrollback stays native; cheap over SSH |
| Every row is counted from the cursor, never from the screen's top, and after a change of the window's size (a SIGWINCH counts, also back to the same size) nothing is drawn until it has rested for 300 ms ([10](10-ui.md) § Implementation) | tmux has the new window at once and tells its size up to 250 ms later: a row's number is wrong meanwhile, the cursor is not |
| **One terminal writer** (mutex-guarded), never write to the tty from tool threads | no interleaved garbage |
| Raw mode and cursor restored by an RAII guard + `atexit` + signal handlers | a crash never leaves the shell broken |
| Detect `isatty`, `NO_COLOR`, `TERM=dumb`, width; plain text when piped | `lol -p … | tee` stays clean |

## Startup and shutdown
- `lol` start: parse args → open `lol.db` → load config → show prompt → in background: pre-warm connection (`app/startup` `Prewarm`: DNS, TCP and TLS to the default provider, pooled for the first request), MCP connects, catalog refresh, auto staff's picks, daily maintenance ([07](07-storage.md) § Auto maintenance: its directory walks at `SCHED_BATCH`, nice 19, the lowest best-effort I/O class; `SCHED_IDLE` starved exit for 2–3 s; its database writes at normal priority). The prompt never waits on the network, nor on git or gh: those start beside it, and the first request waits for what of them it holds (the checkout's state; whether `pr` works here, at the first start in it), at most 10 s, which an Esc ends.
- Shutdown (Ctrl-C ×2, `/exit`, SIGTERM, SIGHUP): cancel turn → kill child groups → join the threads → restore terminal. Every step owned by a destructor, so an exception path does the same.

## Data structures and algorithms (one pick per hot path)
| Where | Structure / algorithm | Why |
|---|---|---|
| Key scrubber (`config/scrub`) | **Aho–Corasick** automaton over all configured key values of 8+ characters (no real key is shorter, and a short one such as `x` would redact ordinary text) and what the known key shapes start with, built once | every byte of logs, DB writes and display passes through it: O(n) in text length, independent of key count |
| Shortened text (`config::first_bytes`, `config::last_bytes`) | the scrubber's search over 16 KiB on either side of the cut, which moves in front of the key, the signed parameter or the private key it would go through, or behind it | "cut first, scrub later" is a bug: half a key is one that no scrubber knows. Outputs are megabytes and no key is longer than that window. A private key without its END line goes as far as its lines look like a key's, so what a search for its header prints keeps its end |
| SSE parser (`net/sse`) | **byte-level state machine** over the read buffer, `string_view` slices, partial line carried | no allocations once warm, no rescans; handles splits at any byte |
| Tool-call args streaming | the pieces joined in one string, parsed once, at `ToolCallEnd` | no quadratic re-parse of growing argument strings |
| Edit matching (`tools/edit`) | exact first, then the looser rungs of the ladder over the file in memory; a file too large for that gets exact matches only, found window by window over the map, with a line index per file stamp for the line numbers | the common edit is one `find`; a huge file never enters the heap |
| Edit miss hint | **line-vote alignment**: each `old` line votes for offsets where its normalised hash appears; best-voted window = the nearest 12 lines | tells the model exactly where it was close, no re-read needed |
| Bash output | a **head and a tail of fixed size** in RAM, everything in the log file | bounded RAM for unbounded output; tail is where errors are |
| Fuzzy command / file / session picker (the model list has a search of its own, [10](10-ui.md) § The model list) | **fzf-style scoring** (Smith–Waterman-like, bonuses for word starts, `/` and `-` boundaries, consecutive runs); the top k by `partial_sort` | "kimi k3" finds `moonshotai/kimi-k3` first in a plain list; k ≪ n keeps it O(n log k) |
| Model ref resolution | a ladder over the cached lists: exact ref or id → suffix on `/`-segments → every word a token of the id, its vendor or its account → letters and digits as a run ([02](02-providers-and-profiles.md) § Naming a model) | deterministic first, fuzzy only when needed |
| Grep fallback / glob | **gitignore matcher compiled per dir** (rules → anchored/unanchored globs, negations ordered), inherited down the walk; each directory read whole (`getdents64`, one buffer per worker) before a name is judged, so no ignore file is asked for that is not there; a work-stealing walk on the blocking pool, the caller listing too, files handed back in sorted order, a worker woken only when one sleeps; `build`, `target`, `dist`, `coverage`, `vendor`, `third_party` and `*.min.js` entered only when git tracks them, with a pruned-dirs note | ignores `node_modules`/`build` without stat-ing them; a 100k-file tree in ~0.6 s against 1.7 s single-threaded (measured 2026-12-18, a loaded 8-core box) |
| Context assembly | instruction files of a directory loaded when a tool first touches it, each once; the skills index is a list of (name, description) | no upfront walk |
| Token estimate | the last reply's `usage` plus bytes / 4 of what came after; without one, bytes / 4 times the **density last seen** (the provider's count over ours, 1 to 3) | accurate enough to compact on time without calling a tokenizer |
| Compaction elision | reads that a later read or edit made stale, then every tool result older than 10 turns, each to a one-line stub ([03](03-agent-loop.md) § Compaction) | the cheapest to lose go first, in rare batches: each one rewrites the cached prefix |
| Loop detector | a **count per call** (hash of the tool and its canonical arguments), cleared by an edit or a commit | the third identical call gets a reminder, the eighth is refused |
| Judge progress | **hash of the evidence state** (changes, PR states, the plan, what the commands proved) | stuck = the same hash with the same words or gaps again, or twice in a row |
| Number formatting | `ui/format`, for every surface: tokens `< 1000` as is, else k / M / B / T with 3 significant digits (`12.4k`, `2.4M`, `153M`, `1.1B`); costs `$0.84`, `$12.40`, `$120`, an estimate with `~` | one format everywhere; a glance reads it |
| ETA | **EWMA of the time per ticked item** (α = 0.3), × items left, as a range; what a pulse estimated stands in for it until that range is used up; `?` without evidence | stable but adapts; honest when there is no data |
| Heavy queue | SQLite rows ordered by request time (**FIFO**), slot count from RAM/cores | fair across repos and agents |
| Message queue (REPL) | a line typed during a run goes to the agent's mailbox, read between two steps | Enter never blocks on a busy agent |
| Usage totals | sums per agent, kept as the replies come (`app/run_board`) | status line math is O(agents), not O(rows) |
| Status/panel repaint | **line diff** against the previous frame | only changed rows are rewritten |
| Retention | per-repo sessions ordered by `updated_at` (index): every one used in the last 7 days kept, delete beyond 4 past that ([decision 020](../decisions/020-session-retention.md)), once a day | a start deletes nothing; one short transaction per session, so a save never waits for the job |

Logic rules that go with them:
- Pure functions for everything decidable without I/O (parsing, matching, resolution, scoring, rendering, ETA, verdict parsing): table-driven tests, fuzzed where input is external (SSE, tool args, config).
- I/O at the edges, in coroutines; state machines explicit (`enum class` + `switch` with no default, so a new state fails to compile until handled).

## Concurrency, batching, no N+1
| Rule | Why |
|---|---|
| **Independent tool calls run in parallel** (one step's reads, greps, explores); writes to the same path serialise through a per-path lock | wall time = the slowest call, not the sum; no torn edits |
| **Bounded parallelism everywhere**: subagents (width, set by the machine), blocking pool (the cores, 3 to 8), grep walker (8), web fetches (8, 2 a host), name lookups (32) | no thundering herd on CPU, sockets or the provider's rate limit |
| **Singleflight**: concurrent requests for the same thing (a provider's model list, an MCP connect, a page, a name lookup) share the one in flight | 6 subagents asking for the model list → 1 HTTP call |
| **Batch DB writes**: what one tool exchange adds is one transaction | one commit instead of one per message |
| **No N+1 against git/gh/DB**: one `git status --porcelain -z` for all files, one `gh pr list --json …` for all PR states | the judge's evidence bundle and the status line cost a constant number of calls, not one per file/PR/agent |
| **Counter caches**: `sessions` carries `tokens_in/out/cached`, `cost_usd`, `message_count`, `tokens_subs` (children rolled up into the parent); updated in the same transaction as each `usage`/`messages` insert; `usage_daily` is the same idea per day | the `/resume` list and retention read one row, never `SUM()` over thousands. The status line and `/usage` count in memory; a session that is taken up again is summed once, as it is opened |
| **Coalesce events**: repaints ≤ 10 Hz, the MCP config files' `stat` once per run | bursts don't multiply work |
| **Backpressure**: no queue between a reader and what it feeds: the next chunk of a reply or of a command's output is read once the last is handled | RAM stays flat under a firehose |
| **Prefer one big call over many small**: `read` of a dir lists it in one call; `edit` takes `edits[]`; grep returns all matches with context | fewer model round trips, the most expensive "syscall" lol has |

## FS and process essentials
- stdin `/dev/null`, forced non-interactive env applied last (`GIT_TERMINAL_PROMPT=0`, `GIT_PAGER=cat`, `PAGER=cat`, `EDITOR=true`, `DEBIAN_FRONTEND=noninteractive`); lol's own provider keys removed from the child env.
- One kill ladder for bash, background tasks and MCP servers: `SIGTERM` the group → 2 s → `SIGKILL` → verify gone. Pgids recorded in `lol.db`; the next start reaps leftovers whose start time still matches (no reused-pid accidents), all at once: one grace for all of them, 3 s at most however many there are; a row older than this boot, with an unknown start time, whose pgid leader started at another time, or whose group answers EPERM is settled, never signalled. A group has ended when no member of it runs: zombies alone still answer `kill(-pgid, 0)`, for ever in a container whose first process waits for no orphan (docker without `--init`), so its members are looked at too (`os::group_runs`), and neither the next start nor the exit waits for them.
- Read: binary = NUL in the first 8 KB (git's rule); a page at a time, by offset; BOM and line endings preserved on write.
- Write: temp file in the same dir → `fsync` → `rename`, keeping mode; writing through a symlink edits the target.
- Walk: `.gitignore` honoured, never descend `.git`, don't follow dir symlinks, skip files > 5 MB in grep fallback, unless the call names the file.
- Full catalogue with sources: [../research/mcp-fs-tricks.md](../research/mcp-fs-tricks.md).

## Limits
Numbers (pool sizes, timeouts) are starting values; `bench/` and real use tune them. Where Linux and macOS differ, `src/lol/os/` has both ([decision 022](../decisions/022-macos-arm64.md)).
