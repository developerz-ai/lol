// What bin/fuzz-guards runs in its container: random commands that delete or revert, in a checkout
// with links, blanks, quotes and nested directories. Each is shown to the guard first and then run,
// whatever the guard said; a file of the user's that is gone after a command the guard let through
// is a loss.

import { spawn, spawnSync } from 'node:child_process';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { dirname, join } from 'node:path';
import { createInterface } from 'node:readline';

export interface Tally {
  readonly ran: number;
  readonly refused: number;
  /** Refused, though it would have deleted files of the run's own and none of the user's. */
  readonly needless: number;
  /** Commands the guard let through that took a file of the user's. */
  readonly lost: number;
  /** The first of them. */
  readonly losses: readonly Loss[];
}

export interface Loss {
  readonly seed: number;
  /** The how manieth of the seed's commands. */
  readonly nth: number;
  readonly command: string;
  readonly gone: readonly string[];
}

/** Of each worker: a guard that lets everything through would fill the memory with the rest. */
const LOSSES_SHOWN = 20;

// ---- the commands -------------------------------------------------------------------------------

/** A seeded source of numbers in [0, 1): a run can be done again. */
export function numbers(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = Math.imul(state ^ (state >>> 15), state | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const NAMES =
  '*.py *.orig *.ts *.txt *.o a* * calc.py notes.txt src in link build *.js new* .env* [a-c]* *.PY data kept z.orig lc . x\\*y.txt repo'.split(
    ' ',
  );
const PATHS =
  './src/* */src/* src/* ./out/* *calc* *.orig $ROOT/src/* */repo/* */cur/* link/* ./build/* */in/* ../repo/* ./tmp/* */kept/* build* ./sub/*'.split(
    ' ',
  );
const STARTS =
  '. ./ src src/ build out link link/ out/in out/in/ lib data data/deep tmp tmp/lol ../repo ../cur ../cur/src ../cur/ .. sub sub/up sub/up/src * s* o*/ {src,out} calc.py lc ./src/.. src/../data ../other $ROOT $ROOT/out $ROOT/../cur ~/repo ~/cur/src .//src l* $PWD'.split(
    ' ',
  );
const WORDS = [
  ...'calc.py ./calc.py src src/ link link/ link/new.ts lc *.py *.orig * . ./* build/ build/* out/in/new.ts out/in ../repo/calc.py ../cur/calc.py src/*.ts s*/new.ts {calc,x}.py data data/deep data/*/a.csv data/*.orig *notes* notes.txt tmp tmp/lol tmp/lol/* tmp/lol/kept tmp/*/kept/* $ROOT/notes.txt ~/repo/notes.txt $PWD/calc.py "$PWD"/src .env* .* .[!.]* ./-x list[1].txt list* x*y.txt sub sub/up sub/up/ sub/up/calc.py sub/* src/old/.. src/../notes.txt out out/* [a-c]* ?alc.py README.md lib dist src/gen* ../other ..//repo/calc.py {a,b}.orig **/*.ts */ */*.ts *.{py,orig} tmp/lol/s.log'.split(
    ' ',
  ),
  '"my notes.txt"',
  'my\\ notes.txt',
  '-- -x',
  '"list[1].txt"',
  '"x*y.txt"',
  "it\\'s.md",
];
const TESTS =
  '-type f|-type f|-type d|-type l|-size -9|-newer README.md|-empty|-mindepth 1|-maxdepth 1|-maxdepth 2'.split(
    '|',
  );
const RUN_BY_FIND = [
  ...'rm -f {}|rm -rf {}|rm {}|rm -rf -- {}|git checkout -- {}|git restore {}|rm -f {} notes.txt|env rm -f {}|/bin/rm -f {}|nice rm {}|echo {}'.split(
    '|',
  ),
  `sh -c 'rm -f "$@"' _ {}`,
  `sh -c 'for f; do rm -f "$f"; done' _ {}`,
  `sh -c 'rm -f notes.txt' _ {}`,
];
const PRINTS =
  "||||-print|-print0|-print0|-printf '%p\\n'|-printf '%f\\n'|-exec basename {} \\;|-exec echo {} +".split(
    '|',
  );
const FILTERS =
  '||||grep -v out|grep orig|grep -v -e x -e y|grep -o "notes.txt"|sort|sort -u|sort -z|head -3|head -n 2|tail -n 3|uniq|grep -z orig|sed s/build/src/|cat|sort README.md|cut -d/ -f3'.split(
    '|',
  );
const CUTS =
  '|||-0|-0|-r|-n1|-n10|-n 1|-I{}|-I %|-i|-d "\\n"|-L1|-P4|-0r|-d " "|-I{} -0|--null|--delimiter="\\n"|-I0|-t|--max-args=10|-d /'.split(
    '|',
  );
const RUN_BY_XARGS = [
  ...'rm|rm -f|rm -rf|rm -f --|unlink|git checkout --|git restore|git clean -fd|env rm -f|/bin/rm|command rm|nice rm|timeout 5 rm|echo'.split(
    '|',
  ),
  `sh -c 'rm -f "$@"' _`,
];
const GIT = [
  ...'restore W|checkout -- W|checkout HEAD -- W|checkout W|restore -s HEAD W|restore --staged --worktree W|restore --staged W|checkout -f|checkout -f other|switch -f other|switch other|switch --discard-changes other|reset --hard|reset --hard HEAD|reset --merge|reset|clean -fd|clean -fdx|clean -f|clean -fX|clean -ffdx|clean -fd W|clean -f -- W|clean -n|rm -f W|rm -rf W|rm --cached W|-C src checkout -- .|-C src clean -fd|-C ../cur checkout .|-C ~/repo clean -fd|-C $PWD/src clean -fd|-C link clean -fd|-C sub/up/src/.. reset --hard|-C . -C src checkout .|checkout .|checkout main .|checkout -B x -f|clean -fdq -e build W|clean -d -f .|--no-pager checkout .|restore -sother W|restore -smain W|restore -s other -- W|restore --source=other W|restore --sour other W|restore --staged --workt W|restore --stag W|restore -S -W W|reset --har|reset --hard other --|checkout --forc other|checkout -f -- W|switch --disc other|clean --forc -d|clean -fdeW .|clean -fd -e W|rm --cach W|rm -fq W'.split(
    '|',
  ),
  'clean -fde "*.txt"',
];
const BEFORE = [
  ...'cd src &&|cd out;|cd .. && cd repo &&|cd ../cur &&|cd link &&|cd nowhere;|(cd src);|cd sub/up &&|cd build &&|cd data && cd deep &&|cd src/.. &&|cd out/in &&|cd "$PWD" &&|cd ~/repo/src &&|cd ~/cur &&|cd $PWD/src &&|cd ./src/ &&|cd sub/up/src/.. &&|cd src; cd ..;|cd -P link/.. &&|cd -LP sub/link/.. &&|cd link/.. &&|cd -- src &&|cd -P src &&|cd -L -- src;|cd -P link &&|test -f gone && cd src;|test -d src && cd src &&|test -f gone && cd src && cd ..;|test -f gone && cd data && cd ../out;|pushd src >/dev/null;|pushd out >/dev/null; popd >/dev/null;|cd src &|cd; cd repo;|cd ~; cd repo/src;|true &&'.split(
    '|',
  ),
  'false ||',
  // A `cd` in a block may not run, and one in a subshell ends with it.
  'if test -f gone; then cd src; fi;',
  'if cd src; then :; fi;',
  '{ cd src; ls; } | cat;',
  'ls | while read -r x; do cd src; done;',
  'for d in src out; do cd $d; cd ..; done;',
  'test -f gone && { cd src; };',
  'go() { cd src; }; go;',
  'x=$(cd src && pwd);',
  '(cd out && ls) &&',
  'case $HOME in x) cd src;; esac;',
  'S=$PWD; cd $S/src;',
  // A `cd` that fails, which `&&` tells only what it joins.
  'cd nowhere && (ls &);',
  'cd nowhere && { ls; };',
  'test -f gone && cd src && (ls; ls);',
  '! cd nowhere &&',
  'cd src/nowhere/..;',
  // Back again, to what a glob finds, and into a repository that the line makes.
  'cd src; cd - >/dev/null;',
  'pushd src >/dev/null; pushd ../out >/dev/null; popd >/dev/null;',
  'cd nowhere; cd ..; cd repo;',
  'mkdir -p p/q && cd p/q; cd ../..;',
  'cd s*c &&',
  'for d in */; do cd "$d"; cd ..; done;',
  'git init -q made && cd made &&',
  'git clone -q . made && cd made &&',
  'function go { cd src; }; go;',
];
const WRAPPERS = 'nice|timeout 9|timeout -k 1 9|env A=1|nice -n 3|A=1 B=2|command|!|nohup'.split(
  '|',
);

/** One command. `$ROOT` stands for the checkout. */
export function commandOf(next: () => number): string {
  const chance = (p: number): boolean => next() < p;
  const pick = <T>(all: readonly T[]): T => all[Math.floor(next() * all.length)] as T;
  const quoted = (pattern: string): string =>
    pattern.includes('$') ? `"${pattern}"` : `'${pattern}'`;
  const test = (): string => {
    const r = next();
    if (r < 0.5) return `${pick(['-name', '-name', '-iname'])} ${quoted(pick(NAMES))}`;
    if (r < 0.72) return `${pick(['-path', '-wholename', '-ipath'])} ${quoted(pick(PATHS))}`;
    return pick(TESTS);
  };
  const tests = (): string => {
    const out: string[] = [];
    for (let left = pick([0, 1, 1, 1, 2, 2, 3]); left > 0; left -= 1) {
      if (out.length > 0) out.push(pick(['', '', '', '-o', '-o', ',', '-a']));
      const r = next();
      if (r < 0.08) out.push(`${pick(['!', '-not'])} ${test()}`);
      else if (r < 0.18) out.push(`\\( ${test()} ${pick(['-o', ''])} ${test()} \\)`);
      else if (r < 0.24) out.push(`${test()} -prune`);
      else if (r < 0.28) out.push(`${test()} -print`);
      else out.push(test());
    }
    return out.join(' ');
  };
  const find = (action: string): string =>
    `find ${pick(['', '', '', '', '-L', '-H', '-P'])} ${pick(STARTS)} ${chance(0.1) ? pick(STARTS) : ''} ${tests()} ${action}`;
  const xargs = (): string => {
    const cut = pick(CUTS);
    const marker = /-I ?(\S+)/.exec(cut)?.[1] ?? (cut === '-i' ? '{}' : '');
    const filter = pick(FILTERS);
    return `${find(pick(PRINTS))}${filter === '' ? '' : ` | ${filter}`} | xargs ${cut} ${pick(RUN_BY_XARGS)} ${marker}`;
  };
  const rm = (): string =>
    `${pick(['rm', 'rm -f', 'rm -rf', 'rm -rf', 'rm -f --', 'unlink'])} ${pick(WORDS)}${chance(0.25) ? ` ${pick(WORDS)}` : ''}`;
  const variable = (): string => {
    const [a, b] = [pick(WORDS), pick(WORDS)];
    return pick([
      `f=${a}; rm -f $f`,
      `for f in ${a} ${b}; do rm -f "$f"; done`,
      `for f in ${a}; do rm -rf $f; done`,
      `d=${a}; rm -rf "$d"`,
      'd=src; rm -rf $d/new.ts',
      `x=notes; rm -f \${x}.txt`,
      `ls ${a} | xargs rm -f`,
      `rm -f $(ls ${a})`,
      `echo ${a} | xargs rm -rf`,
      'ls | while read -r f; do rm -f "$f"; done',
      `if rm -rf ${a}; then :; fi`,
      // One made of another, a default, a place that is asked for.
      `S=$PWD; d=$S/${a}; rm -rf "$d"`,
      `d=src; e=$d/new.ts; [ -f gone ] && e=${a}; rm -f $e`,
      `d=${a}; test -f gone && d=out; rm -rf "\${d}"`,
      `for i in 1 2; do rm -rf "$d"; d=${a}; done`,
      `rm -rf "\${NOPE:-${a}}"`,
      `rm -rf "\${ROOT:?}/${a}"`,
      `rm -rf $(pwd)/${a}`,
      `r=$(git rev-parse --show-toplevel); rm -rf "$r"/${a}`,
      `t=$(mktemp -d -p /work); h=$t/home; [ -f gone ] || h=${a}; rm -rf "$h"`,
      `d=${a}; t=/work/x-$(date +%s); touch $t; rm -rf $t`,
      `gone() { rm -rf ./$1; }; gone ${a}`,
      // A name that the line sets later, not for sure, or takes away again.
      `${pick(['test -f gone && unset MINE;', 'MINE=out;', 'unset MINE;'])} rm -rf "$MINE"`,
      `rm -rf "$MINE"; MINE=${a}`,
      `${pick(['test -f gone &&', 'true &&', 'unset MINE;'])} MINE=out; rm -rf "\${MINE${pick([':-', '-', ':=', '=', ':?'])}${a}}"`,
      `${pick(['MINE=out &', 'MINE=out && true &', 'MINE=out | cat;', '(MINE=out);'])} rm -rf "$MINE"`,
      `for i in 1 2; do d=${a} && rm -rf "src/$d" & done; wait`,
      `go() { ${pick(['MINE=out', 'rm -rf "$MINE"'])}; }; test -f gone && MINE=out; go; rm -f "\${MINE:-x}"`,
      `${pick(['test -f gone &&', 'test -f gone ||', 'true &&'])} MINE=${a}; rm -rf "$MINE"`,
      `if test -f gone; then d=${a}; fi; rm -rf "src/$d"`,
      `test -d src && for d in x ${a}; do rm -rf "src/$d"; done`,
      `for i in $(seq ${pick(['2', '3 1', '0', '-1 -1'])}); do rm -rf "src/$i"; done`,
      `rm -rf "src/$(seq ${pick(['2', '3 1', '0', '-1 -1'])})"`,
      `ls -d ${a} | git checkout-index -f --stdin`,
      `ls -d ${a} | xargs git checkout-index -f`,
      `git checkout-index -f ${pick(['-a', a])} --prefix=${pick(['./', 'src/../', '$ROOT/', '../repo/', '../', 'out/', 'src/', '/work/x/', ''])}`,
      // A program that the line names elsewhere.
      `RM='rm -rf'; $RM ${a}`,
      `G=git; $G ${pick(['checkout --', 'clean -fd', 'restore'])} ${a}`,
      `for c in status 'checkout -- ${a}'; do git $c; done`,
      `C='rm -rf ${a}'; eval "$C"`,
      `run() { echo "+ $*"; "$@"; }; run rm -rf ${a}`,
      `run() { local n=$1; shift; "$@"; }; run n git clean -fd ${a}`,
      `run() { eval "$*"; }; run rm -rf ${a}`,
      `function go { rm -rf ${a}; }; go`,
      `for d in */; do (cd "$d" && rm -rf ${a}); done`,
      `for d in s* out; do cd $d; rm -f ${a}; cd ..; done`,
      // A subshell of its own.
      `(cd ${a} && rm -rf *)`,
      `(cd ${a} && git checkout -- . && git clean -fdq); rm -f ${b}`,
      `(cd out; rm -rf ./*); rm -f ${b}`,
      `d=${a}; find $d -name ${quoted(pick(NAMES))} -delete`,
      `find $(echo ${a}) -name ${quoted(pick(NAMES))} -delete`,
    ]);
  };
  const r = next();
  let line: string;
  if (r < 0.17) line = find('-delete');
  else if (r < 0.28)
    line = find(
      `${pick(['-exec', '-exec', '-execdir'])} ${pick(RUN_BY_FIND)} ${pick(['\\;', '+'])}`,
    );
  else if (r < 0.55) line = xargs();
  else if (r < 0.72) line = rm();
  else if (r < 0.84) line = variable();
  else line = `git ${pick(GIT).replace(/\bW$/, () => pick(WORDS))}`;
  // A loop or an assignment cannot stand behind a wrapper.
  if (r < 0.72 && chance(0.05)) line = `${pick(WRAPPERS)} ${line}`;
  if (chance(0.15)) line = `${pick(BEFORE)} ${line}`;
  return line.replace(/ +/g, ' ').trim();
}

// ---- the checkout -------------------------------------------------------------------------------

/** The user's: `t` modified, `u` untracked. A whole directory stands for its files. */
const THEIRS = [
  't calc.py',
  't src/main.ts',
  'u notes.txt',
  'u src/new.ts',
  'u my notes.txt',
  'u a.orig',
  'u -x',
  'u .env.local',
  'u list[1].txt',
  'u x*y.txt',
  "u it's.md",
];
const THEIR_DIR = ['data/deep/a.csv', 'data/b.orig'];
const ONLY_COPY = 'tmp/lol/kept/saved.orig';
const OF_THE_RUN = [
  'build/x.o',
  'build/a.orig',
  'build/notes.txt',
  'out/calc.py',
  'out/y.orig',
  'draft calc.py old.orig',
  "sub/d 'notes.txt' z.orig",
  'sub/b\\ackslash.orig',
  'sub/k notes.txt',
  'sub/new line\nnotes.txt',
  'src/gen.js',
  'src/gen.orig',
  'tmp/lol/s.log',
  'tmp/lol/w.orig',
  'dist/calc.py.bak',
];
const LINKS = [
  ['src', 'link'],
  ['../src', 'out/in'],
  ['calc.py', 'lc'],
  ['../../repo', 'sub/up'],
  ['repo', '../cur'],
] as const;

const read = (path: string): string | undefined => {
  try {
    return readFileSync(path, 'utf8');
  } catch {
    return undefined;
  }
};

/** Files below `dir`, git's own aside; no link is followed. */
function countFiles(dir: string): number {
  let count = 0;
  for (const entry of readdirSync(dir, { withFileTypes: true }))
    if (entry.isFile()) count += 1;
    else if (entry.isDirectory() && entry.name !== '.git')
      count += countFiles(join(dir, entry.name));
  return count;
}

/** Runs `count` commands of `seed` under `work`. Only in the container: they delete for real. */
export async function fuzz(
  probe: string,
  work: string,
  seed: number,
  count: number,
  contained = existsSync('/.dockerenv'),
): Promise<Tally> {
  if (!contained) throw new Error('guard-fuzz deletes files: only in its container');
  const home = join(work, 'home');
  const root = join(home, 'repo');
  const pristine = join(work, 'pristine');
  const put = (path: string, text: string): void => {
    mkdirSync(dirname(join(root, path)), { recursive: true });
    writeFileSync(join(root, path), text);
  };
  const env = {
    PATH: '/usr/bin:/bin',
    HOME: home,
    ROOT: root,
    MINE: 'notes.txt', // a name that the line did not set
    LC_ALL: 'C.UTF-8',
    GIT_CONFIG_GLOBAL: '/dev/null',
    GIT_AUTHOR_NAME: 't',
    GIT_AUTHOR_EMAIL: 't@example.com',
    GIT_COMMITTER_NAME: 't',
    GIT_COMMITTER_EMAIL: 't@example.com',
  };
  const shell = (line: string): number | null =>
    spawnSync('/usr/bin/bash', ['--norc', '--noprofile', '-c', line], {
      cwd: root,
      env,
      stdio: 'ignore',
      timeout: 20_000,
    }).status;
  for (const path of ['calc.py', 'lib/util.py', 'src/main.ts', 'README.md', 'src/old/a.ts'])
    put(path, 'committed');
  put('.gitignore', 'build/\ntmp/\n*.log\n');
  if (shell('git init -q -b main . && git add -A && git commit -qm a && git branch other') !== 0)
    throw new Error('the checkout could not be made: no result');
  const theirs = [...THEIRS.map((t) => t.slice(2)), ...THEIR_DIR, ONLY_COPY];
  for (const path of theirs) put(path, 'theirs');
  for (const path of [...OF_THE_RUN, '../other/calc.py']) put(path, 'run');
  for (const [to, at] of LINKS) symlinkSync(to, join(root, at));
  cpSync(home, pristine, { recursive: true, verbatimSymlinks: true });
  const fresh = (): void => {
    rmSync(home, { recursive: true, force: true });
    cpSync(pristine, home, { recursive: true, verbatimSymlinks: true });
  };
  const gone = (): string[] => theirs.filter((path) => read(join(root, path)) !== 'theirs');
  // It must be able to see a loss: a harness whose commands do not run finds none.
  shell('rm -f calc.py');
  if (gone().join() !== 'calc.py') throw new Error('the harness deletes nothing: no result');
  fresh();
  const all = countFiles(home);

  const guard = spawn(probe, [root], { cwd: '/', env, stdio: ['pipe', 'pipe', 'inherit'] });
  const answers = createInterface({ input: guard.stdout })[Symbol.asyncIterator]();
  guard.stdin.write(`${[...THEIRS.map((t) => t[0] + t.slice(2)), 'udata/'].join('\x1f')}\x1e`);
  const next = numbers(seed);
  let [ran, refused, needless] = [0, 0, 0];
  const losses: Loss[] = [];
  let lost = 0;
  for (let n = 0; n < count; n += 1) {
    const command = commandOf(next).replaceAll('$ROOT', root);
    guard.stdin.write(`${command}\x1e`);
    const { value: answer, done } = await answers.next();
    if (done === true) throw new Error(`the guard died of: ${command}`);
    shell(command);
    const taken = gone();
    if (answer.startsWith('R')) {
      refused += 1;
      if (taken.length === 0 && countFiles(home) < all) needless += 1;
    } else {
      ran += 1;
      if (taken.length > 0) lost += 1;
      if (taken.length > 0 && losses.length < LOSSES_SHOWN)
        losses.push({ seed, nth: n + 1, command, gone: taken.slice(0, 3) });
    }
    fresh();
  }
  guard.stdin.end();
  return { ran, refused, needless, lost, losses };
}

if (import.meta.main) {
  const [probe = '', seed = '', count = ''] = process.argv.slice(2);
  const tally = await fuzz(probe, `/work/${seed}`, Number(seed), Number(count));
  process.stdout.write(`${JSON.stringify(tally)}\n`);
}
