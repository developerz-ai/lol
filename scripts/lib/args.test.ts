import { describe, expect, test } from 'bun:test';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs, parseDuration } from './args';
import { ScriptExit } from './exit';

describe('parseArgs', () => {
  test('an unknown flag is a usage error, not ignored', () => {
    const args = parseArgs(['--prnue']);
    expect(() => onlyFlags(args, ['prune'])).toThrow(ScriptExit);
    try {
      onlyFlags(args, ['prune']);
    } catch (error) {
      expect((error as ScriptExit).code).toBe(64);
      expect((error as ScriptExit).message).toBe('unknown option --prnue: there is --prune -h');
    }
  });

  test('a boolean flag never eats the next positional', () => {
    const args = parseArgs(['--prune', 'x'], ['prune']);
    expect(flagBool(args, 'prune')).toBe(true);
    expect(args.positional).toEqual(['x']);
  });

  test('values by space or =, -h as help, positionals kept in order', () => {
    const args = parseArgs(['23', '--timeout', '30m', '--only=tidy', '-h', 'b']);
    expect(flagString(args, 'timeout')).toBe('30m');
    expect(flagString(args, 'only')).toBe('tidy');
    expect(flagBool(args, 'help')).toBe(true);
    expect(args.positional).toEqual(['23', 'b']);
  });
});

describe('parseDuration', () => {
  test('rejects what it cannot read', () => {
    expect(parseDuration('1x')).toBeUndefined();
    expect(parseDuration('1h30m')).toBeUndefined();
    expect(parseDuration('')).toBeUndefined();
  });

  test('seconds, minutes, hours', () => {
    expect(parseDuration('90')).toBe(90_000);
    expect(parseDuration('90s')).toBe(90_000);
    expect(parseDuration('30m')).toBe(1_800_000);
    expect(parseDuration('1h')).toBe(3_600_000);
  });
});

test('a value flag given without its value is a usage error, never "absent"', () => {
  expect(() => flagString(parseArgs(['--only']), 'only')).toThrow('--only needs a value');
  expect(() => flagString(parseArgs(['--only=']), 'only')).toThrow('--only needs a value');
  expect(flagString(parseArgs([]), 'only')).toBeUndefined();
});

describe('flagRepo', () => {
  test('owner/name, absent, or a usage error', () => {
    expect(flagRepo(parseArgs(['--repo', 'acme/app.js']))).toBe('acme/app.js');
    expect(flagRepo(parseArgs([]))).toBeUndefined();
    for (const bad of ['acme', 'acme/app/x', 'https://github.com/acme/app']) {
      try {
        flagRepo(parseArgs([`--repo=${bad}`]));
        throw new Error(`accepted ${bad}`);
      } catch (error) {
        expect((error as ScriptExit).code).toBe(64);
      }
    }
  });
});

test('a flag given twice is refused, never silently replaced', () => {
  for (const argv of [
    ['--file', 'a.json', '--file', 'b.json'],
    ['--file=a.json', '--file', 'b.json'],
    ['--json', '--json'],
  ]) {
    try {
      parseArgs(argv, ['json']);
      throw new Error(`accepted ${argv.join(' ')}`);
    } catch (error) {
      expect((error as ScriptExit).code).toBe(64);
    }
  }
});
