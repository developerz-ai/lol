// What hCaptcha may answer, and what each means for somebody who signs in. It is never asked here:
// every answer is made up at the fetch.
import { installLogSink } from '@ultimat3/core';
import { expect, unitTest } from '@ultimat3/testing';
import { hcaptcha } from './captcha';

const SECRET = 'a-word-for-nobody';
const HERE = '8.8.8.8';
type Answer = () => Response | Promise<Response>;
interface Answers {
  readonly siteverify?: Answer;
  readonly checksiteconfig?: Answer;
  readonly script?: Answer;
}

const says =
  (body: unknown, status = 200): Answer =>
  () =>
    Response.json(body, { status });
const refuses = (...codes: string[]): Answer => says({ success: false, 'error-codes': codes });
const down: Answer = () => Promise.reject(new TypeError('Unable to connect'));

function captcha(answers: Answers) {
  const asked: { url: string; init: RequestInit }[] = [];
  let time = 1_000_000;
  const { refuses: ask } = hcaptcha({
    siteKey: 'site-key',
    secret: SECRET,
    host: 'hub.example.com',
    now: () => time,
    async fetch(url, init) {
      asked.push({ url, init });
      const { pathname, host } = new URL(url);
      const answer =
        host === 'js.hcaptcha.com' ? answers.script : answers[pathname.slice(1) as 'siteverify'];
      return await (answer ?? down)();
    },
  });
  const pass = (ms: number): void => {
    time += ms;
  };
  return { ask, asked, pass };
}

async function logged(run: () => Promise<unknown>): Promise<{ level: string; line: string }[]> {
  const lines: { level: string; line: string }[] = [];
  const restore = installLogSink((line, level) => void lines.push({ level, line }));
  try {
    await run();
  } finally {
    restore();
  }
  return lines;
}

unitTest('a token that passes lets a person on, and hCaptcha is told what it needs', async () => {
  const { ask, asked } = captcha({ siteverify: says({ success: true }) });
  expect(await ask({ token: 'P1_good' }, HERE)).toBeNull();
  expect(asked.map(({ url }) => url)).toEqual(['https://api.hcaptcha.com/siteverify']);
  const { method, body, signal, redirect } = asked[0]?.init ?? {};
  expect(method).toBe('POST');
  expect(Object.fromEntries(new URLSearchParams(String(body)))).toEqual({
    secret: SECRET,
    response: 'P1_good',
    sitekey: 'site-key',
    remoteip: HERE,
  });
  expect(signal).toBeInstanceOf(AbortSignal);
  // Another address would get the secret as well.
  expect(redirect).toBe('error');
});

unitTest('an address that is not the caller’s is not sent as theirs', async () => {
  for (const ip of [null, '10.0.0.3', '127.0.0.1']) {
    const { ask, asked } = captcha({ siteverify: says({ success: true }) });
    expect(await ask({ token: 'good' }, ip)).toBeNull();
    expect(String(asked[0]?.init.body)).not.toContain('remoteip');
  }
});

unitTest('a token it refuses is refused, and that is no line in the log', async () => {
  const answers = [
    refuses('invalid-input-response'),
    refuses('expired-input-response'),
    refuses('already-seen-response'),
    refuses('a-word-of-tomorrow'),
    says({ success: false }),
  ];
  const lines = await logged(async () => {
    for (const siteverify of answers) {
      expect(await captcha({ siteverify }).ask({ token: 'bad' }, HERE)).toBe('refused');
    }
  });
  expect(lines).toEqual([]);
});

unitTest('nobody is asked about a token that cannot be one', async () => {
  const { ask, asked } = captcha({ siteverify: says({ success: true }) });
  expect(await ask({ token: 'x'.repeat(20_000) }, HERE)).toBe('refused');
  for (const sent of [undefined, null, 'token', {}, { token: '' }, { token: ['a', 'b'] }]) {
    expect(await ask(sent, HERE)).toBe('check');
  }
  expect(await ask({ failed: 'true' }, HERE)).toBe('check');
  expect(asked).toEqual([]);
});

unitTest('a mistake of ours keeps nobody out, and is an error in the log', async () => {
  for (const code of [
    'invalid-input-secret',
    'missing-input-secret',
    'sitekey-secret-mismatch',
    'not-using-dummy-secret',
    'invalid-remoteip',
  ]) {
    const lines = await logged(async () => {
      const { ask } = captcha({ siteverify: refuses(code, 'invalid-input-response') });
      expect(await ask({ token: 'good' }, HERE)).toBeNull();
    });
    expect(lines.map(({ level }) => level)).toEqual(['error']);
    expect(lines[0]?.line).toContain(code);
    expect(lines[0]?.line).not.toContain(SECRET);
  }
});

unitTest('hCaptcha being away keeps nobody out, however it is away', async () => {
  const endless = () =>
    new Response(new ReadableStream({ pull: (to) => to.enqueue(new Uint8Array(4096).fill(32)) }));
  const answers: readonly Answer[] = [
    down,
    () => Promise.reject(new DOMException('The operation timed out.', 'TimeoutError')),
    () => new Response('<html>', { status: 503 }),
    () => new Response('<html>no JSON</html>'),
    says(null),
    says({ success: 'yes' }),
    says({ error: 'slow down' }, 429),
    endless,
  ];
  for (const siteverify of answers) {
    const lines = await logged(async () => {
      expect(await captcha({ siteverify }).ask({ token: 'good' }, HERE)).toBeNull();
    });
    expect(lines.map(({ level }) => level)).toEqual(['warn']);
    expect(lines[0]?.line).not.toContain(SECRET);
  }
});

unitTest('the log says it once a minute, however many sign in', async () => {
  const { ask, pass } = captcha({ siteverify: down });
  const lines = await logged(async () => {
    for (let person = 0; person < 5; person += 1) await ask({ token: 'good' }, HERE);
    pass(59_000);
    await ask({ token: 'good' }, HERE);
    pass(1_000);
    await ask({ token: 'good' }, HERE);
  });
  expect(lines).toHaveLength(2);
});

const works: Answers = {
  script: () => new Response('the script'),
  checksiteconfig: says({ pass: true }),
};

unitTest(
  'a browser that got no check is told so while hCaptcha works for everybody else',
  async () => {
    const { ask, asked } = captcha(works);
    const lines = await logged(async () => {
      expect(await ask({ failed: true }, HERE)).toBe('blocked');
    });
    expect(lines).toEqual([]);
    expect(asked.map(({ url }) => url).sort()).toEqual([
      'https://api.hcaptcha.com/checksiteconfig?sitekey=site-key&host=hub.example.com',
      'https://js.hcaptcha.com/1/api.js',
    ]);
  },
);

unitTest('where nobody can get a check, a browser without one goes on', async () => {
  const away: readonly Answers[] = [
    { ...works, script: down },
    { ...works, script: () => new Response('', { status: 404 }) },
    { ...works, checksiteconfig: () => new Response('', { status: 502 }) },
    {},
  ];
  for (const answers of away) {
    const lines = await logged(async () => {
      expect(await captcha(answers).ask({ failed: true }, HERE)).toBeNull();
    });
    expect(lines.map(({ level }) => level)).toEqual(['warn']);
  }
});

unitTest('a site key it does not take is our fault, and named', async () => {
  for (const checksiteconfig of [
    () => new Response('Invalid Data', { status: 403 }),
    says({ pass: false }),
  ]) {
    const lines = await logged(async () => {
      expect(await captcha({ ...works, checksiteconfig }).ask({ failed: true }, HERE)).toBeNull();
    });
    expect(lines.map(({ level }) => level)).toEqual(['error']);
    expect(lines[0]?.line).toContain('HCAPTCHA_SITE_KEY is not taken at hub.example.com');
  }
});

unitTest(
  'a token of another form is refused here, so none can pass as a mistake of ours',
  async () => {
    // Failure first: hCaptcha calls it a bad request, and the sign-in went on.
    const { ask, asked } = captcha({ siteverify: refuses('bad-request') });
    for (const token of ['a b', 'P1_\u0000', '{"a":1}', 'P1_ä', 'x\n']) {
      expect(await ask({ token }, HERE)).toBe('refused');
    }
    expect(asked).toEqual([]);
    // As hCaptcha's own look, the published test one too.
    for (const token of ['P1_eyJ0eXAi.a-b_c.d', '10000000-aaaa-bbbb-cccc-000000000001']) {
      expect(await ask({ token }, HERE)).toBeNull();
    }
  },
);
