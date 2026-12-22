# Security

## Reporting a problem

Report a vulnerability privately through GitHub: **Security → Report a vulnerability** on [developerz-ai/lol](https://github.com/developerz-ai/lol/security/advisories/new) (a private security advisory). Please do not open a public issue for it.

Say what you found, the version (`lol -v`), and how to reproduce it. A fix ships in a patch release and the advisory is published with it, crediting you unless you ask otherwise. Only the latest release gets fixes.

## What lol is, and what it is not

lol is a yolo agent ([decision 002](docs/decisions/002-yolo-only.md)): it runs the commands the model chooses, as you, in your repo, with no permission prompt and no sandbox. That is the product, not a bug. What follows from it:

- **The model can do whatever your user can.** Anything that steers the model, such as a file in the repo, a web page it fetches, an MCP server's output or a review comment, can steer the commands it runs. Run lol on untrusted repos or input only inside a container or VM you are ready to lose. The sandbox is your choice; lol does not pretend to be one.
- **Your GitHub rights are its rights.** With admin rights on a repo, lol merges past a rule only a human could meet, such as a required approval, once CI is green and every review thread is resolved; never past a red check or an open thread ([decision 007](docs/decisions/007-admin-merge-opt-in.md)). Run it as a user without admin rights where that must not happen.
- **The hygiene guards are not a security boundary** ([09](docs/idea/09-hygiene.md)). They catch the mistakes an honest model makes: a key staged with `git add -A`, deleting your uncommitted work, a secret in a PR body. A command crafted to get past them is out of scope; a guard missing a plausible honest mistake is a bug, and welcome as a report.
- **Your keys.** `~/.lol/config.toml` is written with mode 0600. A configured key is scrubbed from logs, `lol.db`, the screen and `--json` ([02](docs/idea/02-providers-and-profiles.md)). Tool output goes to the model as it is: a command that prints a key shows it to the model's provider.

**What leaves your machine**, and where it goes:

| What | To |
|---|---|
| the conversation: your task, the files and command output the model reads | the model providers you configured. Each call carries an `x-session-id`: a hash of the provider's host and a random secret, different at each host, with no path, name or row id in it |
| pull requests, reviews, CI logs | GitHub, through your own `gh` |
| pages the model opens with the `web` tool | the page's host, from lol or from your own headless Chrome or Chromium when a page needs a browser or `look` asks for one |
| web search queries | DuckDuckGo; when it refuses, a search service whose key is in your environment, then [Parallel](https://parallel.ai). With `[search] brave`, Brave comes first. With your own server in `[search] url`, only there, also when it fails ([Web search](docs/guide/project-setup.md#web-search)) |
| what your MCP servers are asked | the servers in your MCP config |
| a request for models and prices | [models.dev](https://models.dev), and Epoch's open index for auto staff (`LOL_AUTO_STAFF=0` turns that off) |
| a request for the newest version, once a day | GitHub's release API (`LOL_NO_UPDATE_CHECK=1` turns it off) |

lol sends no telemetry. `lol bug` writes a report from an allowlist and never sends it ([decision 011](docs/decisions/011-bug-report.md)).

In scope for a report: a key that escapes the scrubbing, a release or update that installs a binary not signed by the release key, a file lol writes outside the repo, `~/.lol/` and the scratch dir without being asked, and memory-safety bugs in parsing provider, MCP or web input.

## Release signing

Every release is built from a tag on `main` by [release.yml](.github/workflows/release.yml), as static binaries for Linux x86_64 and aarch64, with:

- `SHA256SUMS`: the SHA-256 of every asset and of `install.sh`;
- `SHA256SUMS.sig`: an Ed25519 signature over `SHA256SUMS`, made by the release key, which lives only in the repository's secrets and reaches only the signing job;
- a GitHub build provenance attestation for the binaries (`gh attestation verify <file> --repo developerz-ai/lol`).

The public key is in the repo twice, and the release run checks they match before it signs: at the top of [install.sh](install.sh), and raw in `src/lol/update/pubkey.hpp`.

**`install.sh`** downloads `SHA256SUMS` and `SHA256SUMS.sig`, verifies the signature with the embedded public key (`openssl pkeyutl -verify`, which needs OpenSSL 3), then checks the binary's SHA-256 against the signed list, runs it once to check its version, and only then moves it into place. A failed check installs nothing. Where OpenSSL 3 cannot be had, `LOL_SKIP_SIGNATURE=1` installs on the checksum alone and says loudly that the signature was not verified: that proves the download arrived intact, not who made it.

**`lol update`** verifies the same signature with the key compiled into it, checks the SHA-256, and replaces its own binary atomically (a `rename` in the same directory). Before a release is published, the previous release's own `lol update` must accept it, so a release can never strand the users of the last one.

To verify a download by hand:

```bash
sed -n '/BEGIN PUBLIC KEY/,/END PUBLIC KEY/p' install.sh | tr -d "'" | sed 's/^pubkey=//' > lol-release.pem
asset=lol-linux-x86_64.gz # the file you downloaded, by its release name
openssl pkeyutl -verify -pubin -inkey lol-release.pem -rawin -in SHA256SUMS -sigfile SHA256SUMS.sig &&
  awk -v a="$asset" '$2 == a || $2 == "*" a' SHA256SUMS | grep . | sha256sum -c
```

The check reads only the signed line of that one asset: no line for it fails (`grep .` finds nothing), so a listed neighbour never stands in for it.
