# 022 — macOS on Apple silicon

**Context.** v1 was Linux only ([005](005-linux-first.md)): macOS would have doubled the CI and release work before there was anything to release. There is now, and many of the developers lol is for work on a Mac.

**Decision.** macOS on Apple silicon is a released platform: `lol-macos-aarch64.gz`, next to the Linux builds in the same signed `SHA256SUMS`, installed by the same `install.sh` and updated by the same `lol update`. It ships only when its tests passed on a real macOS runner.

- **macOS 15 or newer.** That is the oldest one GitHub still has a runner for (`macos-14` is gone), so the oldest lol can be proven on. An older minimum would be a guess in the installer.
- **LLVM's own libc++, linked in.** Homebrew's `llvm@22`, the major the gate's clang-tidy has. Apple's compiler fails on lol: its libc++ has no `std::jthread` or `std::stop_token`, and floating-point `std::from_chars` only from macOS 26. Linked in, what the user's macOS has does not matter, and the binary needs nothing but the system's own libraries (`otool -L`, checked by the build).
- **One platform seam, `src/lol/os/`.** What lol asks a kernel beyond POSIX is one leaf module with a Linux and a macOS half; the code above it has no `#ifdef`.
- **Signed ad hoc, not notarized.** Apple silicon runs no unsigned program; an ad-hoc signature is enough for what `curl` fetched, which macOS does not quarantine. Notarization needs a paid Apple account, for a browser download nobody is told to make.
- **The release signature has a second form, `SHA256SUMS.sshsig`.** A Mac's `openssl` is LibreSSL, which has no command that checks Ed25519 over a file. Its `ssh-keygen` does, over a signature in OpenSSH's own format, so the release key signs that too, for the purpose `lol-release` and no other.
- **What the keychain says about trust counts, and only that.** lol reads the trust settings of the user and the administrator (`SecTrustSettingsCopyCertificates`, `SecTrustSettingsCopyTrustSettings`). What they trust for TLS is added once macOS's own bundle refused a server; what they set to *Never Trust* is refused whoever vouches for it ([16 § Sockets](../idea/16-systems-tricks.md#sockets-and-http)). A keychain that does not answer never keeps lol from connecting: that a denial can then be missed for a while is the lesser harm, and it is in the log. Which entries count is decided in `net/ca`, where Linux tests it; `os/trust_macos.cpp` only turns them into text. Who names the certificates (`SSL_CERT_FILE`, `SSL_CERT_DIR`) gets those alone, on both systems, and the keychain is not asked: a name that cannot be read is an error, as with curl, and never the system's certificates instead.

**Nothing outlives lol, without `PR_SET_PDEATHSIG`.** macOS has no such call. A small process lol starts with its first child (the keeper) is told each child's pid by the child itself, before its exec; kqueue tells it when one ends; the EOF of its pipe, which is lol's end, a crash and `kill -9` included, makes it kill those still running. The process guard (`app/guard.cpp`) works as on Linux: it is a pipe and signals. Both are forks of lol with its name, so `killall -9 lol` ends them with it, and what a tool was running goes on: on Linux the kernel kills it.

**Why not the alternatives.**
- *Apple's compiler and the system libc++:* no `std::jthread`; and each macOS version would run other library code than the one tested.
- *A build for Intel Macs:* Apple sells none since 2023, and GitHub's Intel runners are going; another target to prove for a shrinking group.
- *`#ifdef` where each call is made:* 25 files, and every new one a Linux developer adds would break the Mac build unseen.
- *A kqueue on the parent in each child:* what execs has no code of lol's left to wait in.
- *`SecTrustEvaluateWithError` on each server's chain, as Go and curl do:* it knows more (an intermediate the server forgot to send, trust for one host only), but it is a call to a system service in the middle of a handshake, on the thread that draws the screen, for every new connection; it would overrule OpenSSL's refusal, and vouch for Apple's roots too, which nobody here made trusted; and nothing of it can be tested where lol is written.
- *`/usr/bin/security dump-trust-settings`:* a print for people that names certificates and does not hold them; a second program and a match by name would decide what lol trusts.
- *Linking Security.framework:* it would load before the first line on the screen, and for commands that never connect. Loaded with `dlopen`, it does so beside the first TLS handshake.
- *Asking the keychain only after the bundle refused a server*, as first built: a denial of what the bundle knows was not seen.
- *Telling Mac users to install OpenSSL 3 first:* the first command on the page would fail on every stock Mac.

**Consequences.** CI has a `macos` job: the fast tests on every code change, all of them at night. The size budget is graded on the Mac's binary too, those of speed and memory on Linux only. `std::format_to` is not used: libc++ 22 can write past its buffer (`scripts/lib/libcxx.test.ts`). A thread gets 512 KiB of stack from macOS, too little for a deep page: lol asks for 8 MiB, what it has on Linux (`src/lol/os/process_macos.cpp`). A test of something only Linux has is tagged `[linux]` and says on macOS why it is skipped. Supersedes [005](005-linux-first.md).

2026-12-23
