import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { stat } from 'node:fs/promises';
import { syncConfig, withProviders } from './config';
import type { ProviderSecret } from './port';
import { testLine } from './testing/line';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const provider = (name: string, more: Partial<ProviderSecret> = {}): ProviderSecret => ({
  name,
  url: `https://${name}.example.com/v1`,
  key: `key-of-${name}`,
  sort: null,
  ...more,
});

test('nothing that would run a command or break the file gets into it', () => {
  for (const bad of [
    provider('a]\n[b'),
    provider('search'),
    provider('a.b.c'),
    provider('a', { key: '!rm -rf /' }),
    provider('a', { key: '$HOME' }),
    provider('a', { url: 'https://x"\nkey = "!id' }),
  ]) {
    expect(() => withProviders('', [bad])).toThrow();
  }
  const { text } = withProviders('', [provider('a', { key: 'q"\\q' })]);
  expect(Bun.TOML.parse(text)).toEqual({ a: { url: 'https://a.example.com/v1', key: 'q"\\q' } });
});

test('every other byte of the file stays, whatever is around the block', () => {
  const mine = '# mine\n[home]\nurl = "http://127.0.0.1:1"   # local\n';
  const first = withProviders(mine, [provider('work.router', { sort: 'price' })]).text;
  expect(first.startsWith(mine)).toBe(true);
  const added = `${first}\n[late]\nurl = "https://late.example.com"\n`;
  const second = withProviders(added, [provider('openrouter', { key: null })]).text;
  expect(second.startsWith(mine)).toBe(true);
  expect(second.endsWith('\n[late]\nurl = "https://late.example.com"\n')).toBe(true);
  expect(Object.keys(Bun.TOML.parse(second)).toSorted()).toEqual(['home', 'late', 'openrouter']);
  expect(second).not.toContain('work.router');
  // The same again changes nothing, and none at all leaves what was there before us.
  expect(withProviders(second, [provider('openrouter', { key: null })]).text).toBe(second);
  expect(withProviders(first, []).text).toBe(mine);
});

// Only what the relay writes. That lol keeps these two lines, which it does from v1.20.0 on, is in
// `tests/config_parse_test.cpp`; an older one saves the file without them.
test('it writes the two marks that lol looks for', () => {
  const { text } = withProviders('', [provider('a')]);
  const lines = text.trim().split('\n');
  expect(lines[0]).toStartWith('# >>> lol on the web >>>');
  expect(lines.at(-1)).toBe('# <<< lol on the web <<<');
});

test('a provider the user wrote there wins', () => {
  const mine = '["work" . router]\nurl = "https://mine.example.com"\n[a]\n[a.b]\nkey = "x"\n';
  const made = withProviders(mine, [provider('work.router'), provider('a.b'), provider('a')]);
  expect(made.theirs).toEqual(['work.router', 'a.b']);
  expect(made.text).toContain('[a]\nurl = "https://a.example.com/v1"');
  // Also in a file that is no TOML.
  expect(withProviders('[x]\nurl = \n', [provider('x'), provider('y')]).theirs).toEqual(['x']);
});

test('a block without its last mark is left alone', () => {
  const { text } = withProviders('', [provider('a')]);
  expect(() => withProviders(text.replace('# <<<', '#'), [provider('a')])).toThrow('last one');
});

test('on a box it is private, backed up once, and a link stays a link', async () => {
  await using sshd = await startSshd();
  await sshd.write('dotfiles/lol.toml', '[mine]\nurl = "https://mine.example.com"\n', 0o644);
  await sshd.shell('mkdir -p .lol && ln -s ../dotfiles/lol.toml .lol/config.toml');
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  expect(await syncConfig(box.line, [provider('a'), provider('mine')])).toEqual(['mine']);
  await syncConfig(box.line, [provider('b')]);
  const text = (await sshd.read('dotfiles/lol.toml')) ?? '';
  expect(Object.keys(Bun.TOML.parse(text)).toSorted()).toEqual(['b', 'mine']);
  expect((await stat(`${sshd.home}/dotfiles/lol.toml`)).mode & 0o777).toBe(0o600);
  expect(await sshd.read('dotfiles/lol.toml.before-web')).toBe(
    '[mine]\nurl = "https://mine.example.com"\n',
  );
  expect(await sshd.shell('readlink .lol/config.toml; ls dotfiles')).toBe(
    '../dotfiles/lol.toml\nlol.toml\nlol.toml.before-web\n',
  );
  // The key never stands in the process list: it is not in a command.
  expect(sshd.commands.join()).not.toContain('key-of');
});

test('a file that somebody writes at the same moment is read again', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  let first = true;
  const run: typeof box.line.run = async (script, options) => {
    const ran = await box.line.run(script, options);
    if (first) await sshd.write('.lol/config.toml', '[now]\nurl = "https://now.example.com"\n');
    first = false;
    return ran;
  };
  await syncConfig({ run }, [provider('a')]);
  const text = (await sshd.read('.lol/config.toml')) ?? '';
  expect(Object.keys(Bun.TOML.parse(text)).toSorted()).toEqual(['a', 'now']);
  // Somebody who does not stop: it gives up and says so.
  const busy: typeof box.line.run = async (script, options) => {
    const ran = await box.line.run(script, options);
    if (options?.input === undefined) await sshd.shell('echo "# again" >>.lol/config.toml');
    return ran;
  };
  await expect(syncConfig({ run: busy }, [provider('b')])).rejects.toThrow('keeps writing');
});
