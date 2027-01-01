// What nothing here draws: what it is, as far as its first bytes tell. The way out, the download,
// stands in the head as for every file.
import { bytes } from '../../parts/format';
import { make } from './dom';
import { sniff } from './sniff';
import type { Viewer } from './viewer';

export const other: Viewer = async ({ el, source, t, tooLarge }) => {
  const [head, size] = [await source.head(), await source.size()];
  const { is, called } = sniff(head);
  const kind = t(`look.type.${is}`);
  // It was asked for as text before: it is too large for that, or only begins as one.
  const why = is === 'text' ? (tooLarge ?? t('look.other.mixed')) : t('look.other.words');
  el.append(
    make('div', 'other', [
      make('p', 'kind', [called === undefined ? kind : `${kind}, ${called}`]),
      make('p', 'note', [size === 0 ? t('look.other.none') : `${bytes(t.locale, size)}. ${why}`]),
    ]),
  );
  return { dispose: () => undefined };
};
