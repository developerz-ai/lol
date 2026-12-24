// bin/revert-guard [<pr>]: fail a PR that, merged onto main, deletes lines main added after the
// PR's merge base: the stale-base revert (a squash from an old checkout undoing merged work).

import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { localRefs, verdict } from './lib/revert-guard';

export const HELP = `Usage: bin/revert-guard [<pr>]

Fails when the PR, merged onto main, removes a line that main added after the branch forked (the
parent of its first own commit; a later merge of main into the branch does not move it): each
such file:line is listed with the main commit that added it. The branch was not written against
those lines, so removing them is a revert nobody reviewed (files copied from a stale checkout).

  <pr>   grade this PR's pushed head, whatever is checked out. In CI the override comes from the
         event that started this run; locally from this PR's live body (default: the checkout).

In CI (a pull_request merge commit) it compares HEAD^1 (main) with HEAD; locally origin/main with
the graded head merged onto it (git merge-tree). Fetch origin first for a current answer.

Override, when the revert is intended: a line in the PR body
  revert-ok: <why these lines must go>
CI grades the body from the event that started the run. A re-run replays that event, so editing
the body afterwards cannot change the verdict: push a commit to create a new event.

Exit codes: 0 nothing reverted (or revert-ok) · 1 lines reverted, or git/gh failed · 64 usage`;

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (args.positional.length > 1) throw usage(HELP);
    const root = join(import.meta.dir, '..');
    const pr = (args.positional[0] ?? process.env['LOL_PR'])?.replace(/^#/, '');
    if (pr !== undefined && !/^[1-9]\d*$/.test(pr)) throw usage(HELP);
    const ci = process.env['GITHUB_EVENT_NAME'] === 'pull_request';
    const refs = ci
      ? { main: 'HEAD^1', head: 'HEAD^2', merged: 'HEAD' }
      : await localRefs(run, root, pr);
    const { findings, reason } = await verdict(run, root, refs, pr, process.env);
    if (findings.length === 0) {
      process.stdout.write(
        'bin/revert-guard: removes nothing main added since this branch forked\n',
      );
      return EXIT.ok;
    }
    for (const f of findings)
      process.stdout.write(
        `${f.file}:${f.line}: error: removes a line main added since this branch forked, in ${f.commit.slice(0, 9)} (${f.subject})\n`,
      );
    if (reason !== undefined) {
      process.stdout.write(
        `bin/revert-guard: ${findings.length} line(s) reverted on purpose: revert-ok: ${reason}\n`,
      );
      return EXIT.ok;
    }
    process.stdout.write(
      `bin/revert-guard: ${findings.length} line(s) main added since this branch forked would be reverted: rebase onto origin/main and keep them, or add "revert-ok: <reason>" to the PR body and push\n`,
    );
    return EXIT.red;
  });
}
