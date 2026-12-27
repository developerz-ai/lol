// Something over the page for one short task: a dialog on a desktop, a sheet from the bottom on a
// phone. Being rendered is being open. The kit draws both, loaded after the page.

import type { JSX } from '@solidjs/web';
import { Loading } from 'solid-js';
import { loadOver, part } from './later';

export interface SheetProps {
  readonly title: string;
  readonly onClose: () => void;
  /** Stays in reach while the content scrolls: the action, last on the right. */
  readonly footer?: JSX.Element | undefined;
  /** For one sentence; a phone does not care. */
  readonly small?: boolean | undefined;
  /** The whole window, for work beside a terminal; what is in it scrolls by itself. */
  readonly wide?: boolean | undefined;
  /** What has the focus first, as a selector: Enter does that. */
  readonly focus?: string | undefined;
  readonly children: JSX.Element;
}

const SheetOver = part(loadOver, 'SheetOver');
const ConfirmOver = part(loadOver, 'ConfirmOver');

export function Sheet(props: SheetProps): JSX.Element {
  return (
    <Loading>
      <SheetOver {...props} />
    </Loading>
  );
}

export interface ConfirmProps {
  /** The question, with the name of the thing. */
  readonly title: string;
  /** What is lost, or stays: one sentence, or two. */
  readonly children: string;
  /** The verb again: "Remove box-1". */
  readonly action: string;
  /**
   * Does it. While it runs the dialog waits and takes no second answer; when it is refused the
   * dialog stays and says why, so do not catch it.
   */
  readonly onConfirm: () => Promise<unknown>;
  readonly onClose: () => void;
}

/** Before something that cannot be taken back. The way out has the focus. */
export function Confirm(props: ConfirmProps): JSX.Element {
  return (
    <Loading>
      <ConfirmOver {...props} />
    </Loading>
  );
}
