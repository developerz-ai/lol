// What a page with terminals needs of a browser: xterm without a screen, and a window that hears keys.
import { fakeXterm } from './fake-xterm';

export const browser = () => {
  const fake = fakeXterm();
  const win = new EventTarget();
  const globals = {
    lolXterm: async () => fake.module,
    getComputedStyle: () => ({ getPropertyValue: () => '10 20 30' }),
    MutationObserver: class {
      observe(): void {}
      disconnect(): void {}
    },
    CSSStyleSheet: class {
      replaceSync(): void {}
    },
    visualViewport: Object.assign(new EventTarget(), { scale: 1, offsetTop: 0, height: 800 }),
    addEventListener: win.addEventListener.bind(win),
    removeEventListener: win.removeEventListener.bind(win),
    navigator: { userAgent: '', platform: 'Linux', clipboard: {} },
  };
  /** A key as the window hears it, before anything else does; without a target nothing has the focus. */
  const send = (key: string, held: boolean, target?: unknown, at?: number): Event => {
    const event = Object.assign(new Event('keydown', { cancelable: true }), {
      key,
      code: '',
      altKey: held,
      shiftKey: held,
      ctrlKey: false,
      metaKey: false,
    });
    if (target !== undefined) Object.defineProperty(event, 'target', { value: target });
    if (at !== undefined) Object.defineProperty(event, 'timeStamp', { value: at });
    win.dispatchEvent(event);
    return event;
  };
  return {
    fake,
    globals,
    /** With Alt and Shift. */
    hold: (key: string) => send(key, true),
    /** Whether the page took it for itself. */
    press: (key: string, target?: unknown, at?: number) =>
      send(key, false, target, at).defaultPrevented,
  };
};
