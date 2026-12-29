// Which statements carry the bytes of a file. A build has six megabytes of them, and each pod asks
// about every file twice when it starts.
import { recordingClient, setDbClient } from '@ultimat3/db';
import { expect, unitTest } from '@ultimat3/testing';
import { factsAt, factsUnder, keepFile } from './repo';

unitTest('a file’s bytes go to the database, and only who reads it gets them back', async () => {
  const client = recordingClient();
  setDbClient(client);
  try {
    await keepFile({ key: 'a.js', facts: '{}', body: new Uint8Array(9), storedAt: new Date() });
    await factsAt('a.js');
    await factsUnder('', '', 10);
  } finally {
    setDbClient(undefined);
  }
  const [kept = '', ...asked] = client.texts;
  expect(kept).toStartWith('insert into "kept_files"');
  expect(kept).not.toContain('returning');
  expect(asked).toHaveLength(2);
  for (const text of asked) expect(text).toMatch(/^\s*select key, facts, stored_at as/);
});
