// The framework's own rules for a disk, against this one. What a rollout needs of it on top is the
// framework's to test; that both replicas read it is Postgres's.

import { setDefaultTimeout } from 'bun:test';
import { behavesLike, expect, unitTest } from '@ultimat3/testing';
import { storageDriverConformance } from '@ultimat3/testing/conformance';
import { useDatabase } from '../../test/database';
import { postgresDisk } from './disk';

useDatabase();
// One check stores 3 MB, which the database inside this process takes seconds for.
setDefaultTimeout(60_000);

behavesLike(storageDriverConformance, () => postgresDisk());

unitTest('an address of a file here is one that nobody accepts', async () => {
  const disk = postgresDisk();
  const [one, two] = [await disk.signedUrl('a.css'), await disk.signedUrl('a.css')];
  // Signed with a secret that is gone with the call.
  expect(one).not.toBe(two);
});
