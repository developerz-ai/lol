// bin/revert-guard [<pr>]: fail a PR that, merged onto main, deletes lines main added after the
// PR's merge base: the stale-base revert (a squash from an old checkout undoing merged work).

import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { guard, localRefs, revertOk } from './lib/revert-guard';

export const HELP = `Usage: bin/revert-guard [<pr>]

Fails when the PR, merged onto main, removes a line that main added after the branch forked (the
parent of its first own commit; a later merge of main into the branch does not move it): each
such file:line is listed with the main commit that added it. The branch was not written against
those lines, so removing them is a revert nobody reviewed (files copied from a stale checkout).

  <pr>   grade this PR's pushed head, whatever is checked out, and read its body for the override
         (default: the checkout, and the body of its branch's PR, if any)

In CI (a pull_request merge commit) it compares HEAD^1 (main) with HEAD; locally origin/main with
the graded head merged onto it (git merge-tree). Fetch origin first for a current answer.

Override, when the revert is intended: a line in the PR body
  revert-ok: <why these lines must go>
then re-run the failed job (the body is read when the job runs).

Exit codes: 0 nothing reverted (or revert-ok) · 1 lines reverted, or git/gh failed · 64 usage`;

async function prBody(root: string, pr: string | undefined): Promise<string> {
  const r = await run(
    ['gh', 'pr', 'view', ...(pr === undefined ? [] : [pr]), '--json', 'body', '--jq', '.body'],
    {
      cwd: root,
    },
  );
  // Locally a branch may have no PR yet: no body, no override. In CI the PR exists: fail loudly.
  if (r.code !== 0) {
    if (process.env['GITHUB_ACTIONS'] !== undefined)
      throw red(`bin/revert-guard: gh pr view failed: ${r.stderr.trim()}`);
    return '';
  }
  return r.stdout;
}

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
    const findings = await guard(run, root, refs);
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
    const reason = revertOk(await prBody(root, pr));
    if (reason !== undefined) {
      process.stdout.write(
        `bin/revert-guard: ${findings.length} line(s) reverted on purpose: revert-ok: ${reason}\n`,
      );
      return EXIT.ok;
    }
    process.stdout.write(
      `bin/revert-guard: ${findings.length} line(s) main added since this branch forked would be reverted: rebase onto origin/main and keep them, or add "revert-ok: <reason>" to the PR body and re-run\n`,
    );
    return EXIT.red;
  });
}
