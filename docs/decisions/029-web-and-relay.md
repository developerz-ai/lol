# 029 — lol on the web: a hub that knows nothing, a relay you run

**Context.** [18-fleet](../idea/18-fleet.md) said the terminal window is the dashboard, and [17](../idea/17-client-server.md) parked client/server until "someone needs one agent session to drive several boxes at once". Someone does: with nine servers it is nine editor windows, each with a terminal for the agent, one for `htop` and a look at `df -h`; none of it works from a phone, and nobody sees that a disk is 91 % full until a build dies.

**Decision.** `lol.developerz.ai`, in this repository under `web/`: an [Ultimate](https://github.com/developerz-ai/ultimate) app for the pages and sign-in, and a relay, one container, that reaches the servers over SSH.

- **The hub holds no secret of a user.** SSH keys, provider keys and server addresses are on the relay, encrypted. The browser speaks to the relay directly.
- **SSH and nothing else.** No agent to install, update or secure on a server. What the relay needs is on every server already, and `ssh` plus `tmux -L lol attach` shows the same session by hand.
- **One relay serves a team.** A password lets people in, and each sees only what they added.
- **The CLI stays what it is.** No server mode, no listening port. The one addition is the link ([030](030-link.md)).

**Why not the alternatives.**
- *Servers dial out to the hub*: works behind NAT, but it puts every terminal and every key through one public machine, and a daemon on each server.
- *A web terminal only* (ttyd, Sshwifty): a phone cannot read a terminal, and it shows no fleet.
- *An editor in the browser* (code-server): the files are what the user does not want to look at.

**Consequences.** 00 § Not building loses "GUI" and "cloud service": the web page is the GUI, and the CLI never needs it. 17 stays parked: tools and loop still run in one process on the box. The Pages site ([006](006-site-generator.md)) stays the documentation.

2026-12-25
