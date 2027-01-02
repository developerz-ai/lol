// Mounts the stage in a test and hands over what a test needs: the page, the made-up deck behind
// it, and a hand on both. The DOM of `mountIsland` is small; what the deck uses of a browser and
// it lacks is added here.
//
// Each page, sheet and dialog is a file that is loaded when it is first shown. On a slow runner that
// is after the deck knows of it, and a change that shows one is held back until then. So `press` waits
// for what it presses, and what a press or a key opens is waited for with `until`, never read right
// after. To see who looks too early: `part(…)` in app/deck/app.tsx with half a second before its
// `import()`.

import { beforeAll } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { describeIslandState, expect, type MountedIsland } from '@ultimat3/testing';
import type { Nav, NavHost } from '../app/deck/nav/nav';
import { linkOf, type Place } from '../app/deck/nav/place';
import type { Stage } from '../app/deck/stage/fake-deck';
import type { StageHook } from '../app/deck/stage.island';
import { stageStates } from '../app/deck/stage.island.states';

type Held = Parameters<NonNullable<StageHook['lolStage']>>[0];
type Element = NonNullable<ReturnType<MountedIsland['find']>>;

export interface Driver {
  readonly stage: () => Stage & {
    readonly nav: Nav;
    readonly history: Pick<NavHost['history'], 'state'>;
    readonly signOut: () => void;
    readonly left: () => number;
  };
  readonly page: () => MountedIsland;
  /** What is written in the first element that fits, or on the whole page. */
  text(selector?: string): string;
  /** The button, link, option or row of a tree that says this, or is labelled so. */
  button(words: string): Element | undefined;
  /** Presses it once it is there, and waits until what it asked for is answered. */
  press(words: string): Promise<void>;
  /** Opens the menu with this name and chooses in it; its rows are there only while it is open. */
  pick(menu: string, words: string): Promise<void>;
  /** Types into the first field that fits. */
  type(selector: string, text: string): Promise<void>;
  /** Types into the field with this name, in the sheet that is open or on the page. */
  fill(label: string, text: string): Promise<void>;
  /** Chooses in the list with this name; `typed` finds it there first. */
  choose(label: string, words: string, typed?: string): Promise<void>;
  /** What is chosen in it. */
  chosen(label: string): string;
  /** Presses it there, and it bubbles; answers whether the browser was kept from doing its own. */
  key(selector: string, key: string, more?: Readonly<Record<string, unknown>>): Promise<boolean>;
  /** Lets answers arrive and the page draw. */
  settle(): Promise<void>;
  /** Until this is so: a part of the deck that is loaded when it is needed comes from a file. */
  until(seen: () => boolean): Promise<void>;
  /** At this place: the page there may have to be loaded first. */
  arrives(place: Place): Promise<void>;
  /** What was asked of the relay under this name, oldest first. */
  asked(name: string): readonly unknown[];
  /** What the browser keeps. */
  readonly kept: Map<string, string>;
  /** What media queries match; by default none: a small window and a mouse. */
  readonly media: Set<string>;
}

const root = join(import.meta.dir, '..', '..', '..');
/** The whole deck is built, on a machine that does other things too. */
const BUILD_MS = 240_000;

/** Where Solid keeps an `onKeyDown`. */
type Delegated = Element & { readonly _$$keydown?: (event: unknown) => void };

const within = function* (from: Element | null): Generator<Element> {
  for (let node = from; node !== null; node = node.parentNode as Element | null) yield node;
};

/** A file is there after some turns of the event loop, on a busy machine after many. */
const PATIENCE_MS = 4000;

const pageOf = (element: Element): Element | undefined => [...within(element)].at(-1);
let focused: { readonly on: Element; readonly page: Element | undefined } | undefined;

/** What the deck calls on elements beyond the micro-DOM, on the class all of them have. */
const METHODS: Readonly<Record<string, (this: Element, ...given: never[]) => unknown>> = {
  closest(selector: string) {
    // A tag, a role, or an attribute it has.
    const fits = selector.split(', ').map((one) => /^\[role="(.+)"\]$/.exec(one)?.[1] ?? one);
    const has = fits.flatMap((one) => /^\[([\w-]+)\]$/.exec(one)?.[1] ?? []);
    return (
      [...within(this)].find(
        (node) =>
          fits.includes(node.nodeName.toLowerCase()) ||
          fits.includes(node.getAttribute?.('role') ?? '') ||
          has.some((name) => node.hasAttribute?.(name)),
      ) ?? null
    );
  },
  contains(other: Element | null) {
    return [...within(other)].includes(this);
  },
  focus() {
    focused = { on: this, page: pageOf(this) };
  },
  setSelectionRange() {},
  scrollIntoView() {},
  click() {
    (this as unknown as Record<string, (event: unknown) => void>)._$$click?.({ target: this });
  },
  showModal() {
    this.setAttribute('open', '');
  },
  close() {
    this.removeAttribute('open');
    // Told in a turn of its own, as in a browser: what was done meanwhile is drawn by then.
    setTimeout(() => this.listenerFor('close')?.({ target: this }));
  },
  append(child: never) {
    this.appendChild(child);
  },
  showPopover() {},
  hidePopover() {},
};

type Find = (this: Element, selector: string) => Iterable<Element>;

/** `:disabled`, as a browser means it: itself, or with the whole `<fieldset>` it is in. */
const isDisabled = (element: Element): boolean =>
  element.hasAttribute('disabled') ||
  [...within(element)].some(
    (node) => node.nodeName === 'FIELDSET' && node.hasAttribute('disabled'),
  );

/**
 * The micro-DOM knows neither `a, b` nor `:not([c])` nor `:disabled`, and the kit asks with all of
 * them for what can take the focus.
 */
const findMore = (find: Find): Find =>
  function* (selector) {
    if (!/,|:not/.test(selector)) {
      yield* find.call(this, selector);
      return;
    }
    const found = new Set<Element>();
    for (const one of selector.split(',')) {
      const nots = [...one.matchAll(/:not\(([^)]+)\)/g)].map(([, not = '']) => not);
      const none = nots
        .filter((not) => not !== ':disabled')
        .flatMap((not) => [...find.call(this, not)]);
      const enabled = nots.includes(':disabled');
      for (const each of find.call(this, one.replaceAll(/:not\([^)]+\)/g, ''))) {
        if (!none.includes(each) && !(enabled && isDisabled(each))) found.add(each);
      }
    }
    // In the order of the page, as a browser gives them.
    const walk = function* (node: Element): Generator<Element> {
      for (const child of node.children as Iterable<Element>) {
        if (found.has(child)) yield child;
        yield* walk(child);
      }
    };
    yield* walk(this);
  };

/** Gives the micro-DOM that a mount just made what the deck uses of a browser beyond it. */
export const furnish = (): void => {
  const fake = globalThis.document as unknown as Record<string, unknown>;
  const proto = globalThis.Element.prototype as unknown as Record<string, unknown>;
  for (const [name, method] of Object.entries(METHODS)) proto[name] ??= method;
  if (!('isConnected' in proto)) {
    const find = findMore(proto.querySelectorAll as Find);
    proto.querySelectorAll = function (this: Element, selector: string) {
      return [...find.call(this, selector)];
    };
    Object.defineProperties(proto, {
      isConnected: { get: () => true },
      offsetTop: { get: () => 0 },
      lastElementChild: {
        get(this: Element) {
          return this.children.findLast((child) => 'tagName' in child) ?? null;
        },
      },
    });
  }
  fake.querySelector = () => null;
  focused = undefined;
  // With the element that had it the focus goes, and nobody has it.
  Object.defineProperty(fake, 'activeElement', {
    configurable: true,
    get: () =>
      focused !== undefined && pageOf(focused.on) === focused.page ? focused.on : document.body,
  });
  fake.head = document.createElement('head');
  fake.visibilityState = 'visible';
  fake.hasFocus = () => true;
};

const memory = (all: Map<string, string>): Pick<Storage, 'getItem' | 'setItem' | 'removeItem'> => ({
  getItem: (key) => all.get(key) ?? null,
  setItem: (key, value) => void all.set(key, value),
  removeItem: (key) => void all.delete(key),
});

/** The tests of one state of `stage.island.states.ts`, over one mount of it. */
export const describeStage = (
  state: string,
  about: (driver: Driver) => void,
  begin: {
    readonly kept?: Readonly<Record<string, string>>;
    readonly media?: readonly string[];
    /** What this part of the deck needs of a browser, and the micro-DOM has not. */
    readonly globals?: Readonly<Record<string, unknown>>;
  } = {},
): void => {
  const kept = new Map(Object.entries(begin.kept ?? {}));
  const media = new Set(begin.media ?? []);
  let held: Held | undefined;
  const hook: StageHook = {
    lolStage: (stage) => {
      held = stage;
      furnish();
    },
  };
  const globals = {
    ...hook,
    localStorage: memory(kept),
    matchMedia: (query: string) => ({
      matches: media.has(query),
      addEventListener: () => undefined,
      removeEventListener: () => undefined,
    }),
    HTMLElement: Object,
    // At once: a test has nothing better to do.
    requestIdleCallback: (run: () => void) => {
      const id = setImmediate(run);
      return id;
    },
    cancelIdleCallback: (id: ReturnType<typeof setImmediate>) => clearImmediate(id),
    innerWidth: 1000,
    innerHeight: 800,
    // No keyboard comes up over it: a test that wants one brings its own.
    visualViewport: null,
    ...begin.globals,
  };
  const island = { build: buildIslands, root, shell: '<p>…</p>', globals, timeoutMs: BUILD_MS };

  describeIslandState(stageStates, state, island, (mounted) => {
    const stage = (): Held => {
      if (held === undefined) expect.unreachable('the stage was not mounted');
      return held as Held;
    };
    const settle = async (): Promise<void> => {
      // An answer, what is asked because of it, and what is drawn then.
      for (let turn = 0; turn < 12; turn++) {
        await Promise.resolve();
        mounted().flush();
      }
      await new Promise((done) => setImmediate(done));
      mounted().flush();
    };
    const wait = async (seen: () => boolean): Promise<void> => {
      const end = performance.now() + PATIENCE_MS;
      while (!seen() && performance.now() < end) await settle();
    };
    const until = async (seen: () => boolean): Promise<void> => {
      await wait(seen);
      expect(seen()).toBe(true);
    };
    // Menus, dialogs and notices are loaded after the page. The place for notices says that they
    // are there, and a sheet that is open from the start is drawn with them.
    beforeAll(() =>
      until(
        () =>
          'lolOver' in globals ||
          (mounted().find('section[aria-label="Notices"]') !== null &&
            (stage().nav.sheet() === undefined || mounted().find('dialog') !== null)),
      ),
    );
    const names = (element: Element): readonly (string | null)[] => [
      element.textContent.trim(),
      element.getAttribute('aria-label'),
    ];
    const button = (words: string): Element | undefined => {
      // What lies under an open sheet cannot be reached.
      const sheet = mounted().all('dialog[open]').at(-1);
      const all = ['button', 'a', 'label', '[role="treeitem"]'].flatMap((tag) => [
        ...(sheet?.querySelectorAll(tag) ?? mounted().all(tag)),
      ]);
      return (
        all.find((each) => names(each).includes(words)) ??
        all.find((each) => names(each).some((name) => name?.includes(words) === true))
      );
    };
    /** What a browser does after a click on a button that sends its form. */
    const submit = (target: Element): void => {
      const form = [...within(target)].find((node) => node.nodeName === 'FORM');
      if (form === undefined || target.getAttribute('type') !== 'submit') return;
      if (target.getAttribute('formmethod') === 'dialog') {
        const dialog = [...within(target)].find((node) => node.nodeName === 'DIALOG');
        (dialog as unknown as { close(): void } | undefined)?.close();
        return;
      }
      mounted().fire(form, 'submit', {
        submitter: target,
        currentTarget: form,
        preventDefault: () => undefined,
      });
    };
    const type = async (selector: string, text: string): Promise<void> => {
      // What was pressed before may load the form it is in.
      await wait(() => mounted().find(selector) !== null);
      const field = mounted().find(selector);
      if (field === null) expect.unreachable(`no ${selector}`);
      (field as { value: string }).value = text;
      mounted().fire(field, 'input');
      await settle();
    };
    const press = async (words: string): Promise<void> => {
      // The page is a file of its own: what the deck knows can be there before it is drawn.
      await wait(() => button(words) !== undefined);
      const target = button(words);
      if (target === undefined) expect.unreachable(`nothing says "${words}"`);
      // A label presses what it stands for; the micro-DOM leaves that to us.
      const input = target.nodeName === 'LABEL' ? target.querySelector('input') : null;
      if (input === null) {
        const event = {
          ...{ target, currentTarget: target },
          ...{ preventDefault: () => undefined, stopPropagation: () => undefined },
        };
        // A click on a link rises to the frame, which follows it; the micro-DOM leaves that to us.
        // What a component listens for comes after it: Solid hears that at the document.
        const frame = mounted().find('main')?.parentNode;
        if (target.nodeName === 'A' && frame) mounted().fire(frame as Element, 'click', event);
        mounted().fire(target, 'click', event);
        submit(target);
      } else {
        input.checked = true;
        mounted().fire(input, 'change');
      }
      await settle();
    };
    const idOf = (label: string): string | null | undefined =>
      mounted()
        .all('label[for]')
        .findLast((each) => each.textContent.trim() === label)
        ?.getAttribute('for');
    /** The field that is called so, the last one where several are. */
    const called = (label: string): Element => {
      const id = idOf(label);
      const field = id ? mounted().find(`input[id="${id}"], textarea[id="${id}"]`) : null;
      if (field === null) expect.unreachable(`no field is called "${label}"`);
      return field;
    };
    about({
      stage,
      page: mounted,
      kept,
      media,
      settle,
      until,
      arrives: async (place) => {
        await until(() => linkOf(stage().nav.place()) === linkOf(place));
        expect(stage().nav.place()).toEqual(place);
      },
      button,
      text: (selector) =>
        selector === undefined ? mounted().el.textContent : mounted().text(selector),
      press,
      pick: async (menu, words) => {
        await press(menu);
        await press(words);
      },
      type,
      fill: async (label, text) => {
        await wait(() => Boolean(idOf(label)));
        const id = idOf(label);
        if (!id) expect.unreachable(`no field is called "${label}"`);
        await type(`[id="${id}"]`, text);
      },
      choose: async (label, words, typed) => {
        await wait(() => Boolean(idOf(label)));
        const field = called(label);
        mounted().fire(field, 'click');
        if (typed !== undefined) {
          (field as { value: string }).value = typed;
          mounted().fire(field, 'input');
        }
        await settle();
        const row = mounted()
          .all('[role="option"]')
          .find((each) => each.textContent.includes(words));
        if (row === undefined) expect.unreachable(`no "${words}" to choose in "${label}"`);
        mounted().fire(row, 'click');
        await settle();
      },
      chosen: (label) => String((called(label) as { value: string }).value),
      key: async (selector, key, more) => {
        let [prevented, stopped] = [false, false];
        const event = {
          ...{ key, target: mounted().find(selector) },
          preventDefault: () => {
            prevented = true;
          },
          stopPropagation: () => {
            stopped = true;
          },
          get defaultPrevented() {
            return prevented;
          },
        };
        const path = [...within(event.target)];
        // As in a browser: outwards through all that listens itself, and only then through what has
        // an `onKeyDown`, which Solid hears at the document.
        for (const [node, hear] of [
          ...path.map((node) => [node, node.listenerFor?.('keydown')] as const),
          ...path.map((node) => [node, (node as Delegated)._$$keydown] as const),
        ]) {
          if (!stopped) hear?.call(node, Object.assign(event, { currentTarget: node }, more));
          mounted().flush();
        }
        await settle();
        return prevented;
      },
      asked: (name) =>
        stage()
          .asked.filter((each) => each.name === name)
          .map(({ input }) => input),
    });
  });
};
