// ci: does the previous release's own `lol update` take this one? The real old binary runs its
// real update against a fake GitHub on this machine (api.github.com behind a CONNECT proxy, with a
// throwaway CA), once per candidate set of release files, and the sets it accepts are printed.
// No copy of its code: whatever that release's updater does, signature check, gunzip, smoke
// test, replace, is what is tested. lol 0.1.0 refused a .gz whose last byte had no spare bit.

import {
  chmodSync,
  copyFileSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  rmSync,
} from 'node:fs';
import { connect, createServer, type Server } from 'node:net';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';

export const HELP = `Usage: bun scripts/old-update.ts --old <lol> --tag <vX.Y.Z> <candidate dir>...

Runs <lol> (the previous release's binary) as \`lol update\` against a fake GitHub that serves
<tag> with the files of one candidate dir (SHA256SUMS, SHA256SUMS.sig, lol-linux-*.gz), then
\`lol -v\` and \`lol update\` again: it must say <tag>'s version, then "is up to date".
Prints each accepted dir on stdout, in the order given; why each other one failed goes to stderr.

Exit codes: 0 at least one dir passed · 1 none did · 64 bad usage`;

export const HOST = 'api.github.com';
const API = `/repos/developerz-ai/lol`;

/** The release object lol reads (tag_name, body, draft, prerelease, assets[name, browser_download_url]). */
export function releaseJson(tag: string, files: readonly string[]) {
  return {
    tag_name: tag,
    body: `lol ${tag.replace(/^v/, '')}`,
    draft: false,
    prerelease: tag.includes('-'),
    assets: files.map((name) => ({ name, browser_download_url: `https://${HOST}/dl/${name}` })),
  };
}

/** A CA and a leaf for api.github.com, made by openssl, in `dir`. */
async function certificates(dir: string): Promise<void> {
  const ssl = async (argv: string[]): Promise<void> => {
    const r = await run(['openssl', ...argv], { cwd: dir });
    if (r.code !== 0) throw new Error(`openssl ${argv[0]}: ${r.stderr.trim()}`);
  };
  const ec = ['-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes'];
  await ssl([
    'req',
    '-x509',
    ...ec,
    '-keyout',
    'ca.key',
    '-out',
    'ca.pem',
    '-days',
    '1',
    '-subj',
    '/CN=lol old-update CA',
    '-addext',
    'basicConstraints=critical,CA:TRUE',
    '-addext',
    'keyUsage=critical,keyCertSign',
  ]);
  await ssl(['req', ...ec, '-keyout', 'leaf.key', '-out', 'leaf.csr', '-subj', `/CN=${HOST}`]);
  await Bun.write(
    join(dir, 'leaf.ext'),
    `subjectAltName=DNS:${HOST}\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n`,
  );
  await ssl([
    'x509',
    '-req',
    '-in',
    'leaf.csr',
    '-CA',
    'ca.pem',
    '-CAkey',
    'ca.key',
    '-CAcreateserial',
    '-out',
    'leaf.pem',
    '-days',
    '1',
    '-extfile',
    'leaf.ext',
  ]);
}

export interface FakeGithub {
  /** For HTTPS_PROXY. */
  readonly proxy: string;
  /** For SSL_CERT_FILE. */
  readonly ca: string;
  /** Serve `tag` with the files of `dir` from now on. */
  serve(tag: string, dir: string): void;
  /** CONNECT targets refused so far. */
  readonly refused: string[];
  stop(): void;
}

export async function fakeGithub(scratch: string): Promise<FakeGithub> {
  await certificates(scratch);
  let tag = '';
  let dir = '';
  const https = Bun.serve({
    hostname: '127.0.0.1',
    port: 0,
    tls: { cert: Bun.file(join(scratch, 'leaf.pem')), key: Bun.file(join(scratch, 'leaf.key')) },
    fetch(request) {
      const url = new URL(request.url);
      const files = readdirSync(dir);
      if (url.pathname === `${API}/releases/latest`) return Response.json(releaseJson(tag, files));
      if (url.pathname === `${API}/releases`) return Response.json([releaseJson(tag, files)]);
      const name = url.pathname.startsWith('/dl/') ? basename(url.pathname) : '';
      if (name !== '' && files.includes(name)) return new Response(Bun.file(join(dir, name)));
      return new Response('not found', { status: 404 });
    },
  });
  const httpsPort = https.port;
  if (httpsPort === undefined) throw new Error('the fake GitHub has no TCP port');
  const refused: string[] = [];
  // Only CONNECT api.github.com:443 is let through, to the TLS server above.
  const proxy: Server = createServer((client) => {
    client.once('data', (head) => {
      const target = /^CONNECT (\S+) HTTP\/1\.[01]\r\n/.exec(head.toString('latin1'))?.[1] ?? '?';
      if (target !== `${HOST}:443`) {
        refused.push(target);
        client.end('HTTP/1.1 403 Forbidden\r\n\r\n');
        return;
      }
      const upstream = connect(httpsPort, '127.0.0.1', () => {
        client.write('HTTP/1.1 200 Connection established\r\n\r\n');
        client.pipe(upstream).pipe(client);
      });
      upstream.on('error', () => client.destroy());
      client.on('error', () => upstream.destroy());
    });
  });
  await new Promise<void>((resolve) => proxy.listen(0, '127.0.0.1', resolve));
  const address = proxy.address();
  const port = typeof address === 'object' && address !== null ? address.port : 0;
  return {
    proxy: `http://127.0.0.1:${port}`,
    ca: join(scratch, 'ca.pem'),
    serve(t, d) {
      tag = t;
      dir = d;
    },
    refused,
    stop() {
      proxy.close();
      void https.stop(true);
    },
  };
}

/** Runs the old binary's update against `github`, now serving `tag` from `dir`; why it failed, or ''. */
export async function tryUpdate(
  old: string,
  tag: string,
  dir: string,
  github: FakeGithub,
  scratch: string,
): Promise<string> {
  github.serve(tag, dir);
  const home = mkdtempSync(join(scratch, 'home-'));
  const lol = join(home, 'bin', 'lol');
  mkdirSync(join(home, 'bin'));
  copyFileSync(old, lol);
  chmodSync(lol, 0o755);
  // Only what the update needs: no token, no proxy or CA of the runner, no passive check.
  const clean: Record<string, string | undefined> = Object.fromEntries(
    Object.keys(process.env).map((k) => [k, undefined]),
  );
  const env = {
    ...clean,
    HOME: home,
    PATH: '/usr/bin:/bin',
    HTTPS_PROXY: github.proxy,
    SSL_CERT_FILE: github.ca,
    LOL_NO_UPDATE_CHECK: '1',
  };
  const pre = tag.includes('-') ? ['--pre'] : [];
  const lolRun = (argv: string[]) => run([lol, ...argv], { env, cwd: home, timeoutMs: 120_000 });
  const say = (r: { code: number; stdout: string; stderr: string }) =>
    `exit ${r.code}: ${`${r.stdout}${r.stderr}`.trim().replaceAll('\n', ' | ')}`;
  const first = await lolRun(['update', ...pre]);
  if (first.code !== 0) return `lol update: ${say(first)}`;
  if (first.stdout.includes('is up to date')) return `lol update did nothing: ${say(first)}`;
  const version = await lolRun(['-v']);
  const want = `lol ${tag.replace(/^v/, '')}`;
  if (version.stdout.trim() !== want)
    return `after the update, lol -v: ${say(version)}, not "${want}"`;
  const again = await lolRun(['update', ...pre]);
  if (again.code !== 0 || !again.stdout.includes('is up to date'))
    return `second lol update: ${say(again)}`;
  return '';
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    onlyFlags(args, ['old', 'tag']);
    const old = flagString(args, 'old');
    const tag = flagString(args, 'tag');
    if (old === undefined || tag === undefined || args.positional.length === 0) throw usage(HELP);
    for (const dir of args.positional) {
      if (!existsSync(join(dir, 'SHA256SUMS'))) throw usage(`${dir}: no SHA256SUMS there`);
    }
    const scratch = mkdtempSync(join(tmpdir(), 'lol-old-update-'));
    const github = await fakeGithub(scratch);
    let passed = 0;
    try {
      const from = (await run([old, '-v'])).stdout.trim();
      for (const dir of args.positional) {
        const why = await tryUpdate(old, tag, dir, github, scratch);
        if (why === '') {
          passed += 1;
          process.stdout.write(`${dir}\n`);
          process.stderr.write(`old-update: ${from} → ${tag} with ${dir}: ok\n`);
        } else process.stderr.write(`old-update: ${from} → ${tag} with ${dir}: ${why}\n`);
      }
      if (github.refused.length > 0)
        process.stderr.write(`old-update: refused CONNECT to ${github.refused.join(', ')}\n`);
    } finally {
      github.stop();
      rmSync(scratch, { recursive: true, force: true });
    }
    return passed > 0 ? EXIT.ok : EXIT.red;
  });
}
