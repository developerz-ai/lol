// What is asked before something goes or moves that nobody can put back with one key.

import type { JSX } from '@solidjs/web';
import type { ChangedFile } from '@web/protocol';
import { untrack } from 'solid-js';
import { Confirm } from '../../parts/sheet';
import { useT } from '../../parts/text';
import type { Names } from '../names';
import { inFolder, shownName } from '../paths';
import type { ReposHere } from '../repos-here';
import type { Deeds } from './deeds';
import { goesWith } from './goes-with';

export type Question =
  | {
      readonly ask: 'delete';
      readonly path: string;
      readonly kind: 'dir' | 'file';
      /** What git said of this file when they were asked. */
      readonly change?: ChangedFile | undefined;
      /** They have said yes once, to one that was another by then. */
      readonly isAgain?: boolean | undefined;
    }
  /** Files of this device whose names are taken in the folder at `path`, each with what has its name. */
  | {
      readonly ask: 'replace';
      readonly path: string;
      readonly files: ReadonlyMap<File, string>;
      readonly isAgain: boolean;
    }
  | { readonly ask: 'move'; readonly path: string; readonly to: string };

export function Questions(props: {
  readonly question: Question;
  readonly deeds: Pick<Deeds, 'drafts'>;
  readonly here: ReposHere;
  readonly names: Names;
  /** The folder on top of the tree: names go from there on. */
  readonly dir: string;
  /** Does it. What it rejects with is said in the question, which stays. */
  readonly onYes: () => Promise<void>;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const { question, deeds, here, names, dir } = untrack(() => ({
    ...{ question: props.question, deeds: props.deeds, here: props.here },
    ...{ names: props.names, dir: props.dir },
  }));
  const name = shownName(question.path);
  const typed = untrack(() => deeds.drafts(question.path)).length;
  const draft = typed === 0 ? '' : ` ${t('tree.ask.draft', { count: typed })}`;
  const again = question.ask !== 'move' && question.isAgain ? `${t('tree.ask.again')} ` : '';
  if (question.ask === 'move') {
    return (
      <Confirm
        title={t('tree.ask.move', { name })}
        action={t('tree.ask.moveIt', { name })}
        onConfirm={() => props.onYes()}
        onClose={props.onClose}
      >
        {t('tree.ask.moveTo', { to: question.to })}
      </Confirm>
    );
  }
  if (question.ask === 'replace') {
    const files = [...question.files.keys()].map((file) => shownName(`/${file.name}`));
    const [first = ''] = files;
    return (
      <Confirm
        title={t('tree.ask.replace', {
          count: files.length,
          name: files.length === 1 ? first : name,
        })}
        action={t('tree.ask.replaceIt')}
        onConfirm={() => props.onYes()}
        onClose={props.onClose}
      >
        {`${files.length === 1 ? '' : `${files.join(', ')}. `}${again}${t('tree.ask.replaced')}`}
      </Confirm>
    );
  }
  // How much goes with it is known by the names of all files, which nobody may have asked for yet.
  names.read();
  const words = (): string => {
    const index = names.index();
    const said = here.around(question.path)?.said;
    const isRepo = said?.repo !== undefined;
    const { change } = question;
    const files = here.files();
    const { count, backed } = goesWith({
      path: question.path,
      kind: question.kind,
      isRepo,
      // Asked a moment ago, it can know more than what is asked every few seconds.
      changed:
        change === undefined || files.has(change.path)
          ? files
          : new Map([...files, [change.path, change] as const]),
      isCut: said?.more === true || said?.why !== undefined,
      names:
        index === undefined || names.isMore()
          ? undefined
          : index.names.map((each) => inFolder(dir, each)),
    });
    const much =
      question.kind === 'file'
        ? ''
        : count === undefined || count === 0
          ? `${t('tree.ask.whole')} `
          : `${t(isRepo ? 'tree.ask.known' : 'tree.ask.files', { count })} `;
    const back = backed === 'some' && question.kind === 'file' ? 'older' : (backed ?? 'unknown');
    return `${again}${much}${t(`tree.ask.${back}`)}${draft}`;
  };
  return (
    <Confirm
      title={t('tree.ask.delete', { name })}
      action={t('tree.ask.deleteIt', { name })}
      onConfirm={() => props.onYes()}
      onClose={props.onClose}
    >
      {words()}
    </Confirm>
  );
}
