import { expect, unitTest } from '@ultimat3/testing';
import { CHECK_PAGE, CHECK_SCRIPT, captchaKeys, missingCaptchaKey } from './captcha';

const BOTH = { HCAPTCHA_SITE_KEY: 'site', HCAPTCHA_SECRET: 'word' };

unitTest('both keys or nothing, and half a setting says which half is missing', () => {
  expect(captchaKeys(BOTH)).toEqual({ siteKey: 'site', secret: 'word' });
  expect(missingCaptchaKey(BOTH)).toBeUndefined();
  for (const none of [{}, { HCAPTCHA_SITE_KEY: '', HCAPTCHA_SECRET: '' }]) {
    expect(captchaKeys(none)).toBeUndefined();
    expect(missingCaptchaKey(none)).toBeUndefined();
  }
  const siteOnly = { HCAPTCHA_SITE_KEY: 'site' };
  expect(captchaKeys(siteOnly)).toBeUndefined();
  expect(missingCaptchaKey(siteOnly)).toStartWith('HCAPTCHA_SECRET is missing');
  const secretOnly = { HCAPTCHA_SECRET: 'word' };
  expect(captchaKeys(secretOnly)).toBeUndefined();
  expect(missingCaptchaKey(secretOnly)).toStartWith('HCAPTCHA_SITE_KEY is missing');
  expect(missingCaptchaKey(secretOnly)).not.toContain('word');
});

unitTest('the page of the frame has no origin and holds the script the policy admits', () => {
  expect(CHECK_PAGE).toStartWith('data:text/html;charset=utf-8,');
  expect(CHECK_PAGE).not.toContain('#');
  const html = decodeURIComponent(CHECK_PAGE.slice(CHECK_PAGE.indexOf(',') + 1));
  expect(html).toContain(`<script>${CHECK_SCRIPT}</script>`);
  expect(html.match(/<\/script>/g)).toHaveLength(1);
  // A parser would read other line ends than the hash was made of.
  expect(CHECK_SCRIPT).not.toContain('\r');
});

/** The script in a window made up for it, with an hCaptcha that keeps what it is told. */
function frame(box: EventTarget | null = new EventTarget()) {
  const said: { message: unknown; to: string }[] = [];
  const parent = { postMessage: (message: unknown, to: string) => void said.push({ message, to }) };
  const style = { left: '', top: '' };
  const script = Object.assign(new EventTarget(), { src: '' });
  const loaded: unknown[] = [];
  const heard = new EventTarget();
  const window: { checkReady?: () => void } = {};
  let options: Record<string, unknown> = {};
  const around = {
    window,
    parent,
    location: {
      hash: '#siteKey=key&origin=https%3A%2F%2Fhub.example.com%3A8443&theme=dark&size=compact&language=en',
    },
    document: {
      createElement: () => script,
      head: { append: (each: unknown) => void loaded.push(each) },
      querySelector: () => box,
      getElementById: () => ({ style }),
    },
    addEventListener: heard.addEventListener.bind(heard),
    hcaptcha: {
      render(slot: string, given: Record<string, unknown>) {
        expect(slot).toBe('slot');
        options = given;
      },
    },
  };
  new Function(...Object.keys(around), CHECK_SCRIPT)(...Object.values(around));
  return {
    said,
    script,
    loaded,
    style,
    parent,
    told: (data: unknown, source: unknown) =>
      heard.dispatchEvent(Object.assign(new Event('message'), { data, source })),
    begins: () => window.checkReady?.(),
    draws: () => box?.dispatchEvent(new Event('load')),
    option: (name: string) => options[name],
    does: (name: string, ...given: unknown[]) =>
      (options[name] as (...given: unknown[]) => void)(...given),
  };
}

unitTest('it draws the box as it was asked and tells the page around it, and nobody else', () => {
  const { said, script, loaded, begins, draws, option, does } = frame();
  expect(loaded).toEqual([script]);
  const { origin, searchParams } = new URL(script.src);
  expect(origin).toBe('https://js.hcaptcha.com');
  expect(Object.fromEntries(searchParams)).toMatchObject({
    render: 'explicit',
    host: 'hub.example.com',
  });
  begins();
  // The box is empty until its own page has come.
  expect(said).toEqual([]);
  draws();
  expect(['sitekey', 'theme', 'size', 'hl'].map(option)).toEqual(['key', 'dark', 'compact', 'en']);
  does('open-callback');
  does('close-callback');
  does('chalexpired-callback');
  does('callback', 'P1_token');
  does('error-callback', 'network-error');
  expect(said.map(({ message }) => message)).toEqual([
    { check: 'ready' },
    { check: 'opens' },
    { check: 'closes' },
    { check: 'closes' },
    { check: 'passed', token: 'P1_token' },
    { check: 'failed' },
  ]);
  expect(new Set(said.map(({ to }) => to))).toEqual(new Set(['https://hub.example.com:8443']));
});

unitTest('a box that is no frame is there at once', () => {
  const { said, begins } = frame(null);
  begins();
  expect(said.map(({ message }) => message)).toEqual([{ check: 'ready' }]);
});

unitTest('a script that does not load is told', () => {
  const { said, script } = frame();
  script.dispatchEvent(new Event('error'));
  expect(said.map(({ message }) => message)).toEqual([{ check: 'failed' }]);
});

unitTest('the box goes where the page says, and only the page', () => {
  const { style, parent, told } = frame();
  told({ left: 1, top: 1 }, {});
  expect(style).toEqual({ left: '', top: '' });
  told({ left: 24, top: 440.5 }, parent);
  expect(style).toEqual({ left: '24px', top: '440.5px' });
});
