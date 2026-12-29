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
}

const DOCKER = `
case "$1" in
  exec) echo '${LINK}' ;;
  inspect)
    [ -e "$HOME/old" ] || exit 1
    case "$3" in *.Image*) [ -e "$HOME/ran" ] && echo sha256:new || echo sha256:old ;; *) cat "$HOME/old" ;; esac ;;
  image) echo 0 ;;
  run) echo >"$HOME/ran"; for a; do [ "$last" = --env-file ] && sed 's/^/env /' "$a" >>"$HOME/log"; last=$a; done ;;
esac`;

const run = async ({ programs = {}, env = {}, args = [] }: Machine = {}, old?: string) => {
  const home = mkdtempSync(join(tmpdir(), 'relay-sh-'));
  try {
    const bin = join(home, 'bin');
    mkdirSync(join(home, 'tmp'));
    mkdirSync(bin);
    if (old !== undefined) writeFileSync(join(home, 'old'), old);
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
    return { out, err, code, log, left: readdirSync(join(home, 'tmp')) };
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
  const { code, log, out } = await run(
    { programs: { docker: own }, env: { RELAY_NAME: 'new name', RELAY_ACME_CA: '' } },
    old,
  );
  expect(code).toBe(0);
  const steps = log.filter((line) => /^docker (pull|rm|run)/.test(line)).map((l) => l.slice(0, 11));
  expect(steps).toEqual(['docker pull', 'docker rm -', 'docker run ', 'docker rmi ']);
  // A quarter of a gigabyte at each update, on a small server.
  expect(log).toContain('docker rmi sha256:old');
  expect(log.filter((line) => line.startsWith('env '))).toEqual([
    'env RELAY_HOST=old.example.com',
    'env RELAY_NAME=new name',
  ]);
  expect(out).toContain('kept from before: RELAY_HOST (to clear one: RELAY_HOST= in front of sh)');
});

test('an image that still has a tag is a way back, and stays', async () => {
  // `docker rmi` by the id takes the only tag along, and with it the image.
  const tagged = DOCKER.replace('echo 0', 'echo 1');
  const { code, log } = await run({ programs: { docker: tagged } }, 'RELAY_NAME=ours\n');
  expect(code).toBe(0);
  expect(log).toContain('docker image inspect --format {{len .RepoTags}} sha256:old');
  expect(log.some((line) => line.startsWith('docker rmi'))).toBe(false);
});

test('without Docker it is installed, and started when it does not run', async () => {
  const curl = `case "$*" in *get.docker.com*) cat >"$4" <<'S'
printf '%s\\n' '#!/bin/sh' 'echo "docker $*" >>"$HOME/log"' '[ "$1" != info ] || [ -e "$HOME/up" ] || exit 1' '[ "$1" != exec ] || echo "${LINK}"' >"$HOME/bin/docker"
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
  `case "$1" in status) echo 'Status: ${state}' ;; show) printf '%s\\n' ${added.map((rule) => `"${rule}"`).join(' ')} ;; esac`;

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
  const docker = `[ "$1" = exec ] && echo 'no certificate for x: open the ports' >&2 && exit 1; :`;
  const { code, out, err, log } = await run({ programs: { docker } });
  expect(code).toBe(1);
  expect(out).not.toContain('/join/');
  expect(err).toContain('relay.sh: no certificate for x: open the ports');
  expect(err).toContain('fix: it goes on trying by itself');
  expect(log).toContain('docker logs --tail 20 lol-relay');
  const dead = await run({ programs: { docker: '[ "$1" != exec ]' } });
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
  expect(log).toEqual(['docker info', 'docker rm -f lol-relay']);
  expect((await run({ args: ['--purge'] })).err).toContain('unknown option --purge');
  expect((await run({ programs: { uname: 'echo Darwin' } })).err).toContain('runs on Linux');
});
