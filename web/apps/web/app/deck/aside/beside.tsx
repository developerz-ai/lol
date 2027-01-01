// A page with the sidebar on its right: what changed in the repository of what is in front, and what
// else the page knows. Where there is no room for it, or it is hidden, the same lies over the page
// when somebody asks for it. What is in it is loaded after the page.

import type { JSX } from '@solidjs/web';
import type { Pr, Session } from '@web/protocol';
import { Loading, Show } from 'solid-js';
import { Apart } from '../nav/apart';
import { useNav } from '../nav/nav';
import { RIGHT, useSide } from '../nav/side';
import { BESIDE, createMedia } from '../parts/media';
import { Sheet } from '../parts/sheet';
import { Splitter } from '../parts/splitter';
import { useT } from '../parts/text';
import { useAbout } from './about-context';
import styles from './beside.module.scss';

/** Whether the sidebar stands beside the page. */
export const useIsBeside = (): (() => boolean) => {
  const side = useSide();
  const fits = createMedia(BESIDE);
  return () => fits() && !side.right.isHidden();
};

export interface BesideProps {
  /** The task or the terminal in front: it is about the folder that one is in. */
  readonly front: Session | undefined;
  /** What it is called when it lies over the page. */
  readonly title: string;
  /** The pull request lol tells of, until the server was asked for that of the branch. */
  readonly known?: Pr | undefined;
  /** Below what changed. It is given the pull request that stands above. */
  readonly more?: ((pr: () => Pr | undefined) => JSX.Element) | undefined;
  readonly children: JSX.Element;
}

export function Beside(props: BesideProps): JSX.Element {
  const t = useT();
  const nav = useNav();
  const { right } = useSide();
  const isBeside = useIsBeside();
  const About = useAbout();
  const width = (): number => right.width() ?? RIGHT.made;
  const Inside = (one: { readonly over?: boolean }): JSX.Element => (
    <Apart instead={<p class={styles.unloaded}>{t('deck.unloaded.title')}</p>}>
      <Loading>
        <Show when={props.front}>
          {(front) => (
            <About front={front()} known={props.known} more={props.more} over={one.over} />
          )}
        </Show>
      </Loading>
    </Apart>
  );
  return (
    <div class={styles.body}>
      <div class={styles.page}>{props.children}</div>
      <Show when={isBeside()}>
        <aside
          class={styles.aside}
          aria-label={t('deck.about.label')}
          style={{ '--aside': `${width()}rem` }}
        >
          <Splitter
            of="end"
            label={t('deck.about.width')}
            value={width()}
            least={RIGHT.least}
            most={RIGHT.most}
            onChange={right.resize}
            onReset={() => right.resize(undefined, true)}
          />
          <Inside />
        </aside>
      </Show>
      <Show when={nav.sheet()?.name === 'about'}>
        <Sheet
          title={props.title}
          onClose={() => {
            // A dialog says that it was shut a turn later: another one may be open by then.
            if (nav.sheet()?.name === 'about') nav.close();
          }}
        >
          <Inside over />
        </Sheet>
      </Show>
    </div>
  );
}
