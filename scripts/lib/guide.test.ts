// docs/guide names only commands, flags and variables that exist, and every one `lol -h` shows.

import { describe, expect, test } from 'bun:test';
import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';

const root = join(import.meta.dir, '../..');
const read = (path: string) => readFileSync(join(root, path), 'utf8');

// The main help: the one raw string that starts with the program's name (the subcommands have
// their own -h strings beside it).
const help =
  read('src/lol/cli.cpp')
    .split('R"(')
    .find((s) => s.startsWith('lol — '))
    ?.split(')"')[0] ?? '';
const usage = help.split('\n').filter((line) => line.startsWith('  lol '));
const flags = new Set(usage.flatMap((line) => line.match(/(?<= \[?)--?[a-z][\w-]*/g) ?? []));
const subcommands = new Set(usage.flatMap((line) => line.match(/^ {2}lol ([a-z]+) /)?.[1] ?? []));
const quoted = (source: string, name: string) =>
  source
    .split(name)[1]
    ?.split('}')[0]
    ?.match(/(?<=")[a-z]+(?=")/g) ?? [];
const commandsHpp = read('src/lol/agent/commands.hpp');
const slash = new Set([
  ...quoted(commandsHpp, 'kRunCommands{'),
  ...quoted(commandsHpp, 'kHousekeeping{'),
  ...quoted(commandsHpp, 'kClearToo{'),
  // A repo's own command named like one of lol's is `/l<name>`, l for local (agent/imports.cpp).
  ...(read('src/lol/agent/imports.cpp').includes('.name.insert(0, "l")')
    ? quoted(commandsHpp, 'kRunCommands{').map((n) => `l${n}`)
    : []),
  // The REPL answers /help itself, from the lists above.
  ...(read('src/lol/app/repl_desk.cpp').includes('input.name == "help"') ? ['help'] : []),
]);

type Found = { flags: string[]; subcommands: string[]; slash: string[]; env: string[] };

// What one page names in code: `lol …` as a command line, `/name`, and LOL_… variables.
function named(md: string): Found {
  const fences = [...md.matchAll(/```[a-z]*\n([\s\S]*?)```/g)].map((m) => m[1] ?? '');
  const spans = [...md.replace(/```[\s\S]*?```/g, '').matchAll(/`([^`\n]+)`/g)].map(
    (m) => m[1] ?? '',
  );
  const lines = [...spans, ...fences.flatMap((f) => f.split('\n'))];
  // Without what is quoted (the task is free text) and without a comment, each side of a pipe.
  const calls = lines
    .map((line) => line.replace(/(["']).*?\1/g, 'TEXT').split(' #')[0] ?? '')
    .flatMap((line) => line.replace(/^\$ /, '').split(' | '))
    .flatMap((call) => call.match(/^lol( .*)/)?.[1] ?? []);
  return {
    flags: calls.flatMap((args) => args.match(/(?<= )--?[a-z][\w-]*/g) ?? []),
    subcommands: calls.flatMap((args) => args.match(/^ ([a-z]+)\b/)?.[1] ?? []),
    slash: lines.flatMap((line) => line.match(/^(?:❯ )?\/([a-z]+)(?= |$)/)?.[1] ?? []),
    env: md.match(/\bLOL_[A-Z_]+/g) ?? [],
  };
}

const pages = readdirSync(join(root, 'docs/guide')).map((file) => ({
  file,
  md: read(`docs/guide/${file}`),
}));

test('the main help was found: an empty one would let every check below pass', () => {
  expect(usage.length).toBeGreaterThan(3);
  expect(flags.size).toBeGreaterThan(3);
});

describe('the guide', () => {
  test('what is read from the sources is there', () => {
    expect(flags).toContain('--max-cost');
    expect(flags).toContain('-p');
    expect(subcommands).toContain('init');
    expect(slash).toContain('feature');
    expect(slash).toContain('compact');
  });

  test('named() finds a made-up flag, command and variable', () => {
    const md =
      'Run `lol --nope "with -x"` or `/nope now`.\n```\n$ lol nope | lol -z # -y\n```\nLOL_NOPE';
    expect(named(md)).toEqual({
      flags: ['--nope', '-z'],
      subcommands: ['nope'],
      slash: ['nope'],
      env: ['LOL_NOPE'],
    });
    expect(named('`lol nope`').subcommands).toEqual(['nope']);
  });

  for (const { file, md } of pages) {
    test(`${file} names only what exists`, () => {
      const found = named(md);
      // Commands and skills the page itself defines as an example.
      const own = [...md.matchAll(/\.claude\/(?:commands|skills)\/([a-z]+)/g)].map((m) => m[1]);
      const sources =
        read('install.sh') +
        read('src/lol/update/self_update.hpp') +
        read('src/lol/app/auto_staff.hpp') +
        read('src/lol/app/link.hpp');
      expect(found.flags.filter((f) => !flags.has(f))).toEqual([]);
      expect(found.subcommands.filter((s) => !subcommands.has(s))).toEqual([]);
      expect(found.slash.filter((s) => !slash.has(s) && !own.includes(s))).toEqual([]);
      expect(found.env.filter((e) => !sources.includes(e))).toEqual([]);
    });
  }

  test('trouble.md names only messages that lol or its installer prints', () => {
    // As a user reads them: a string that goes on in the next line of the source is one.
    const sources = [...new Bun.Glob('src/**/*.{cpp,hpp}').scanSync(root), 'install.sh']
      .map(read)
      .join('\n')
      .replace(/"\s*\n\s*"/g, '');
    const said = [...read('docs/guide/trouble.md').matchAll(/^\| (`.*?) \| /gm)]
      .flatMap(([, cell = '']) => [...cell.matchAll(/`([^`/][^`]*)`/g)].map((m) => m[1] ?? ''))
      .filter((message) => !message.startsWith('lol: ')); // the shell's own
    // The longest run of words in it that is no name, number or url of the example.
    const words = (message: string) =>
      message
        .replace(/\S*[$/.]\S*|modles|lol models|pid/g, '…')
        .split(/[^a-z ,;-]+/i)
        .map((part) => part.trim())
        .reduce((a, b) => (b.length > a.length ? b : a), '');
    expect(said.length).toBeGreaterThan(20);
    expect(said.filter((message) => !sources.includes(words(message)))).toEqual([]);
  });

  test('its scripts read only --json events that exist', () => {
    const contract = read('docs/idea/15-contracts.md');
    const events = new Set([...contract.matchAll(/^\{"t":"(\w+)"/gm)].map((m) => m[1]));
    const asked = pages.flatMap(({ md }) =>
      [...md.matchAll(/(?:\.t|\["t"\]) ?== ?"(\w+)"/g)].map((m) => m[1]),
    );
    expect(asked).toContain('usage');
    expect(asked.filter((t) => !events.has(t))).toEqual([]);
  });

  test('every flag, subcommand and slash command is in it', () => {
    const all = pages.map(({ md }) => named(md));
    const missing = (known: Set<string>, kind: keyof Found) =>
      [...known].filter((name) => !all.some((found) => found[kind].includes(name)));
    expect(missing(flags, 'flags')).toEqual([]);
    expect(missing(subcommands, 'subcommands')).toEqual([]);
    expect(missing(slash, 'slash')).toEqual([]);
  });
});
