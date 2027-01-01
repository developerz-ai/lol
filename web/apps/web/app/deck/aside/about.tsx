// What the right sidebar says: where the repository of what is in front stands, each file that is not
// as in the last commit, and below that what the page knows of its task.

import type { JSX } from '@solidjs/web';
import { filesStrings } from '@web/i18n/files';
import type { ChangedFile, Pr, Session } from '@web/protocol';
import { createEffect, createMemo, Show } from 'solid-js';
import { ChangesList, Lines } from '../git/changes-list';
import { pullOf } from '../git/pull';
import { RepoHead } from '../git/repo-head';
import { type Said, useRepos } from '../git/repos';
import { useNav } from '../nav/nav';
import { Text, useT } from '../parts/text';
import { equal } from '../session/equal';
import { useDeck } from '../store/context';
import styles from './about.module.scss';
import { Part } from './part';

export interface AboutProps {
  readonly front: Session;
  readonly known?: Pr | undefined;
  readonly more?: ((pr: () => Pr | undefined) => JSX.Element) | undefined;
  /** In a sheet, which scrolls. */
  readonly over?: boolean | undefined;
}

export function About(props: AboutProps): JSX.Element {
  return (
    <Text strings={filesStrings}>
      <Inside front={props.front} known={props.known} more={props.more} over={props.over} />
    </Text>
  );
}

const sum = (files: readonly ChangedFile[], what: 'added' | 'removed'): number =>
  files.reduce((all, file) => all + (file[what] ?? 0), 0);

const countOf = ({ files, more }: Said): string | undefined =>
  files.length === 0 ? undefined : `${files.length}${more ? '+' : ''}`;

function Inside(props: AboutProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const repos = useRepos();
  /** It goes along with `cd`, and not with each word a program says. */
  const at = createMemo(() => ({ box: props.front.box, dir: props.front.dir }), { equals: equal });
  createEffect(at, ({ box, dir }) => (dir === '' ? undefined : repos.hold(box, dir)));
  const said = createMemo((): Said | undefined => repos.said(at().box, at().dir));
  /** Something to show: a repository, or what an older relay tells of one without naming it. */
  const has = createMemo((): Said | undefined => {
    const it = said();
    const isEmpty = it?.repo === undefined && it?.why === undefined && it?.files.length === 0;
    return isEmpty ? undefined : it;
  });
  const pr = createMemo(() => pullOf(deck, at().box, said()?.repo, props.known));
  const open = ({ path }: ChangedFile): void => {
    const { box, dir } = at();
    const root = said()?.repo?.root ?? dir;
    nav.open({
      ...{ name: 'files', box, of: props.front.id, dir, side: 'changes' },
      at: { path, kind: 'file', root, isChange: true },
    });
  };
  return (
    <div class={[styles.about, { [styles.over ?? '']: props.over === true }] as string[]}>
      <div class={[styles.top, { [styles.shared ?? '']: props.more !== undefined }] as string[]}>
        <RepoHead box={at().box} said={said()} known={props.known} />
        <Show
          when={has()}
          fallback={
            <Show when={said()}>
              <p class={styles.none}>{t('git.outside')}</p>
            </Show>
          }
        >
          {(it) => (
            <Part
              part="changes"
              name={t('git.label')}
              count={countOf(it())}
              note={<Lines added={sum(it().files, 'added')} removed={sum(it().files, 'removed')} />}
            >
              <div class={styles.changes}>
                <ChangesList box={at().box} said={it()} onOpen={open} />
              </div>
            </Part>
          )}
        </Show>
      </div>
      <Show when={props.more}>{(more) => <div class={styles.more}>{more()(pr)}</div>}</Show>
    </div>
  );
}
