# @web/relay

One container a person or a team runs. It keeps an SSH connection to each member's servers and speaks one WebSocket to the page at `lol.developerz.ai` (`docs/idea/19-web.md`, decision 029). The page talks to it directly: no terminal, no key and no server address passes the hub.

## Install

On a Linux machine with a public address, ports 80 and 443 free:

```sh
curl -fsSL https://lol.developerz.ai/relay.sh | sh
```

It looks whether the ports are free, puts Docker there when there is none, starts the container, waits for a certificate and prints the join link. Measured on a server that had Docker (2026-12-25): 15 s from this line to the link, 17 s to run it again as an update. Whoever opens the link and signs in with GitHub is a member.

| To | Do |
|---|---|
| update | run the same line again. Data, password and settings stay. The new relay first shows that it runs here; then the old one stops, its data is copied, and it is only deleted once the new one has its link, answers over HTTP, and still does ten seconds later. Until then the new one lets nobody in: the pages connect again by themselves. When that does not come, after some three minutes, or when it ends by itself again and again, the old one is back with its settings and its data, and the script says why. An update that was cut off, by a power failure say, is taken up the next time: the old one comes back first. After an update that worked the old image goes: to be able to go back even then, back up first |
| set something | put it before `sh`: `curl … \| RELAY_HOST=relay.example.com sh`. It is kept for the next time; an empty value (`RELAY_NAME= sh`) clears it |
| see the join link again | `docker exec lol-relay relay join` |
| set somebody up from the console | `docker exec -i lol-relay relay setup <github login> < me.json`: see below |
| change the password | `curl … \| RELAY_PASSWORD=<new> sh`. Members who are in stay in |
| see who is in | `docker exec lol-relay relay members` |
| take somebody out | `docker exec lol-relay relay remove <github login>`, or the `gh:…` that `relay members` shows, when two have the same login. Their keys and servers go from the relay, their page and connections close within a second, and the keys the relay made for them go from the servers it is connected to; its log names those that may still have one. Change the password too |
| see why a connection is bad | `docker logs lol-relay`: a line when a server is lost, with the reason and how long it had been there, and when it is back; one when a page's connection breaks (a page that is closed is no news) |
| back up | `docker exec lol-relay relay backup /data/copy.db`, then copy that file and `/data/secret`. The next one under the same name takes its place, once it is whole |
| put a backup back | with the relay stopped, and `relay.db-wal` and `relay.db-shm` deleted first: they belong to the data of now, and would undo the copy or break it. `docker stop lol-relay`, then `docker run --rm -v lol-relay:/data -u 10001:10001 alpine sh -c 'cd /data && rm -f relay.db-wal relay.db-shm && cp copy.db relay.db'`, then `docker start lol-relay`. In a new volume `/data/secret` has to be the one from then |
| remove it | `curl … \| sh -s -- --uninstall`. It also closes the ports it opened in ufw; a rule that was there before stays. The data stays in the volume: `docker volume rm lol-relay` deletes it |

## Environment

| Variable | Usual | Is |
|---|---|---|
| `RELAY_TLS` | `auto` | `auto`: the relay answers on 80 and 443 with its own certificate. `off`: plain HTTP on `PORT`, for a proxy in front |
| `RELAY_HOST` | found out | the public name, or a public IPv4 address. Needed with `RELAY_TLS=off` |
| `RELAY_URL` | `https://$RELAY_HOST` | the public origin, where that is something else (a port). Only with `RELAY_TLS=off` |
| `RELAY_HUB` | `https://lol.developerz.ai` | the hub whose sign-ins count and whose pages may connect |
| `RELAY_NAME` | the host | what the page calls this relay |
| `RELAY_PASSWORD` | made, `/data/password` | lets somebody join, once. Secret |
| `RELAY_SECRET` | made, `/data/secret` | seals the stored keys; at least 32 characters (`openssl rand -base64 32`). Secret. With another one the relay refuses to start |
| `RELAY_LAN` | `on` | `off`: servers and providers on private addresses are refused. Turn it off where the relay stands in a network its members should not reach |
| `RELAY_PROXIES` | `1` | proxies in front that add to `X-Forwarded-For`; a client's address is read that many places from the right. `0`: the socket's own address. Cloudflare Tunnel straight to the relay is `1`, with an ingress behind it that appends as well `2`. Wrong passwords, noise and waiting sockets are counted by it, so where it is a proxy's, one stranger shuts everybody out |
| `RELAY_ACME_CA` | Let's Encrypt | another ACME directory, as its staging one: `https://acme-staging-v02.api.letsencrypt.org/directory`. Browsers trust none of its certificates |
| `RELAY_DATA` | `/data` | where the database, the made secrets and the certificates are |
| `PORT` | `8080` | the port of the relay itself; with `RELAY_TLS=auto` it is only open inside the container |

`RELAY_PASSWORD_FILE` and `RELAY_SECRET_FILE` name a file with the value instead.

## Set somebody up from the console

`docker exec -i lol-relay relay setup <who> < me.json` (`kubectl exec -i deploy/lol-relay -- relay setup <who> < me.json`) gives a member an SSH key, providers, a model and servers, through the same checks as the page. Every part can be left out:

```json
{
  "key": "<a private SSH key, the whole file as one string>",
  "providers": [
    { "kind": "openrouter", "key": "<key>" },
    { "kind": "router", "name": "work", "url": "https://router.example.com", "key": "<key>" }
  ],
  "model": "work/<model>",
  "boxes": [{ "host": "203.0.113.7", "user": "root", "port": 22, "name": "box-1" }]
}
```

- `<who>` is a login that `relay members` shows, or `gh:<number>`, the `id` at `https://api.github.com/users/<login>`. With the number it also works for somebody who has not joined yet: all is there when they join, for which they still need the password. Look twice at the number: whoever has that account gets what is in the document.
- Run it again with more, or with changes. A provider with the same name, or a server with the same address, user and port, is brought up to date; what is not in the document stays.
- It prints a line for each thing and waits up to 60 s for the servers. It ends with 1 when something was refused; the rest is done all the same.
- A new server waits until its member has said yes to its host key on the page: nothing is sent there before, and the yes cannot be given here. The line for it has the key, and the command ends with 1. Once it is said, run it again.
- The key counts as the member's own: the relay never takes it off a server.
- Without `key` they keep the one the relay made for them. Its public half is the first line that is printed: it belongs in `~/.ssh/authorized_keys` of their servers.
- It needs the running relay, and talks to it through a socket file that only the container's own user can open. No port leads there. Keep the document out of the arguments and out of a history: it holds keys.

## Its name and certificate

Without `RELAY_HOST` the relay asks `checkip.amazonaws.com` (or `api.ipify.org`) for the machine's public address and tries, in this order, until one gets a certificate: `203-0-113-7.sslip.io`, `203-0-113-7.nip.io`, `203.0.113.7`. The first two are domains shared by everybody, whose limit at Let's Encrypt is high but can be used up; the bare address shares its limit with nobody, and its certificate lasts six days instead of ninety. The name that worked is kept in `/data/host`, because members have it in their list, and changes only when the address of the machine does.

When a certificate is refused, `relay join` says why instead of printing a link, and `docker logs lol-relay` has it too. Mostly it is a closed port: open 80 and 443 in the firewall of the provider. Caddy asks again by itself, with growing pauses; nothing has to be started again.

## Behind an ingress

`RELAY_TLS=off`, `RELAY_HOST`, plain HTTP on `PORT`.

| | |
|---|---|
| Replicas | **one**, strategy `Recreate`: SQLite has one writer, and two relays would work on the same servers twice |
| Volume | `/data`. The relay does not chown: `fsGroup: 10001` |
| Security | uid and gid 10001, read-only root, all capabilities dropped, no privilege escalation, as `relay.sh` starts it too. It writes `/data` and `/tmp` (an `emptyDir`) |
| Probes | live `/healthz`, ready `/readyz` (503 from `SIGTERM` on). Neither waits for the hub |
| Stop | at most 8 s, most of it only while somebody is leaving; a grace period of 15 s is plenty. What runs on the servers goes on |
| Secrets | `RELAY_PASSWORD` and `RELAY_SECRET` from a secret, as value or `_FILE` |
| Proxy | WebSockets on `/ws`, no response buffering. Uploads are requests of 1 MB each. `X-Forwarded-For` set by the proxy, with the client's own address (in Kubernetes: `externalTrafficPolicy: Local`, or the PROXY protocol) |
| Goes out to | SSH on any port, https to the hub and to the providers members name, DNS |
| Backup | an atomic snapshot of the volume, or `relay backup <file>`. Keep `RELAY_SECRET` with it: without it the keys in it cannot be read |

Without a sign-in it answers `/` (a plain page), `/healthz`, `/readyz` and the preflight of `/upload`. `/ws` takes the hub's `Origin` only and answers nothing before a good `hello`.

What one can take from the others is bounded:

| Who | Has at most |
|---|---|
| a socket without a sign-in | one frame of 32 KB, 10 to 25 s; anything but a good `hello` closes it |
| an address | 32 such sockets; after five that sent what no page does it gets 429, for 2 s, then up to a minute |
| a member | 20 connected pages and, over all of them, 32 MB nobody has read yet and 32 open terminals: over that the page that lags most is let go, and comes back by itself; when none lags, one more terminal is refused |
| a member | 2 MB sent at once from all pages, then 256 KB a second; over that the page that sent it is closed |
| a member | 4 files on their way, in parts of 1 MB, 8 parts read at a time |
| a member | 20 followed sessions, 6 reads on their servers at a time, 16 MB of what sessions say about themselves (`src/box/bounds.ts`) |
| a page | one large read of a server at a time: a part of a file, the text of the last commit, the names under a folder (50,000 of them or 4 MB), or the lines a search found (1,000 of them or 2 MB, after 15 s what there is by then) |
| a server | one question to GitHub about a pull request at a time, up to 10 s; pages that ask the same are answered with one |
| a member | 100 servers, 50 old keys that one of them has not let go of, 50 providers, 2 model lists read at once (4 MB each), 10,000 models, 20 push messages on their way |

Measured in the image at 512 MB (2026-12-25), each with one member who means harm and 20 pages or 32 terminals of a server that does: 365 MB at most, and `/healthz` answers in 4 ms, at worst in 0.8 s. Idle it takes 10 MB.

## What it stores

`/data/relay.db` (SQLite, WAL): members, their servers (host key, facts, the country, the folders used last), providers, SSH key, a state per session, the first line of each task that waits. When a member's key is replaced, the one before it stays for each server that has not taken the new one, for 30 days at most while that server is away, or until the member deletes it in Settings; of a key the relay made its public half stays until the line is off that server. Private keys, provider keys and notify tokens are sealed with AES-256-GCM under `RELAY_SECRET`. A password for a server is used once and never stored. What is deleted is written over in the file.

A newer relay brings the file up to date when it starts. An older image does not start on it after that (`X_LOL_STORE_TOO_NEW`): to go back, take the copy you made before. `relay.sh` makes one for the time of an update, `relay.db.before` (`relay keep`), puts it back when the update does not work and the relay from before cannot read the data any more (`relay back`), and deletes it when it does (`relay forget`). It is made once the relay from before has stopped, so who joined or left up to then is in it as they are; and while it is there nobody comes or goes, or what they did would be undone by a way back: `/ws` and `/upload` answer 503, and `relay remove` and `relay setup` say why and do nothing. The keys of the members are in that copy too, so it never stays: where the script was cut off, the next run deletes it, or the relay that was started with it, once it has answered for five minutes.

## Work on it

| | |
|---|---|
| `main.ts` | the program: wiring and signals |
| `src/commands.ts`, `src/console.ts` | `relay join`, `members`, …; `relay setup`, on both ends of its socket file |
| `src/run.ts`, `src/front/` | start order; Caddy, names and certificates |
| `src/server.ts`, `src/connection.ts`, `src/calls.ts` | the port, one socket, what each request does |
| `src/member.ts`, `src/keyring.ts`, `src/pages.ts`, `src/page.ts` | what is live for a member; their SSH key on the way to and off their servers; the bound over all their pages; what goes to one page, and what waits while it is slow |
| `src/store/`, `src/secret.ts` | the tables, the seal |
| `src/providers/`, `src/notify.ts`, `src/uploads.ts` | providers and the router sign-in, push messages, files in parts |
| `src/box/` | everything that touches SSH; `port.ts` is the line between. `ssh/line.ts` keeps the connection, `ssh/trunk.ts` the channels on it, `ssh/run.ts` is one script. What the page does with files: `files.ts` lists, reads and saves, `find.ts` looks for names and lines, `git.ts` knows what is changed, `edit.ts` makes, moves and deletes, `pr.ts` asks `gh` |
| `dev/` | the same server with scripted servers behind it, each with a repository in memory (`shop/`) that can be changed; the soak |

```sh
bun web/packages/relay/dev/soak.ts   # a minute of servers that are cut or stand still and pages that come and go: 1 when something stays
bun web/packages/relay/dev/fake-relay.ts --port 4100 --scenario busy   # empty, trouble; --join, --pace 0.1
cd web && bun test ./packages/relay
docker buildx build -f docker/relay.Dockerfile --build-arg BUILD_ID=$(git rev-parse HEAD) .   # from web/
```
