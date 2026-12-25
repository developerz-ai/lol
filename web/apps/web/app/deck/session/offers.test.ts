import { describe, expect, test } from 'bun:test';
import { COMMANDS, LEVELS, meantBy, offered, wantsModels } from './offers';

const MODELS = [
  { ref: 'openrouter/z-ai/glm-5.4', name: 'GLM 5.4' },
  { ref: 'openrouter/anthropic/claude-opus-5.5', name: 'Claude Opus 5.5' },
  { ref: 'zai/glm-5.4', name: 'GLM 5.4 (z.ai)' },
];
const names = (text: string) => offered(text, MODELS).map(({ name }) => name);
const lines = (text: string) => offered(text, MODELS).map(({ line }) => line);

describe('offered', () => {
  test('none for words, for a command that takes words, or when nothing fits', () => {
    for (const text of ['', 'goal', '/goal ', '/goal fix', '/zzz', 'a /goal', '/model\nx', '//']) {
      expect(offered(text, MODELS)).toEqual([]);
    }
  });

  test('all after the slash, then those that begin with it, then those that hold it', () => {
    expect(names('/')).toHaveLength(COMMANDS.length);
    expect(names('/c')).toEqual(['compact', 'clear']);
    expect(names('/l')).toEqual(['goal', 'planx', 'model', 'clear']);
    expect(lines('/go')).toEqual(['/goal ']);
    expect(lines('/stat')).toEqual(['/status']);
  });

  test('levels after /effort, none once one stands there', () => {
    expect(names('/effort ')).toEqual([...LEVELS]);
    expect(lines('/effort m')).toEqual(['/effort medium', '/effort max']);
    expect(offered('/effort max', MODELS)).toEqual([]);
  });

  test('models after /model, by any part of the name, a whole line each', () => {
    expect(names('/model ')).toHaveLength(3);
    expect(lines('/model GLM z.ai')).toEqual(['/model zai/glm-5.4']);
    expect(lines('/model opus')).toEqual(['/model openrouter/anthropic/claude-opus-5.5']);
    expect(offered('/model zai/glm-5.4', MODELS)).toEqual([]);
    expect(wantsModels('/model ')).toBe(true);
    expect(wantsModels('/model')).toBe(false);
  });

  test('no more models than one reads', () => {
    const many = Array.from({ length: 300 }, (_, at) => ({ ref: `a/m${at}`, name: `M ${at}` }));
    expect(offered('/model ', many)).toHaveLength(40);
  });
});

test('what lol answers on its terminal only is not sent', () => {
  expect(['/model', '/effort'].map(meantBy)).toEqual(['word', 'word']);
  expect(meantBy('/resume')).toBe('terminal');
  expect(meantBy('/exit')).toBe('close');
  for (const line of ['/model opus', '/resume 3', '/clear', '/exit now', 'why?']) {
    expect(meantBy(line)).toBe('send');
  }
});
