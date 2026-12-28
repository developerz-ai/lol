// The check that whoever signs in is a person: what the sign-in page draws and the hub asks about.
// Off unless both keys are there.
//
// This origin can open terminals on people's servers, so hCaptcha's script never runs in it. It runs
// in a frame whose page is a `data:` address: that has no origin, so it reads no cookie, no storage
// and nothing of the page around it, and hands over one word. A frame with `sandbox` alone will not
// do: what hCaptcha opens inside it then has no origin either, and its own server refuses that the
// script of a challenge (`Cross-Origin-Resource-Policy: same-origin`). Its published test key asks
// for no challenge and passes there all the same.

export interface CaptchaKeys {
  readonly siteKey: string;
  readonly secret: string;
}

type ProcessEnv = Readonly<Record<string, string | undefined>>;

/** `undefined`: nobody is asked. */
export function captchaKeys(env: ProcessEnv = process.env): CaptchaKeys | undefined {
  const { HCAPTCHA_SITE_KEY: siteKey = '', HCAPTCHA_SECRET: secret = '' } = env;
  return siteKey === '' || secret === '' ? undefined : { siteKey, secret };
}

/** One key without the other is no setting: which one is missing, or `undefined`. */
export function missingCaptchaKey(env: ProcessEnv): string | undefined {
  const names = ['HCAPTCHA_SITE_KEY', 'HCAPTCHA_SECRET'];
  const [missing, ...rest] = names.filter((name) => (env[name] ?? '') === '');
  if (missing === undefined || rest.length > 0) return undefined;
  const there = names.find((name) => name !== missing);
  return `${missing} is missing and ${there} is set: hCaptcha needs both, or neither`;
}

/** What the frame's page is told, in the fragment of its address. */
export interface CheckAsked extends Record<string, string> {
  readonly siteKey: string;
  /** Ours. hCaptcha holds the site key to its host, and cannot read that off a `data:` address. */
  readonly origin: string;
  readonly theme: 'light' | 'dark';
  readonly size: 'normal' | 'compact';
  readonly language: string;
}

/** What it says: the box is there, a challenge opens over it, or is gone, and how it ended. */
export type CheckSaid =
  | { readonly check: 'ready' | 'opens' | 'closes' | 'failed' }
  | { readonly check: 'passed'; readonly token: string };

/** Where the box stands while the frame is as large as the window, so that it does not move. */
export interface CheckPlace {
  readonly left: number;
  readonly top: number;
}

/**
 * The whole script of the frame's page. Text, and not a function turned into it: an image holds this
 * module as it is here and once more made small, and the sign-in page's policy admits these very
 * letters, by their hash.
 */
export const CHECK_SCRIPT = `
const asked = new URLSearchParams(location.hash.slice(1));
const origin = asked.get('origin');
const say = (check, token) => parent.postMessage({ check, token }, origin);
addEventListener('message', ({ source, data }) => {
  if (source !== parent) return;
  const { style } = document.getElementById('slot');
  style.left = Number(data.left) + 'px';
  style.top = Number(data.top) + 'px';
});
window.checkReady = () => {
  hcaptcha.render('slot', {
    sitekey: asked.get('siteKey'),
    theme: asked.get('theme'),
    size: asked.get('size'),
    hl: asked.get('language'),
    callback: (token) => say('passed', token),
    'open-callback': () => say('opens'),
    'close-callback': () => say('closes'),
    // A challenge nobody answered in time.
    'chalexpired-callback': () => say('closes'),
    'error-callback': () => say('failed'),
  });
  // Drawn, it is an empty frame still. Should it be none one day, there is nothing to wait for.
  const box = document.querySelector('iframe');
  if (box === null) say('ready');
  else box.addEventListener('load', () => say('ready'), { once: true });
};
const script = document.createElement('script');
script.src = 'https://js.hcaptcha.com/1/api.js?' + new URLSearchParams({
  onload: 'checkReady', render: 'explicit', recaptchacompat: 'off', host: new URL(origin).hostname,
});
script.addEventListener('error', () => say('failed'));
document.head.append(script);
`;

const PAGE = `<!doctype html><html><head><meta charset="utf-8"><title>hCaptcha</title></head><body style="margin:0"><div id="slot" style="position:absolute;line-height:0"></div><script>${CHECK_SCRIPT}</script></body></html>`;

/** The address of the frame's page, without what it is asked. */
export const CHECK_PAGE = `data:text/html;charset=utf-8,${encodeURIComponent(PAGE)}`;
