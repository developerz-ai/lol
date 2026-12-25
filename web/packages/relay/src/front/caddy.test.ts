import { expect, test } from 'bun:test';
import { caddyfile, readSaid } from './caddy';

const site = { host: 'relay.example.com', port: 8080, storage: '/data/caddy', acme: null };

test('what Caddy says about a refused certificate becomes what to do', () => {
  const said = (error: string) =>
    readSaid('a.sslip.io', JSON.stringify({ level: 'error', msg: 'will retry', error }));
  const acme = (type: string) => said(`HTTP 429 urn:ietf:params:acme:error:${type} - x`).refusal;
  expect(acme('rateLimited')).toEqual({
    why: 'no certificate for a.sslip.io: too many were given for this name or its domain',
    machine: false,
  });
  expect(acme('connection')).toMatchObject({ machine: true });
  expect(acme('connection')?.why).toContain('Open ports 80 and 443');
  expect(acme('dns')?.why).toContain('leads nowhere');
  expect(acme('unauthorized')?.why).toContain('another machine or program answers');
  const closed = 'urn:ietf:params:acme:error:unauthorized - Failed to connect to 203.0.113.7:443';
  expect(said(closed).refusal).toMatchObject({ machine: true });
  expect(said('the CA is on holiday').refusal?.why).toContain('the CA is on holiday');
});

test('only what is worth a line reaches the log', () => {
  const read = (text: string) => readSaid('a', text);
  const obtained = { level: 'info', msg: 'certificate obtained successfully' };
  expect(read(JSON.stringify(obtained))).toEqual({ line: null, refusal: null });
  expect(read(JSON.stringify({ level: 'error', msg: 'bad', error: 'x' }))).toEqual({
    line: 'caddy: bad x',
    refusal: null,
  });
  expect(read(JSON.stringify({ level: 'info', msg: 'will retry' })).refusal).toBeNull();
  const issuer = { level: 'error', msg: 'could not get certificate from issuer', error: 'x' };
  expect(read(JSON.stringify(issuer)).line).toBeNull();
  expect(read('Error: listen tcp :443').line).toBe('caddy: Error: listen tcp :443');
  expect(read(' ').line).toBeNull();
  expect(read('null').line).toBeNull();
});

test('a name gets a plain site, an address a short-lived certificate', () => {
  const name = caddyfile(site);
  expect(name).toContain('admin off');
  expect(name).toContain('storage file_system "/data/caddy"');
  expect(name).toContain('relay.example.com {\n\treverse_proxy 127.0.0.1:8080\n}');
  expect(name).not.toContain('tls');
  expect(name).not.toContain('acme_ca');
  const bare = caddyfile({ ...site, host: '203.0.113.7' });
  expect(bare).toContain('\tdefault_sni 203.0.113.7\n');
  expect(bare).toContain('\t\tissuer acme {\n\t\t\tprofile shortlived\n\t\t}');
  const acme = 'https://acme.example.com/dir';
  expect(caddyfile({ ...site, acme })).toContain('\tacme_ca "https://acme.example.com/dir"\n');
  expect(caddyfile({ ...site, host: '203.0.113.7', acme })).toContain(
    '\t\tissuer acme "https://acme.example.com/dir" {\n',
  );
});
