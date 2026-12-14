# 18 — Fleet: one dev, 10 boxes, 40 lols

The target user runs **~10 VPSes with ~4 lol sessions each, on different projects**. Nobody can watch 40 terminals. lol makes the fleet glanceable and pushes what matters, using only ssh, with no server and no new auth ([17](17-client-server.md) stays parked).

## `lol ps` — this box
```
$ lol ps
REPO            GOAL                         STATE    ETA      PRs     TOKENS        AGE
treasury        /feature backups to 3 clouds running  ~25 min  1/3     1.2M (s 800k)  1h12
notifier        /feature verify 95% auto     judge    ~5 min   2/2     640k           48m
api-gateway     -p fix flaky auth test       done     —        1/1 ✓   90k            —
site            /planx pricing page          blocked  —        0/0     40k            8m   needs: payment for domain
```
- Source: every lol process writes its live status (the status line + last pulse, [10](10-ui.md)) to `lol.db` (`runs_live`, upserted every 10 s, removed on exit; a row whose pid is dead shows `died`).
- `lol ps --json` for scripts. `lol ps -a`: include finished runs from the last 24 h.

## `lol ps --hosts` — every box
```
$ lol ps --hosts box-eu-1,box-eu-2,box-us-1      # or [fleet] hosts = [...] in config, then plain `lol ps -f`
HOST       REPO         GOAL                        STATE    ETA     PRs   TOKENS
box-eu-1   treasury     /feature backups…           running  ~25m    1/3   1.2M
box-us-1   ads          /feature landing a/b        running  ~1h     0/2   300k
…
40 runs · 31 running · 6 done · 2 judge · 1 blocked · 14.8M tok today · $41.20
```
- Implementation: `ssh -o BatchMode=yes -o ConnectTimeout=5 <host> lol ps --json` to all hosts in parallel (coroutines over child processes), merged and sorted (blocked first, then by ETA). A host that fails shows one `unreachable` row. Uses your ssh config and keys; nothing to set up on the boxes beyond lol itself.
- `lol usage -f`: token + cost totals per host / profile / model, same mechanism.

## Push: know without looking
`[notify]` in `~/.lol/config.toml`:
```toml
[notify]
url    = "https://ntfy.sh/<your-topic>"     # or a Slack/Discord webhook, or Telegram bot URL
on     = ["done", "blocked", "pr_merged", "died"]
```
One short message per event: `✓ treasury: backups to 3 clouds — 3 PRs merged, 1h40, $6.10` · `⏸ site: blocked — needs payment for domain`. The body is the final report's first lines. No message per tool call, ever.

## Running many lols on one box
- Four sessions on one VPS share one `lol.db` (WAL) and one heavy queue ([06](06-worktrees-and-queues.md)): gates take turns instead of OOM-ing the box.
- Each lol's own footprint stays tens of MB ([12](12-architecture.md) budgets), so the box's RAM goes to builds and tests, not to agents.
- Sessions: latest 4 per repo ([07](07-storage.md)) matches "a few lols per project".
- Long runs survive a dropped ssh: run lol in tmux/screen (`lol` detects a lost tty in `-p` mode and keeps going), or start with `lol -p … --queue` and check with `lol ps`.

## Same config everywhere
`~/.lol/config.toml` is plain text with keys by `key_env` → provision it to all boxes with your machine-setup repo (dotfiles/provisioning), keys come from each box's env. `lol models` on any box shows the same catalog.

## Limits
Fleet view is pull over ssh (a few seconds for 10 boxes); no central dashboard, by design. Notifications need outbound HTTPS from the box.
