// Where one is in the deck, and its link. Places live in the URL's fragment: no server ever sees
// which box or session somebody looks at, and one cached document serves them all.
import type { FoundPath } from '@web/protocol';
import type { DeckId } from '../store/types';

/** `agent` or a terminal's session: the tab that is open on a session's page. */
export type SessionTab = 'agent' | 'term' | DeckId;

export type SettingsSection = 'relays' | 'providers' | 'key' | 'look' | 'account';

export type Place =
  | { readonly at: 'fleet' }
  | { readonly at: 'box'; readonly box: DeckId }
  | { readonly at: 'session'; readonly session: DeckId; readonly tab?: SessionTab }
  | { readonly at: 'settings'; readonly section?: SettingsSection }
  /** The first steps: no relay, or no server yet. */
  | { readonly at: 'setup' }
  /** A join link was opened. */
  | { readonly at: 'join'; readonly address: string; readonly password?: string };

/** A file or a folder that a path in a terminal leads to. */
export interface FilesAt extends FoundPath {
  readonly line?: number | undefined;
  /** Not its text: what is not as the last commit has it. */
  readonly isChange?: boolean | undefined;
}

/** What stands beside the file that is read: the tree, what git sees changed, or lines somebody looks for. */
export type FilesSide = 'tree' | 'changes' | 'search';

/** What lies over a place; back closes it. */
export type Sheet =
  | {
      readonly name: 'start';
      readonly box?: DeckId | undefined;
      /** Absolute, as `Dir.path`. */
      readonly dir?: string | undefined;
      /** What to do, for a start that somebody is led to. */
      readonly text?: string | undefined;
    }
  | { readonly name: 'add-box'; readonly relay?: string | undefined }
  /** `pick`: for a new terminal, where no server is in view. */
  | { readonly name: 'switch'; readonly pick?: 'terminal' | undefined }
  /** The sidebar, where there is no room for it beside the page. */
  | { readonly name: 'side' }
  /** The other sidebar, where there is no room for it, or it is hidden. */
  | { readonly name: 'about' }
  | { readonly name: 'keys' }
  /** What is in the folder of a terminal, as it was left there. */
  | {
      readonly name: 'files';
      readonly box: DeckId;
      /** The terminal, or the task. */
      readonly of: DeckId;
      /** Where that is now; absolute. */
      readonly dir: string;
      readonly at?: FilesAt | undefined;
      /** To find a file by its name: that field has the focus. */
      readonly find?: boolean | undefined;
      /** Unset: as it was left. */
      readonly side?: FilesSide | undefined;
    }
  /** A link to another site was pressed. `href`: of a web page. */
  | { readonly name: 'link'; readonly href: string };

const SECTIONS: readonly SettingsSection[] = ['relays', 'providers', 'key', 'look', 'account'];

const FLEET: Place = { at: 'fleet' };

const path = (...parts: readonly string[]): string =>
  `#/${parts.map((part) => encodeURIComponent(part)).join('/')}`;

/** A `DeckId` is two parts of the path; the relay's part holds no slash. */
const split = (id: DeckId): readonly [string, string] => {
  const slash = id.indexOf('/');
  return [id.slice(0, slash), id.slice(slash + 1)];
};

export const linkOf = (place: Place): string => {
  switch (place.at) {
    case 'fleet':
      return '#/';
    case 'box':
      return path('box', ...split(place.box));
    case 'session': {
      const base = path('session', ...split(place.session));
      if (place.tab === undefined || place.tab === 'agent') return base;
      const tab = place.tab === 'term' ? 'term' : split(place.tab)[1];
      return `${base}/${encodeURIComponent(tab)}`;
    }
    case 'settings':
      return place.section === undefined ? '#/settings' : path('settings', place.section);
    case 'setup':
      return '#/setup';
    case 'join':
      return `${path('join', place.address)}${
        place.password === undefined ? '' : `~${encodeURIComponent(place.password)}`
      }`;
  }
};

const decode = (part: string): string | undefined => {
  try {
    return decodeURIComponent(part);
  } catch {
    // A link cut short in a chat ends in half an escape.
    return undefined;
  }
};

const joinOf = (rest: string): Place => {
  const tilde = rest.indexOf('~');
  const address = decode(tilde < 0 ? rest : rest.slice(0, tilde));
  if (address === undefined || address === '') return FLEET;
  const password = tilde < 0 ? undefined : decode(rest.slice(tilde + 1));
  return password === undefined || password === ''
    ? { at: 'join', address }
    : { at: 'join', address, password };
};

/** What cannot be read is the fleet: a broken link still opens the deck. */
export const placeOf = (hash: string): Place => {
  const raw = hash.replace(/^#?\/?/, '');
  if (raw.startsWith('join/')) return joinOf(raw.slice('join/'.length));
  const parts = raw.split('/').map(decode);
  const [head, relay, id, tab] = parts;
  if (head === 'box' && relay && id) return { at: 'box', box: `${relay}/${id}` };
  if (head === 'session' && relay && id) {
    const session = `${relay}/${id}`;
    if (!tab || tab === 'agent') return { at: 'session', session };
    return { at: 'session', session, tab: tab === 'term' ? 'term' : `${relay}/${tab}` };
  }
  if (head === 'settings') {
    const section = SECTIONS.find((each) => each === relay);
    return section === undefined ? { at: 'settings' } : { at: 'settings', section };
  }
  if (head === 'setup') return { at: 'setup' };
  return FLEET;
};
