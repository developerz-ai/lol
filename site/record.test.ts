import { expect, test } from "bun:test";
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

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
