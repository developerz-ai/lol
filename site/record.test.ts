import { expect, test } from "bun:test";
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { project, unexpected } from "./record";

test("the demo project is made without the caller's git: none of their hooks runs, no repo of theirs changes", () => {
  const dir = mkdtempSync(join(tmpdir(), "record-test-"));
  try {
    const [mine, hooks] = [join(dir, "mine"), join(dir, "hooks")];
    mkdirSync(hooks);
    Bun.spawnSync(["git", "init", "-q", mine], { env: { PATH: process.env.PATH } });
    const config = readFileSync(join(mine, ".git/config"), "utf8");
    writeFileSync(join(hooks, "pre-commit"), `#!/bin/sh\ntouch '${dir}/hook-ran'\n`);
    chmodSync(join(hooks, "pre-commit"), 0o755);
    writeFileSync(join(dir, "gitconfig"), `[core]\n\thooksPath = ${hooks}\n`);
    const make = (demo: string, env: Record<string, string>) => {
      mkdirSync(join(dir, demo));
      const script = `(await import(${JSON.stringify(join(import.meta.dir, "record.ts"))})).project(${JSON.stringify(join(dir, demo))})`;
      const made = Bun.spawnSync([process.execPath, "-e", script], { env: { PATH: process.env.PATH, ...env }, stderr: "pipe" });
      expect(made.stderr.toString()).toBe("");
      expect(existsSync(join(dir, demo, "shop/.git"))).toBe(true);
    };
    make("one", { GIT_CONFIG_GLOBAL: join(dir, "gitconfig") });
    expect(existsSync(join(dir, "hook-ran"))).toBe(false);
    make("two", { GIT_DIR: join(mine, ".git"), GIT_WORK_TREE: mine });
    expect(readFileSync(join(mine, ".git/config"), "utf8")).toBe(config);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test("the demo's gh merges for real: the pull request's head is what main of the remote holds", () => {
  const dir = mkdtempSync(join(tmpdir(), "record-test-"));
  try {
    const { shop, bin, remote } = project(dir);
    const sh = (script: string) => {
      const done = Bun.spawnSync(["sh", "-ec", script], { cwd: shop, env: { PATH: `${bin}:${process.env.PATH}`, GIT_CONFIG_GLOBAL: "/dev/null" }, stderr: "pipe" });
      return { ok: done.success, out: done.stdout.toString().trim() };
    };
    const before = sh(`git -C ${remote} rev-parse main`).out;
    expect(sh("git switch -qc codes; echo done > codes.txt; git add -A; git commit -qm codes; git push -q origin codes; gh pr create").ok).toBe(true);
    const view = () => JSON.parse(sh("gh pr view 12 --json state,headRefOid,mergeCommit,url").out);
    const head = sh("git rev-parse codes").out;
    expect(view()).toMatchObject({ state: "OPEN", headRefOid: head, mergeCommit: null });
    expect(sh(`gh pr merge 12 --squash --match-head-commit ${before}`).ok).toBe(false);
    expect(sh(`git -C ${remote} rev-parse main`).out).toBe(before);
    expect(sh(`gh pr merge 12 --squash --match-head-commit ${head}`).ok).toBe(true);
    const main = sh(`git -C ${remote} rev-parse main`).out;
    expect(view()).toMatchObject({ state: "MERGED", mergeCommit: { oid: main } });
    expect(sh(`git -C ${remote} rev-parse main^`).out).toBe(before);
    expect(sh(`git -C ${remote} show main:codes.txt`).out).toBe("done");
    // Main has no checks of its own, before the merge or after it: lol looks once and is done.
    const ask = (query: string) => JSON.parse(sh(`gh api graphql -f sha=${main} -f 'query=${query}'`).out).data.repository;
    expect(ask("pullRequest(number: 12)").pullRequest).toMatchObject({ state: "MERGED", baseRef: { target: { statusCheckRollup: null } } });
    expect(ask("ref(qualifiedName: $base) object(oid: $sha)")).toMatchObject({ ref: { target: { oid: main } }, object: { checkSuites: { nodes: [] }, statusCheckRollup: null } });
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test("a call that failed ends the recording, and so does a red test that is green", () => {
  const result = (tool_use_id: string, is_error: boolean) => [{ content: "go" }, { content: [{ type: "tool_result", tool_use_id, is_error, content: "exit=2" }] }];
  expect(unexpected(result("t1_0", false))).toBeUndefined();
  expect(unexpected(result("t1_0_red", true))).toBeUndefined();
  expect(unexpected(result("t1_0", true))).toBe('a call failed: "exit=2"');
  expect(unexpected(result("t1_0_red", false))).toStartWith("a call was to fail and did not");
});
