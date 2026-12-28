# Upgrading

```bash
lol update
```
What each version changes is in the [changelog](../../CHANGELOG.md): start at the one after yours (`lol -v`) and read upwards.

`lol update` checks the release signature, replaces the binary in place and keeps your config, your repos and your sessions. lol also does it by itself when you open it, within the major version you have ([how, and how to turn it off](trouble.md#update)). `lol.db` only moves forward: once a newer lol has opened it, keep using that one or a newer one.

## What stays the same
These only break in a major version (2.0), never in a 1.x update ([decision 014](../decisions/014-v1-stability.md)):

- every flag and exit code of `lol` (`0` done and verified, `1` stopped with a reason, `2` config or provider error, `3` budget exhausted, `4` needs input);
- the `--json` events and their fields; new events and fields may appear, so a script should skip what it does not know;
- the keys of `~/.lol/config.toml`;
- `lol.db`: every 1.x opens what an earlier one wrote;
- the paths under `.claude/` that lol reads.

Free to change in any release: the prompts, the tools the model is given, the screen (status line, panel, messages), and which model a role picks by default. A script that wants a stable surface reads `--json` and the exit code, not the transcript.

## Something wrong after the update
[When something goes wrong](trouble.md) covers errors and logs. A problem the update caused is a bug: `/bug` writes the report.
