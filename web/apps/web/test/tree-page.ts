// The tree of the files window under the hand of a test, over a made-up server with a few files.
import { expect } from '@ultimat3/testing';
import { type Server, serve } from './files-server';
import type { Driver } from './stage';

const tab = new Map<string, string>();
/** What the stage has not. */
export const treeGlobals = {
  sessionStorage: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
  getComputedStyle: () => ({ lineHeight: '20px', getPropertyValue: () => '' }),
};

const FILES = {
  'docs/web.md': 'web',
  'lib/deep/down/x.ts': 'x',
  'src/a.ts': 'a',
  'src/b.test.ts': 'b',
  'src/in/c.ts': 'c',
  'notes.txt': 'notes',
};

/** The terminal whose window it is. */
export const ID = 'home/9';
export type Element = ReturnType<ReturnType<Driver['page']>['all']>[number];

export const treePage = (it: Driver) => {
  let behind: Server | undefined;
  const opened = (): Server => {
    if (behind === undefined) expect.unreachable('no window was opened');
    return behind;
  };
  /** That of the window that was opened last. */
  const server: Server = {
    get root() {
      return opened().root;
    },
    get files() {
      return opened().files;
    },
    get commit() {
      return opened().commit;
    },
    refuse: (...of) => opened().refuse(...of),
    hold: () => opened().hold(),
  };
  let count = 0;
  const rows = (): readonly Element[] => it.page().all('dialog [role="treeitem"][tabindex]');
  /** What a tree holds for who hears it, its groups and then what is in those: rows alone. */
  const held = (): readonly (string | null)[] => {
    const within = (one: Element | null) => [...((one?.children ?? []) as unknown as Element[])];
    const groups = within(it.page().find('dialog [role="tree"]'));
    return [...groups, ...groups.flatMap(within)]
      .map((one) => one.getAttribute('role'))
      .filter((role, at, all) => all.indexOf(role) === at);
  };
  const nameOn = (row: Element | undefined): string =>
    (row?.children[1] as Element | undefined)?.textContent.trim() ?? '';
  const row = (name: string): Element => {
    const found = rows().find((each) => nameOn(each) === name);
    if (found === undefined) expect.unreachable(`no row "${name}" in ${rows().map(nameOn)}`);
    return found;
  };
  const names = (): readonly string[] =>
    rows().map(
      (each) => `${' '.repeat(Number(each.getAttribute('aria-level')) - 1)}${nameOn(each)}`,
    );
  const focused = (): string => nameOn(document.activeElement as never);
  const fire = async (on: Element | string, type: string, event: object = {}): Promise<void> => {
    it.page().fire(on as never, type, {
      ...{ preventDefault: () => undefined, stopPropagation: () => undefined },
      ...{ currentTarget: on, target: on },
      ...event,
    });
    await it.settle();
  };
  const key = async (name: string, press: string, more: object = {}): Promise<void> => {
    // Long after the one before: each letter begins a name of its own.
    count += 5000;
    await fire(row(name), 'keydown', { key: press, timeStamp: count, ...more });
  };
  const items = (): readonly Element[] => it.page().all('dialog [role="menuitem"]');
  /** What an entry of a menu is called, and the key beside it. */
  const entry = (item: Element): readonly string[] =>
    (item.children as unknown as readonly Element[])
      .map((each) => each.textContent)
      .filter((words) => words !== '');
  /** The menu of a row, by the button of the mouse; without one that of the folder on top. */
  const menu = async (name?: string): Promise<readonly string[]> => {
    const on = name === undefined ? it.page().find('dialog [role="tree"]') : row(name);
    await fire(on ?? 'none', 'contextmenu', { clientX: 10, clientY: 20 });
    return items().map((each) => entry(each)[0] ?? '');
  };
  /** In the menu: the buttons over the tree have some of its words as well. */
  const choose = async (words: string): Promise<void> => {
    await fire(items().find((each) => entry(each)[0] === words) ?? 'none', 'click');
  };
  const stateOf = (name: string): string | null | undefined =>
    rows()
      .find((each) => nameOn(each) === name)
      ?.getAttribute('data-state');
  /** The last commit has it: it stands struck through where it was. */
  const isGone = (name: string): boolean =>
    rows()
      .find((each) => nameOn(each) === name)
      ?.getAttribute('data-gone') === 'true';
  const field = () => it.page().find('dialog [role="tree"] input') as unknown as HTMLInputElement;
  const type = async (text: string): Promise<void> => it.type('dialog [role="tree"] input', text);
  const enter = async (): Promise<void> => {
    await fire(field() as never, 'keydown', { key: 'Enter' });
  };
  /** Under the name that is typed: where it will be. */
  const lands = (): string => {
    const id = field().getAttribute('aria-describedby');
    const all = it.page().all('dialog [role="tree"] p');
    return all.find((each) => each.getAttribute('id') === id)?.textContent ?? '';
  };
  /** The path of the first file that is open. */
  const openTab = (): string | null | undefined =>
    it
      .page()
      .all('dialog [role="tab"]')
      .map((each) => each.getAttribute('title'))
      .find((title) => title?.startsWith('/'));
  const fault = (): string => it.text('dialog [role="tree"] [role="alert"]');
  const last = (call: string): unknown => it.asked(call).at(-1);

  const open = async (more: Readonly<Record<string, string>> = {}): Promise<void> => {
    await it.until(() => it.stage().deck.session(ID) !== undefined);
    const box = it.stage().deck.session(ID)?.box ?? '';
    count += 1;
    // Each test has a folder of its own: what was read stays in memory.
    behind = serve(it, `/home/me/tree-${count}`, { ...FILES, ...more });
    it.stage().nav.open({ name: 'files', box, of: ID, dir: server.root });
    await it.until(() => rows().length > 3);
  };
  const path = (name: string): string => `${server.root}/${name}`;
  /** The window is left and opened again: what git says now is known. */
  const again = async (): Promise<void> => {
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: ID, dir: server.root });
    await it.until(() => rows().length > 3);
  };
  const asks = (): string => {
    const all = it.page().all('dialog');
    return all.length > 1 ? (all.at(-1)?.textContent ?? '') : '';
  };

  /** After each test: its window is closed, and nothing is kept for the next one. */
  const leave = async (): Promise<void> => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
  };
  return {
    ...{ server, rows, nameOn, row, names, focused, fire, key, menu, items, entry, choose },
    ...{ stateOf, isGone, held },
    ...{ field, type, enter, lands, openTab, fault, last, open, path, again, asks, leave },
  };
};
