// The button of the sign-in page while hCaptcha asks whether somebody is a person. The server draws
// the plain link; this draws the check in its place once it is pressed, and nothing is asked of
// hCaptcha before. Its script runs in a frame without an origin (`shared/captcha.ts` says why).
import { clientTransport } from '@ultimat3/core/page';
import type { CheckAsked, CheckPlace, CheckSaid } from '../../shared/captcha';

export interface CheckProps {
  /** The address of the frame's page. */
  readonly page: string;
  readonly siteKey: string;
  /** What the frame is called, for somebody who does not see it. */
  readonly title: string;
  readonly waits: string;
  readonly passed: string;
}

/** What the styles go by. `rest`: the button. `open`: a challenge lies over the page. */
type At = 'rest' | 'waits' | 'shown' | 'open' | 'passed';

/** hCaptcha's box does not shrink. Where it has no room there is its narrow one. */
const BOXES = {
  normal: { width: '303', height: '78' },
  compact: { width: '160', height: '140' },
} as const;
/** Later than this the box does not come, on a slow line either: something stops it. */
const PATIENCE_MS = 30_000;
/**
 * What opens inside keeps an origin of its own (`allow-same-origin`), or no challenge runs there;
 * the page itself has none to keep. Its links open beside this page, which it cannot lead away.
 */
const SANDBOX = 'allow-scripts allow-same-origin allow-popups allow-popups-to-escape-sandbox';

const themeNow = (): CheckAsked['theme'] =>
  getComputedStyle(document.documentElement).colorScheme === 'dark' ? 'dark' : 'light';

export function mount(el: HTMLElement, props: CheckProps): () => void {
  const slot = el.querySelector<HTMLElement>('[data-at]');
  const button = el.querySelector('a');
  const status = el.querySelector('[role="status"]');
  if (slot === null || button === null || status === null) return () => undefined;
  let now: At = 'rest';
  let frame: HTMLIFrameElement | undefined;
  let late: ReturnType<typeof setTimeout> | undefined;

  const show = (at: At): void => {
    now = at;
    slot.dataset.at = at;
    status.textContent = at === 'waits' || at === 'passed' ? props[at] : '';
  };

  const putAway = (): void => {
    clearTimeout(late);
    frame?.remove();
    frame = undefined;
  };

  /** The hub looks at it and says where to: GitHub, or here again with a reason. */
  const goOn = async (body: { readonly token: string } | { readonly failed: true }) => {
    putAway();
    const url = button.href;
    // Refused, or no network: the link itself leads to the page that says so.
    const answer = await clientTransport<{ readonly to?: unknown }>({
      method: 'POST',
      url,
      body,
    }).catch(() => undefined);
    location.assign(typeof answer?.to === 'string' ? answer.to : url);
  };

  const press = (event: Event): void => {
    event.preventDefault();
    if (now !== 'rest') return;
    show('waits');
    const size = slot.clientWidth < Number(BOXES.normal.width) ? 'compact' : 'normal';
    const asked: CheckAsked = {
      siteKey: props.siteKey,
      origin: location.origin,
      theme: themeNow(),
      size,
      language: document.documentElement.lang,
    };
    frame = Object.assign(document.createElement('iframe'), BOXES[size]);
    frame.title = props.title;
    frame.setAttribute('sandbox', SANDBOX);
    frame.src = `${props.page}#${new URLSearchParams(asked)}`;
    slot.appendChild(frame);
    late = setTimeout(() => void goOn({ failed: true }), PATIENCE_MS);
  };

  /** The frame is as large as the window while a challenge is open, and the box stays where it is. */
  const lay = (at: 'shown' | 'open'): void => {
    const { left, top } =
      at === 'open' && frame !== undefined ? frame.getBoundingClientRect() : { left: 0, top: 0 };
    const place: CheckPlace = { left, top };
    // It has no origin that could be named here.
    frame?.contentWindow?.postMessage(place, '*');
    show(at);
  };

  const heard = (event: MessageEvent<CheckSaid>): void => {
    if (frame === undefined || event.source !== frame.contentWindow) return;
    const said = event.data;
    switch (said.check) {
      case 'ready':
        clearTimeout(late);
        show('shown');
        frame.focus();
        return;
      case 'opens':
        lay('open');
        return;
      case 'closes':
        lay('shown');
        return;
      case 'passed':
        show('passed');
        void goOn({ token: said.token });
        return;
      case 'failed':
        show('waits');
        void goOn({ failed: true });
    }
  };

  /** Back from GitHub the browser may show this page as it was left, with a check that is spent. */
  const again = (event: PageTransitionEvent): void => {
    if (!event.persisted) return;
    putAway();
    show('rest');
  };

  button.addEventListener('click', press);
  window.addEventListener('message', heard);
  window.addEventListener('pageshow', again);
  return () => {
    putAway();
    button.removeEventListener('click', press);
    window.removeEventListener('message', heard);
    window.removeEventListener('pageshow', again);
  };
}
