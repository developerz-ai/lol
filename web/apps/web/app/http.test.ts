import { configuredHttp, resetHttpConfig } from '@ultimat3/http';
import { afterAll, expect, unitTest } from '@ultimat3/testing';
import { cspExtend } from './http';

// Read once, at import: importing the module is the registration.
const declared = configuredHttp();

afterAll(() => resetHttpConfig());

unitTest('a deployed page opens no plain connection, not even to this machine', () => {
  const { 'connect-src': connect = [] } = cspExtend(false);
  expect(connect).toEqual(['https:', 'wss:']);
  expect(cspExtend(true)['connect-src']).toContain('ws://localhost:*');
});

unitTest('only connections and pictures are wider than the framework’s own policy', () => {
  expect(Object.keys(declared?.security?.csp?.extend ?? {}).sort()).toEqual([
    'connect-src',
    'img-src',
  ]);
});

unitTest('no other site may call this one with its visitors’ cookies', () => {
  expect(declared?.cors?.origins).toEqual([]);
});
