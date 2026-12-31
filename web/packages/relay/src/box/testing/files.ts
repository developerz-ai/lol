// The files of a test server, for the tests of what the page does with them; and one of the scripts
// by itself, where another program can stand in front of the real one.
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { problemIn } from '../../problem';
import { filesOf } from '../files';
import { testLine } from './line';
import { startSshd } from './sshd';

/** `setup` runs in its home first. */
export const startFiles = async (setup: string) => {
  const sshd = await startSshd();
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  await sshd.shell(setup);
  const home = (await sshd.shell('pwd')).trim();
  return {
    sshd,
    home,
    line: box.line,
    files: filesOf(box.line),
    [Symbol.asyncDispose]: async () => {
      box[Symbol.dispose]();
      await sshd[Symbol.asyncDispose]();
    },
  };
};

/** With what code it was refused. */
export const code = (work: Promise<unknown>): Promise<string | undefined> =>
  work.then(
    () => 'it worked',
    (thrown: unknown) => problemIn(thrown)?.code,
  );

/** A repository `shop` with one commit; the setup goes on in it. */
export const REPO = `
  git -c init.defaultBranch=main init -q shop && cd shop
  git config user.email a@example.com && git config user.name a
  mkdir -p src && printf 'one\\n' >src/a.ts && printf 'two\\n' >b.md && printf 'x' >old.txt
  git add . && git commit -qm one
`;

/** The script in a folder of its own, that has a `bin` before all other programs. */
export const startScript = async (script: string, setup: string) => {
  const dir = await mkdtemp(join(tmpdir(), 'lol-files-'));
  await Bun.$`cd ${dir} && mkdir bin && bash -c ${setup}`.quiet();
  return {
    dir,
    run: async (args: readonly string[], input = '') => {
      const ran = Bun.spawn(['bash', '-c', script, 'files', ...args], {
        cwd: dir,
        env: { ...process.env, HOME: dir, PATH: `${dir}/bin:${process.env.PATH}` },
        stdin: new TextEncoder().encode(input),
        stderr: 'pipe',
      });
      const out = await new Response(ran.stdout).text();
      return { code: await ran.exited, out };
    },
    [Symbol.asyncDispose]: () => rm(dir, { recursive: true, force: true }),
  };
};
