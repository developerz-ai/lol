// relay.sh with a docker, a ufw and a curl that only note what they are asked.
import { expect, test } from 'bun:test';
import { chmodSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const SCRIPT = join(import.meta.dir, 'relay.sh');
const LINK = 'https://lol.example.com/deck#/join/203-0-113-7.sslip.io~pw~1';

interface Machine {
  /** Body of a stub, by program; `null`: the program is not there. */
  readonly programs?: Readonly<Record<string, string | null>>;
  readonly env?: Readonly<Record<string, string>>;
  readonly args?: readonly string[];
  /** Of the containers, beside those of a relay that runs; `null`: not there. */
  readonly there?: Readonly<Record<string, string | null>>;
  /** Whose the data is, and its copy; `null`: there is none. */
  readonly data?: string;
  readonly copy?: string | null;
}

/**
 * Containers as files: `name` holds the settings, `name.image` its image, and `name.up` is there while
 * it runs. A relay of a new image does what `NEW` says: works, never gets a link (`waits`), falls over
 * at once or as soon as it has its link (`falls`, `ends`), or cannot even be started (`stuck`); and
 * `KEEP` is how its look at the data ends. It makes `data` its own, and the old one then starts only on
 * what `copy` has.
 */
const DOCKER = `
cd "$HOME/boxes"
for last; do :; done
case "$1" in
  exec)
    [ -e "$2.up" ] || { echo 'Error response from daemon: it is not running' >&2; exit 1; }
    [ "$last" != forget ] || { mv ../copy ../gone; exit 0; }
    case "\${NEW:-works} $(cat "$2.image")" in works* | ends* | *old) echo '${LINK}' ;; *) echo 'no certificate for x' >&2; exit 1 ;; esac ;;
  inspect)
    [ -e "$last" ] || exit 1
    case "$3" in *.Image*) cat "$last.image" ;; *RestartCount*)
      case "$NEW $(cat "$last.image")" in falls*new) echo 5 ;; ends*new) echo >>../ends; grep -c '' ../ends ;; *) echo 0 ;; esac ;; *) cat "$last" ;; esac ;;
  image) echo 0 ;;
  stop) mv "$2.up" "$2.down" ;;
  start) ! grep -q old "$2.image" || grep -q old ../data || exit 0; echo >"$2.up" ;;
  rename) for part in '' .image .down; do mv "$2$part" "$3$part"; done ;;
  rm) shift 2; for one; do [ -e "$one" ] && for part in '' .image .up .down; do mv "$one$part" ../gone; done; done 2>/dev/null; : ;;
  run)
    [ "$last" != back ] || { mv ../copy ../data; exit; }
    [ "$last" != keep ] || { [ -n "$KEEP" ] || cat ../data >../copy; echo 'what is wrong'; exit "\${KEEP:-0}"; }
    while [ $# -gt 1 ]; do
      case "$1" in --name) name=$2 ;; --env-file) sed 's/^/env /' "$2" >>"$HOME/log"; env=$(cat "$2") ;; esac
      shift
    done
    echo "$env" >"$name"; echo sha256:new >"$name.image"
    [ "$NEW" != stuck ] || { echo 'docker: port is already allocated' >&2; exit 125; }
    echo >"$name.up"; echo new >../data ;;
esac`;

/** `old`: the settings of the relay that is there. */
const run = async (
  { programs = {}, env = {}, args = [], there = {}, data = 'old', copy = null }: Machine = {},
  old?: string,
) => {
  const home = mkdtempSync(join(tmpdir(), 'relay-sh-'));
  const boxes = join(home, 'boxes');
  try {
    const bin = join(home, 'bin');
    mkdirSync(join(home, 'tmp'));
    mkdirSync(bin);
    mkdirSync(boxes);
    writeFileSync(join(home, 'data'), `${data}\n`);
    if (copy !== null) writeFileSync(join(home, 'copy'), `${copy}\n`);
    if (old !== undefined) {
      const files = { 'lol-relay': old, 'lol-relay.image': 'sha256:old', 'lol-relay.up': '' };
      for (const [name, text] of Object.entries({ ...files, ...there }))
        if (text !== null) writeFileSync(join(boxes, name), text);
    }
    // Nothing of this machine's own but the plain tools the script is written for.
    for (const tool of ['sh', 'sed', 'grep', 'head', 'tr', 'mktemp', 'mv', 'chmod']) {
      const path = Bun.which(tool);
      if (path !== null) writeFileSync(join(bin, tool), `#!/bin/sh\nexec ${path} "$@"\n`);
    }
    const stubs: Record<string, string | null> = {
      id: 'echo 0',
      uname: 'echo Linux',
      sleep: ':',
      curl: ':',
      ss: ':',
      // This machine's own IPv6 is none of a test's business.
      cat: `[ "$*" = /proc/net/if_inet6 ] && exit 1; exec ${Bun.which('cat')} "$@"`,
      // Nothing is deleted for real: what the script drops is only moved out of its way.
      rm: 'mv "$2" "$HOME/gone"',
      docker: DOCKER,
      ...programs,
    };
    for (const [name, body] of Object.entries(stubs)) {
      if (body === null) continue;
      const note = `[ $# -eq 0 ] || echo "${name} $*" >>"$HOME/log"`;
      writeFileSync(join(bin, name), `#!/bin/sh\n${note}\n${body}\n`);
    }
    for (const name of readdirSync(bin)) chmodSync(join(bin, name), 0o755);
    writeFileSync(join(home, 'log'), '');
    const child = Bun.spawn(['/bin/sh', SCRIPT, ...args], {
      env: { PATH: bin, HOME: home, TMPDIR: join(home, 'tmp'), ...env },
      stdin: 'ignore',
      stdout: 'pipe',
      stderr: 'pipe',
    });
    const [out, err, code] = await Promise.all([
      new Response(child.stdout).text(),
      new Response(child.stderr).text(),
      child.exited,
    ]);
    const log = (await Bun.file(join(home, 'log')).text()).trim().split('\n');
    return {
      ...{ out, err, code, log },
      left: readdirSync(join(home, 'tmp')),
      data: (await Bun.file(join(home, 'data')).text()).trim(),
      isKept: await Bun.file(join(home, 'copy')).exists(),
      /** What is there now, but for what is put away. */
      boxes: readdirSync(boxes).toSorted(),
      image: await Bun.file(join(boxes, 'lol-relay.image'))
        .text()
        .catch(() => ''),
    };
  } finally {
    rmSync(home, { recursive: true });
  }
};

test('a port that is taken stops it before anything is changed, and says by whom', async () => {
  const nginx = `echo 'LISTEN 0 511 0.0.0.0:80 0.0.0.0:* users:(("nginx",pid=1,fd=6))'`;
  const { code, err, log, out } = await run({ programs: { ss: nginx } });
  expect(code).toBe(1);
  expect(err).toContain('port 80 is taken by nginx');
  expect(out).not.toContain('join');
  expect(log.some((line) => /^docker (pull|run)/.test(line))).toBe(false);
  // Nor is Docker put there for nothing.
  const bare = await run({ programs: { ss: nginx, docker: null } });
  expect(bare.err).toContain('port 80 is taken by nginx');
  expect(bare.log.some((line) => line.startsWith('curl'))).toBe(false);

  const container = `[ "$1" = ps ] && echo proxy; :`;
  const taken = await run({ programs: { docker: container } });
  expect(taken.err).toContain('port 80 is taken by the container proxy');
  const unnamed = `echo 'LISTEN 0 511 0.0.0.0:80 0.0.0.0:*'`;
  expect((await run({ programs: { ss: unnamed } })).err).toContain('taken by another program');
});

test('installs, waits for https and prints the join link', async () => {
  const { code, out, err, log, left } = await run({
    env: { RELAY_HOST: 'relay.example.com', RELAY_PASSWORD: 'a b$c' },
  });
  expect(err).toBe('');
  expect(code).toBe(0);
  expect(out).toContain('Your relay runs at https://203-0-113-7.sslip.io\n');
  expect(out).toContain(`\n  ${LINK}\n`);
  const started = log.find((line) => line.startsWith('docker run')) ?? '';
  expect(started).toContain('--name lol-relay --restart unless-stopped');
  // Written out: a Docker that publishes on 127.0.0.1 unless told otherwise is told otherwise.
  expect(started).toContain(
    '-p 0.0.0.0:80:80 -p 0.0.0.0:443:443 -p 0.0.0.0:443:443/udp -v lol-relay:/data',
  );
  expect(started).toEndWith('ghcr.io/developerz-ai/lol-relay:latest');
  // It holds keys: whoever gets into it finds nothing to write to, and no right to become root.
  expect(started).toContain('--read-only --tmpfs /tmp --cap-drop ALL');
  expect(started).toContain('--security-opt no-new-privileges');
  expect(log.some((line) => line.startsWith('docker rmi'))).toBe(false);
  expect(started).not.toContain('a b$c'); // seen by everybody in the list of processes
  expect(log).toContain('env RELAY_HOST=relay.example.com');
  expect(log).toContain('env RELAY_PASSWORD=a b$c');
  expect(log).toContain('curl -fsS -m 10 https://203-0-113-7.sslip.io/healthz');
  expect(left).toEqual([]);
});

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
    'docker stop lol-relay',
    'docker rename lol-relay lol-relay-before',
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
    expect([ran.data, ran.isKept]).toEqual(['old', false]);
    const from = ran.log.findIndex((line) => line.startsWith('docker rename'));
    const steps = ran.log.slice(from).filter((line) => /^docker (rm|run|rename|start)/.test(line));
    expect(steps.map((line) => line.replace(/ -.* (?=\S+$)/, ' '))).toEqual([
      'docker rename lol-relay lol-relay-before',
      'docker run ghcr.io/developerz-ai/lol-relay:latest',
      'docker rm lol-relay',
      // Before the old one starts: it could not read what the new one made of its data.
      'docker run back',
      'docker rename lol-relay-before lol-relay',
      'docker start lol-relay',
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
    expect(ran.log).toContain('docker start lol-relay');
    expect(ran.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
    // And when the next one does not work either, it is there again.
    const input = { there, data, copy: 'old', env: { NEW: 'stuck' } };
    const again = await run(input, 'RELAY_NAME=half\n');
    expect([again.code, again.image, again.data]).toEqual([1, 'sha256:old', 'old']);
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
  expect(works.log).not.toContain('docker start lol-relay');
  expect(works.boxes).toEqual(['lol-relay', 'lol-relay.image', 'lol-relay.up']);
});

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

test('without Docker it is installed, and started when it does not run', async () => {
  const curl = `case "$*" in *get.docker.com*) cat >"$4" <<'S'
printf '%s\n' '#!/bin/sh' 'echo "docker $*" >>"$HOME/log"' '[ "$1" != info ] || [ -e "$HOME/up" ] || exit 1' '[ "$1" != exec ] || echo "${LINK}"' >"$HOME/bin/docker"
chmod 755 "$HOME/bin/docker"
S
;; esac`;
  const systemctl = 'cat </dev/null >"$HOME/up"';
  const { code, err, log } = await run({ programs: { docker: null, curl, systemctl } });
  expect(err).toBe('');
  expect(code).toBe(0);
  expect(log).toContain('systemctl start docker');
  const broken = await run({ programs: { docker: null, curl: 'exit 22' } });
  expect(broken.err).toContain('get.docker.com does not answer');
});

/** A ufw with these rules in it. */
const ufw = (state: string, ...added: string[]) =>
  `case "$1" in status) echo 'Status: ${state}' ;; show) printf '%s\n' ${added.map((rule) => `"${rule}"`).join(' ')} ;; esac`;

test('ufw is opened only where it is on, and what is open already is left alone', async () => {
  const rules = async (programs: Record<string, string>, args: readonly string[] = []) => {
    const { log, out } = await run({ programs, args });
    return { did: log.filter((line) => /^ufw (allow|delete)/.test(line)), out };
  };
  const mine = (rule: string) => `ufw allow ${rule} comment lol-relay`;
  const fresh = await rules({ ufw: ufw('active', 'ufw allow 22/tcp', 'ufw allow 8080/tcp') });
  expect(fresh.did).toEqual(['80/tcp', '443/tcp', '443/udp'].map(mine));
  expect(fresh.out).toContain('opened in ufw: 80/tcp 443/tcp 443/udp');
  const web = ufw('active', 'ufw allow 80/tcp', "ufw allow 443/tcp comment 'the shop'");
  expect((await rules({ ufw: web })).did).toEqual([mine('443/udp')]);
  expect((await rules({ ufw: ufw('inactive') })).did).toEqual([]);

  // Uninstalled, it closes its own, and nobody else's.
  const both = ufw('active', 'ufw allow 80/tcp', "ufw allow 443/tcp comment 'lol-relay'");
  const gone = await rules({ ufw: both }, ['--uninstall']);
  expect(gone.did).toEqual(['ufw delete allow 443/tcp']);
  expect(gone.out).toContain('closed in ufw: 443/tcp');
});

test('IPv6 is published where the machine has it', async () => {
  const cat = `[ "$*" = /proc/net/if_inet6 ] && echo 'fe80 eth0' || exec ${Bun.which('cat')} "$@"`;
  const { log } = await run({ programs: { cat } });
  const started = log.find((line) => line.startsWith('docker run')) ?? '';
  expect(started).toContain('-p [::]:80:80 -p [::]:443:443 -p [::]:443:443/udp');
});

test('without a certificate there is no link, but the reason and the log', async () => {
  const { code, out, err, log } = await run({ env: { NEW: 'waits' } });
  expect(code).toBe(1);
  expect(out).not.toContain('/join/');
  expect(err).toContain('relay.sh: no certificate for x');
  expect(err).toContain('fix: it goes on trying by itself');
  expect(log).toContain('docker logs --tail 20 lol-relay');
  const silent = DOCKER.replace('exec)', 'exec) exit 1 ;;\n  never)');
  const dead = await run({ programs: { docker: silent } });
  expect(dead.err).toContain('the relay does not start');
}, 120_000); // it asks 90 times, twice: a process each

test('a relay that does not answer at its public address is told before the link', async () => {
  const { code, out } = await run({ programs: { curl: 'exit 7' } });
  expect(code).toBe(0);
  const [careful, link] = [out.indexOf('does not answer from this machine'), out.indexOf(LINK)];
  expect(careful).toBeGreaterThan(-1);
  expect(link).toBeGreaterThan(careful);
});

test('with a test authority nobody trusts, the check does not ask for trust', async () => {
  const { log } = await run({ env: { RELAY_ACME_CA: 'https://acme.example.com/dir' } });
  expect(log).toContain('env RELAY_ACME_CA=https://acme.example.com/dir');
  expect(log).toContain('curl -fsS -k -m 10 https://203-0-113-7.sslip.io/healthz');
});

test('a user who is not root goes through sudo, and only where it is needed', async () => {
  const docker = `[ "$(id)" = 0 ] || [ -n "\${SUDO:-}" ] || exit 1${DOCKER}`;
  const sudo = 'SUDO=1 exec "$@"';
  const { code, log } = await run({ programs: { id: 'echo 1000', docker, sudo } });
  expect(code).toBe(0);
  expect(log).toContain('sudo docker info');
  const group = await run({ programs: { id: 'echo 1000', sudo } });
  expect(group.log.some((line) => line.startsWith('sudo docker'))).toBe(false);
  const none = await run({ programs: { id: 'echo 1000', docker: 'exit 1' } });
  expect(none.err).toContain('this needs root');
});

test('uninstall takes the container and leaves the data; nothing else is an option', async () => {
  const { code, out, log } = await run({ args: ['--uninstall'] });
  expect(code).toBe(0);
  expect(out).toContain('docker volume rm lol-relay');
  expect(log).toEqual(['docker info', 'docker rm -f lol-relay lol-relay-before']);
  expect((await run({ args: ['--purge'] })).err).toContain('unknown option --purge');
  expect((await run({ programs: { uname: 'echo Darwin' } })).err).toContain('runs on Linux');
});
