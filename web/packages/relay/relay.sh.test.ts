// relay.sh on a machine that only notes what it is asked: what it installs, says and takes away.
import { expect, test } from 'bun:test';
import { DOCKER, LINK, run } from './src/testing/machine';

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
  // Its own is no other one, nor is the one from before that a cut off update has left running.
  for (const own of ['lol-relay', 'lol-relay-before']) {
    const docker = DOCKER.replace('exec)', `ps) echo ${own} ;;\n  exec)`);
    expect((await run({ programs: { docker } })).code).toBe(0);
  }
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
