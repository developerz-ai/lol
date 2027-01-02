# 034 — Who can release: the rules on the repository, and a spare key

**Context.** Every lol out there takes an update that the release key signed, and nothing else. Two things about that key were weak. It was a plain secret of the repository, so a workflow on any branch could read it, and everybody who may push may write a workflow. And it existed once: had GitHub lost it, or had it leaked, no installed lol could have been updated again, each of its users would have had to install it anew. Beside it, nothing but habit kept somebody from pushing to `main`, moving a release tag, or rewriting `v1`, which other people's CI runs.

**Decision.**
- **The signing key is a secret of the environment `release`,** which only a tag `v*` may enter. The job `sign` names it; no other job, branch or pull request can.
- **lol trusts two keys.** The first signs. The second is a spare: its private half is in the organization's password vault, where only its owners and admins read, and on no machine. It signs nothing until the day it is needed.
- **The rules are GitHub's rulesets, not ours to remember:** `main` changes by a pull request that is green on top of its tip, reviewed, with every thread resolved (an admin may pass by that, on a pull request only); a tag `v*` is made by an admin or the maintainer, and then never moved or deleted, by nobody; `v1` moves only forward and only to a commit that CI passed. A published release is immutable. No workflow can approve a pull request, and every action is pinned by its commit.

**The day the first key is lost or known to somebody.**
1. Put the spare into the environment `release` as `LOL_RELEASE_SIGNING_KEY`, and its public half into `install.sh` (PEM, and for `ssh-keygen`). `install.sh` is fetched fresh by whoever runs it.
2. In `src/lol/update/pubkey.hpp` the spare becomes the first key, and a new spare the second. A key that leaked is thereby gone from that version on.
3. Release. Every lol from v1.18 on takes it. Say in the notes that an older one has to be installed anew.

**Why not the alternatives.**
- *A second signature on every release*: then both keys are in the workflow, and both are lost together.
- *Signing in a cloud's key service, or keyless with Sigstore*: another account or service in the way of every update, and much code in a binary that checks 64 bytes with OpenSSL today. The build provenance that GitHub signs is there beside ours for whoever wants it.
- *A deploy key that alone moves `v1`*: the organization switches deploy keys off, rightly. What is left: somebody who may push here can move `v1` forward to a commit of their own, once CI passed it. The same person can push an image as `lol-relay:latest`, which `relay.sh` takes unasked; `gh attestation verify oci://ghcr.io/developerz-ai/lol-relay:latest --repo developerz-ai/lol --signer-workflow developerz-ai/lol/.github/workflows/web-images.yml --source-ref refs/heads/main` tells whether main's job made it, and our own relay runs no other.

**Consequences.** A release needs a tag by an admin or the maintainer. A wrong release cannot be repaired in place, only followed by the next one; that was the rule already, GitHub holds it now.

2027-01-01
