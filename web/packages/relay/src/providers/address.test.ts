import { expect, test } from 'bun:test';
import { caught } from '../testing/caught';
import { apiUrl, checkName, isOpenRouter, nameFor, readAddress, written } from './address';

test('plain http is for the server itself, and an address is all there is in it', async () => {
  for (const typed of [
    'http://router.example.com',
    'http://10.0.0.1',
    'http://127.0.0.1.example.com',
    'ftp://a.example.com',
    'https://bank.example.com@evil.example.com',
    'https://',
    'a b',
  ]) {
    expect([typed, (await caught(() => readAddress(typed))).code]).toEqual([typed, 'invalid']);
  }
  for (const typed of ['http://localhost:11434', 'http://127.0.0.1:1/v1', 'http://[::1]:80']) {
    expect(readAddress(typed).protocol).toBe('http:');
  }
});

test('an address is written as it was meant', () => {
  const as = (typed: string) => written(readAddress(typed));
  expect(as(' router.example.com ')).toBe('https://router.example.com');
  expect(as('https://openrouter.ai/api/v1/')).toBe('https://openrouter.ai/api/v1');
  expect(as('https://a.example.com/v1?x=1#top')).toBe('https://a.example.com/v1?x=1');
});

test('the list is under the version in the path, or under /v1', () => {
  const at = (typed: string) => apiUrl(readAddress(typed), '/models');
  expect(at('https://v1.example.com')).toBe('https://v1.example.com/v1/models');
  expect(at('https://openrouter.ai/api/v1')).toBe('https://openrouter.ai/api/v1/models');
  expect(at('https://a.example.com/paas/v4')).toBe('https://a.example.com/paas/v4/models');
  expect(at('https://a.example.com/v1beta/openai')).toBe(
    'https://a.example.com/v1beta/openai/models',
  );
  expect(at('https://a.example.com/x?k=1')).toBe('https://a.example.com/x/v1/models?k=1');
  expect(isOpenRouter(readAddress('openrouter.ai'))).toBe(true);
  expect(isOpenRouter(readAddress('notopenrouter.ai'))).toBe(false);
});

test('names follow the rules of lol', async () => {
  const problem = async (name: string, taken: string[] = []) =>
    (await caught(() => checkName(name, taken))).message;
  for (const name of ['', 'a b', 'a.b.c', '.a', 'a.', 'ä', '[x]']) {
    expect(await problem(name)).toContain('letters');
  }
  for (const name of ['search', 'Fallback', 'env', 'env.x', 'search.x']) {
    expect(await problem(name)).toContain('for itself');
  }
  expect(await problem('work', ['work.router'])).toContain('clash');
  expect(await problem('Work.zai', ['work'])).toContain('clash');
  checkName('work.zai', ['work.router', 'openrouter']);
});

test('a provider is named after its host, and numbered when that is taken', () => {
  const name = (typed: string, taken: string[] = []) => nameFor(readAddress(typed), taken);
  expect(name('https://api.deepseek.com')).toBe('deepseek');
  expect(name('https://router.example.com')).toBe('router');
  expect(name('https://api.example')).toBe('api');
  expect(name('https://203.0.113.7')).toBe('local');
  expect(name('http://localhost:1')).toBe('local');
  expect(name('https://router.example.com', ['Router', 'router-2'])).toBe('router-3');
  expect(name('https://env.example.com')).toBe('env-2');
});
