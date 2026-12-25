import { afterEach, beforeEach, expect, unitTest } from '@ultimat3/testing';
import { keepPlace, takePlace } from './place-keeper';

const kept = new Map<string, string>();
const browser = globalThis as { location?: unknown; sessionStorage?: unknown };
const real = { location: browser.location, sessionStorage: browser.sessionStorage };

const openAt = (hash: string): void => {
  browser.location = { hash };
};

beforeEach(() => {
  kept.clear();
  browser.sessionStorage = {
    getItem: (key: string) => kept.get(key) ?? null,
    setItem: (key: string, value: string) => void kept.set(key, value),
    removeItem: (key: string) => void kept.delete(key),
  };
});

afterEach(() => {
  Object.assign(browser, real);
});

unitTest('nothing in the address, nothing kept', () => {
  for (const hash of ['', '#']) {
    openAt(hash);
    keepPlace();
    expect(takePlace()).toBeNull();
  }
});

unitTest('a join link comes back once, and is gone from the device', () => {
  openAt('#/join/https%3A%2F%2Frelay.example.com~a~b');
  keepPlace();
  expect(takePlace()).toBe('#/join/https%3A%2F%2Frelay.example.com~a~b');
  expect(takePlace()).toBeNull();
  expect(kept.size).toBe(0);
});
