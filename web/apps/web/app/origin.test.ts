import { expect, unitTest } from '@ultimat3/testing';
import { isDevelopment, isLocal, originOf } from './origin';

unitTest('a process that names no environment is a deployed one', () => {
  expect(isDevelopment({})).toBe(false);
  expect(isLocal({})).toBe(false);
  expect(isLocal({ ULTIMATE_ENV: 'production' })).toBe(false);
  expect(isDevelopment({ ULTIMATE_ENV: 'test' })).toBe(false);
  expect(isLocal({ ULTIMATE_ENV: 'test' })).toBe(true);
  expect(isDevelopment({ ULTIMATE_ENV: 'development' })).toBe(true);
});

unitTest('the origin has one spelling, whatever stands behind the host', () => {
  expect(originOf('https://hub.example.com/', 4300)).toBe('https://hub.example.com');
  expect(originOf('https://hub.example.com:443/a', 4300)).toBe('https://hub.example.com');
  expect(originOf('', 4300)).toBe('http://localhost:4300');
  expect(originOf(undefined, 4400)).toBe('http://localhost:4400');
});
