// relay.sh as an update: the relay from before goes once the new one works, and else it is back.
import { Database } from 'bun:sqlite';
import { expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Store } from './src/store/store';
import { DOCKER, LINK, run } from './src/testing/machine';

test('run again it updates in place: its own ports, the same settings', async () => {
  const old =
    'PATH=/usr/bin\nRELAY_HOST=old.example.com\nRELAY_NAME=ours\nRELAY_ACME_CA=https://a/dir\n';
  const own = DOCKER.replace('exec)', 'ps) echo lol-relay ;;\n  exec)');
  const { code, log, out, boxes, left, isKept } = await run(
    { programs: { docker: own }, env: { RELAY_NAME: 'new name', RELAY_ACME_CA: '' } },
    old,
  );
  expect(code).toBe(0);
  const steps = log
    .filter((line) => /^docker (pull|run|stop|rename|start|rm)/.test(line))
    .map((line) => line.replace(/ -.* (?=\S+$)/, ' '));
  // The new one shows that it runs before the old one stops, and works before that one goes.
  expect(steps).toEqual([
    'docker pull ghcr.io/developerz-ai/lol-relay:latest',
    'docker run keep',
    'docker rename lol-relay lol-relay-before',
    'docker stop lol-relay-before',
    // What it wrote last is in the copy, too.
    'docker run keep',
    'docker run ghcr.io/developerz-ai/lol-relay:latest',
    'docker rm lol-relay-before',
    'docker rmi sha256:old',
  ]);
  expect(log.find((line) => line.endsWith(' keep'))).toContain(
    'docker run --rm --network none -v lol-relay:/data --env-file',
  );
  // A quarter of a gigabyte at each update, on a small server.
  expect(log.filter((line) => line.startsWith('env '))).toEqual([
    'env RELAY_HOST=old.example.com',
    'env RELAY_NAME=new name',
  ]);
  expect(boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
  expect(left).toEqual([]);
  // What a member has who leaves is in no copy.
  expect(log).toContain('docker exec lol-relay relay forget');
  expect(isKept).toBe(false);
  expect(out).toContain('kept from before: RELAY_HOST (to clear one: RELAY_HOST= in front of sh)');
});

/** All that is left of an update that did not work: what was there before, as it was. */
const OLD = ['lol-relay', 'lol-relay.down', 'lol-relay.image', 'lol-relay.up'];

test.each([
  ['gets no certificate', 'waits', 'the update did not work: no certificate for x'],
  ['falls over each time', 'falls', 'the update did not work: no certificate for x'],
  ['ends soon after it has its link', 'ends', 'the update did not work: it starts, and soon ends'],
  [
    'has a link and no answer',
    'deaf',
    'the update did not work: it has a link, and does not answer',
  ],
  ['cannot be started', 'stuck', 'the update did not work: the new container does not start'],
])(
  'an update whose relay %s brings the one from before back',
  async (_, NEW, why) => {
    const ran = await run({ env: { NEW, RELAY_NAME: 'new' } }, 'RELAY_NAME=old\n');
    expect(ran.code).toBe(1);
    expect(ran.err).toContain(`relay.sh: ${why}`);
    expect(ran.err).toContain('The relay from before is back, with its settings and its data.');
    // Nobody is told to look after one that is gone.
    expect(ran.err).not.toContain('it goes on trying by itself');
    expect(ran.out).not.toContain(LINK);
    expect([ran.boxes, ran.image, ran.left]).toEqual([OLD, 'sha256:old', []]);
    expect([ran.data, ran.isKept]).toEqual(['old\nlast', false]);
    const from = ran.log.findIndex((line) => line.startsWith('docker rename'));
    const steps = ran.log.slice(from).filter((line) => /^docker (rm|run|rename|start)/.test(line));
    expect(steps.map((line) => line.replace(/ -.* (?=\S+$)/, ' '))).toEqual([
      'docker rename lol-relay lol-relay-before',
      'docker run keep',
      'docker run ghcr.io/developerz-ai/lol-relay:latest',
      'docker rm lol-relay',
      // Before the old one starts: it could not read what the new one made of its data.
      'docker run back',
      'docker start lol-relay-before',
      // Last: until it answers, the next run has to know that this is not done.
      'docker rename lol-relay-before lol-relay',
    ]);
    // Nobody waits three minutes for one that does not stay up; the one from before gets its time.
    const waits = ran.log.filter((line) => line.startsWith('sleep'));
    if (NEW === 'falls') expect(waits).toEqual(['sleep 10']);
    if (NEW === 'ends') expect(waits.length).toBeLessThan(8);
  },
  60_000, // it asks 90 times
);

test('a new relay that does not even run here changes nothing, and the old one never stops', async () => {
  const ran = await run({ env: { KEEP: '125' } }, 'RELAY_NAME=old\n');
  expect(ran.code).toBe(1);
  expect(ran.err).toContain('does not start here, so nothing was changed: what is wrong');
  expect(ran.log.some((line) => /^docker (stop|rename|rm)/.test(line))).toBe(false);
  expect(ran.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
  expect(ran.left).toEqual([]);
  // The disk is full when the data is copied once more: the old one stopped for nothing, and is back.
  const full = await run({ env: { AGAIN: '1' } }, 'RELAY_NAME=old\n');
  expect([full.code, full.boxes, full.image]).toEqual([1, OLD, 'sha256:old']);
  expect(full.err).toContain('the data cannot be copied: what is wrong');
  expect(full.err).toContain('The relay from before is back');
  expect([full.data, full.isKept]).toEqual(['old\nlast', false]);
  // An image from before there was this command: it is updated to all the same, and brought back
  // without what was never kept.
  const older = await run({ env: { KEEP: '2' } }, 'RELAY_NAME=old\n');
  expect([older.code, older.image]).toEqual([0, 'sha256:new\n']);
  const failed = await run({ env: { KEEP: '2', NEW: 'stuck' } }, 'RELAY_NAME=old\n');
  expect([failed.code, failed.image]).toEqual([1, 'sha256:old']);
  expect(failed.log.some((line) => line.endsWith(' back'))).toBe(false);
});

test('an update that is stopped in the middle goes back, and one that was cut off is taken up', async () => {
  // As Ctrl+C, or a connection that breaks, while it waits for the certificate.
  const sleep = '[ -e "$HOME/hit" ] || { echo >"$HOME/hit"; kill -HUP $PPID; }';
  const hit = await run({ programs: { sleep }, env: { NEW: 'waits' } }, 'RELAY_NAME=old\n');
  expect([hit.code, hit.boxes, hit.image, hit.left]).toEqual([1, OLD, 'sha256:old', []]);
  expect(hit.err).toContain('The relay from before is back');

  // A power failure: the old one is aside, and of the new one there is half or nothing.
  const aside = {
    'lol-relay-before': 'RELAY_NAME=old\n',
    'lol-relay-before.image': 'sha256:old',
    'lol-relay-before.down': '',
  };
  const none = { 'lol-relay': null, 'lol-relay.image': null, 'lol-relay.up': null };
  const half = { 'lol-relay.up': null };
  // The data may be the new one's by then, which the old one does not start on.
  for (const [there, data] of [
    [{ ...aside, ...none }, 'old'],
    [{ ...aside, ...half }, 'new'],
  ] as const) {
    const ran = await run({ there, data, copy: 'old' }, 'RELAY_NAME=half\n');
    expect(ran.code).toBe(0);
    expect(ran.out).toContain('an update was cut off: bringing back the relay from before');
    expect(ran.log).toContain('env RELAY_NAME=old');
    expect(ran.log).toContain('docker start lol-relay-before');
    expect(ran.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
    // And when the next one does not work either, it is there again.
    const input = { there, data, copy: 'old', env: { NEW: 'stuck' } };
    const again = await run(input, 'RELAY_NAME=half\n');
    expect([again.code, again.image, again.data]).toEqual([1, 'sha256:old', 'old\nlast']);
    expect(again.boxes).toEqual(OLD);
    expect(again.err).toContain('The relay from before is back');
  }
  // Without the copy it cannot start on them: then nothing is thrown away, and that is said.
  const lost = await run({ there: { ...aside, ...half }, data: 'new' }, 'RELAY_NAME=half\n');
  expect([lost.code, lost.image, lost.data]).toEqual([1, 'sha256:old', 'new']);
  expect(lost.err).toContain('the relay from before does not start again');
  expect(lost.err).toContain('Or run this once more');
  // The new one works: then the other one goes, with nothing else.
  const works = await run({ there: aside, copy: 'old' }, 'RELAY_NAME=new\n');
  expect(works.log).toContain('env RELAY_NAME=new');
  expect(works.log.some((line) => line.startsWith('docker start'))).toBe(false);
  expect(works.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
});

test('one from before that cannot be asked for its health is back when it has its link', async () => {
  const env = { NEW: 'falls', OLD: 'mute' };
  const ran = await run({ env }, 'RELAY_NAME=old\n');
  expect(ran.log).toContain('docker exec lol-relay-before relay health');
  expect([ran.code, ran.boxes, ran.image]).toEqual([1, OLD, 'sha256:old']);
  expect(ran.err).toContain('The relay from before is back');
  // Taken up after a power failure it is as good.
  const aside = {
    ...{ 'lol-relay': null, 'lol-relay.image': null, 'lol-relay.up': null },
    ...{ 'lol-relay-before': 'RELAY_NAME=old\n', 'lol-relay-before.image': 'sha256:old' },
  };
  const taken = await run({ there: aside, copy: 'old', env: { OLD: 'mute' } }, 'A=b\n');
  expect([taken.code, taken.image]).toEqual([0, 'sha256:new\n']);
}, 60_000);

test('one from before that does not get its name back is not told as back, and the next run finds it', async () => {
  const refuses = (word: string) =>
    `[ "$*" != 'rename lol-relay-before lol-relay' ] || { echo '${word}' >&2; exit 1; }${DOCKER}`;
  const programs = { docker: refuses('no such name') };
  const ran = await run({ programs, env: { NEW: 'falls' } }, 'RELAY_NAME=old\n');
  expect(ran.code).toBe(1);
  expect(ran.err).toContain('no such name');
  expect(ran.err).not.toContain('is back');
  expect(ran.err).toContain('is still lol-relay-before');
  expect(ran.err).toContain('Run this once more');
  expect(ran.boxes.filter((name) => !name.endsWith('.down'))).toEqual(
    ['', '.image', '.up'].map((part) => `lol-relay-before${part}`),
  );
  expect([ran.data, ran.isKept]).toEqual(['old\nlast', false]);
  // The next run says so too, and changes nothing.
  const there = {
    ...{ 'lol-relay': null, 'lol-relay.image': null, 'lol-relay.up': null },
    ...{ 'lol-relay-before': 'A=b\n', 'lol-relay-before.image': 'sha256:old' },
  };
  const again = await run({ programs, there }, 'A=b\n');
  expect(again.code).toBe(1);
  expect(again.err).toContain('is still lol-relay-before');
  expect(again.err).not.toContain('does not start again');
  expect(again.boxes).toContain('lol-relay-before.up');
}, 60_000);

test('stopped while the first copy is made, it leaves none behind: there are keys in it', async () => {
  const docker = `case "$*" in *' keep') kill -HUP "$(cat "$HOME/pid")" ;; esac${DOCKER}`;
  const ran = await run({ programs: { docker } }, 'RELAY_NAME=old\n');
  expect([ran.code, ran.isKept, ran.data]).toEqual([1, false, 'old']);
  expect(ran.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
  expect(ran.log.some((line) => /^docker (stop|rename)/.test(line))).toBe(false);
});

test('wherever the power goes, the next run finds the relay from before, and its data', async () => {
  const env = { NEW: 'falls' };
  const whole = await run({ env }, 'RELAY_NAME=old\n');
  const calls = whole.log.filter((line) => line.startsWith('docker ')).length;
  expect(calls).toBeGreaterThan(20);
  const cuts = Array.from({ length: calls }, (_, at) => at + 1);
  const ends: unknown[] = [];
  for (let at = 0; at < cuts.length; at += 8) {
    const some = cuts.slice(at, at + 8).map(async (cutAt) => {
      const ran = await run({ env, cutAt }, 'RELAY_NAME=old\n');
      const isWhole = /^old(\nlast)*$/.test(ran.data);
      return { cutAt, image: ran.image, boxes: ran.boxes, isWhole, isKept: ran.isKept };
    });
    ends.push(...(await Promise.all(some)));
  }
  expect(ends).toEqual(
    cuts.map((cutAt) => ({
      ...{ cutAt, image: 'sha256:old', boxes: OLD },
      ...{ isWhole: true, isKept: false },
    })),
  );
}, 120_000);

test('who joined and who left while it stopped is so after a way back, on a real database', async () => {
  const data = mkdtempSync(join(tmpdir(), 'relay-update-'));
  try {
    const [database, secret] = [join(data, 'relay.db'), 'a secret that is long enough for this'];
    const me = { uid: 'gh:1', login: 'ann', name: 'Ann', avatar: null };
    const key = { publicKey: 'p', fingerprint: 'f', source: 'made', privateKey: 's' } as const;
    const before = Store.open(database, secret);
    before.join(me, key, 1);
    before.close();
    const bun = `RELAY_DATA='${data}' RELAY_SECRET='${secret}' '${process.execPath}'`;
    const last = `import { Store } from '${join(import.meta.dir, 'src/store/store.ts')}';
      const store = Store.open('${database}', '${secret}');
      store.leave('gh:1');
      store.join({ ...${JSON.stringify(me)}, uid: 'gh:2', login: 'bob' }, ${JSON.stringify(key)}, 2);
      store.close();`;
    // What the old one does as it stops, what the new one makes of the data, and the relay's own words.
    const docker = `case "$*" in
      stop*) ${bun} -e "${last.replaceAll('"', '\\"')}" ;;
      *' keep' | *' back') ${bun} '${join(import.meta.dir, 'main.ts')}' "$(for w; do :; done; echo "$w")" >&2 ;;
      *--name*) ${bun} -e "new (require('bun:sqlite').Database)('${database}').run('PRAGMA user_version = 99')" ;;
    esac${DOCKER}`;
    const ran = await run({ programs: { docker }, env: { NEW: 'falls' } }, 'RELAY_NAME=old\n');
    expect(ran.err).toContain('The relay from before is back');
    using rows = new Database(database, { readonly: true });
    expect(rows.query('PRAGMA user_version').get()).not.toEqual({ user_version: 99 });
    const after = Store.open(database, secret);
    expect(after.members().map(({ uid }) => uid)).toEqual(['gh:2']);
    after.close();
  } finally {
    rmSync(data, { recursive: true });
  }
}, 60_000);

test('a relay that did not work before is replaced, and the new one goes on trying', async () => {
  const there = { 'lol-relay.up': null };
  const ran = await run({ there, env: { NEW: 'waits' } }, 'RELAY_NAME=old\n');
  expect(ran.code).toBe(1);
  expect(ran.err).toContain('relay.sh: no certificate for x');
  expect(ran.err).toContain('it goes on trying by itself');
  expect([ran.image, ran.left]).toEqual(['sha256:new\n', []]);
  expect(ran.log).toContain('env RELAY_NAME=old');
}, 60_000);

test('one from before that does not come back either is not called back', async () => {
  const start = DOCKER.replace('start)', 'start) exit 0;');
  const ran = await run({ programs: { docker: start }, env: { NEW: 'stuck' } }, 'A=b\n');
  expect(ran.code).toBe(1);
  expect(ran.err).toContain(
    'The relay from before does not answer yet. Why: docker logs lol-relay',
  );
  expect(ran.err).not.toContain('is back');
}, 60_000);

test('an image that still has a tag is a way back, and stays', async () => {
  // `docker rmi` by the id takes the only tag along, and with it the image.
  const tagged = DOCKER.replace('image) echo 0', 'image) echo 1');
  const { code, log } = await run({ programs: { docker: tagged } }, 'RELAY_NAME=ours\n');
  expect(code).toBe(0);
  expect(log).toContain('docker image inspect --format {{len .RepoTags}} sha256:old');
  expect(log.some((line) => line.startsWith('docker rmi'))).toBe(false);
});
