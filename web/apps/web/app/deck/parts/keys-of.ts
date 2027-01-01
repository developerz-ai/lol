// Every key of the page, once. Menus, tooltips, the sheet of keys and the pane with no file in it
// name them from here, so none of them can say another one. What a key does is beside what it does
// it to (`nav/shortcut-of.ts`, `files/window-keys.ts`, `files/tree/keys.ts`); `keys-of.test.ts`
// presses each of these there.
import { isApple, keyNames } from './key-names';

/** Of several the first does it where nobody types, and the last everywhere. */
export const KEYS = {
  switch: ['mod+k'],
  sessions: ['alt+1…9'],
  newTask: ['n', 'alt+shift+n'],
  newTerminal: ['t', 'alt+shift+t'],
  side: ['alt+shift+b'],
  home: ['h'],
  keys: ['?'],

  splitRight: ['alt+shift+r'],
  splitDown: ['alt+shift+d'],
  movePane: ['alt+shift+arrows'],
  leavePanes: ['alt+shift+up', 'alt+shift+left'],
  largerPane: ['alt+shift+plus'],
  smallerPane: ['alt+shift+minus'],
  files: ['alt+shift+f'],
  fileFromPane: ['alt+shift+o'],
  about: ['alt+shift+g'],
  closePane: ['alt+shift+x'],

  goToFile: ['mod+p'],
  findHere: ['mod+f'],
  findInFiles: ['mod+shift+f'],
  tree: ['mod+shift+e'],
  changes: ['mod+shift+g'],
  nextChange: ['f7'],
  previousChange: ['shift+f7'],
  edit: ['e'],
  save: ['mod+s'],
  fileStart: ['mod+home'],
  fileEnd: ['mod+end'],
  newFile: ['alt+n'],
  rename: ['f2'],
  delete: ['delete'],
  copyPath: ['mod+c'],
  fileList: ['mod+b'],
  closeTab: ['alt+w'],
  closeWindow: ['escape'],

  nextMatch: ['enter'],
  previousMatch: ['shift+enter'],
  startAgain: ['enter'],
} as const satisfies Readonly<Record<string, readonly [string, ...string[]]>>;

export type KeyOf = keyof typeof KEYS;

/** The one that does it wherever one is. */
export const comboOf = (of: KeyOf): string => KEYS[of].at(-1) ?? '';

/** The tasks and terminals of the sidebar by their place, from 0; the first nine have a key. */
export const comboOfSession = (at: number): string | undefined =>
  at >= 0 && at < 9 ? `alt+${at + 1}` : undefined;

/** Under a finger there is no keyboard to press it on. */
const hasKeys = (): boolean => !matchMedia('(hover: none)').matches;

/** What a button is called, for the ear and as its tooltip: with its key at the end. */
export const withKey = (label: string, of: KeyOf | undefined): string =>
  of === undefined || !hasKeys()
    ? label
    : `${label} (${keyNames(comboOf(of), isApple(navigator.platform))})`;
