// A private key that somebody brings, and its passphrase: the same two fields wherever one is taken.

import type { JSX } from '@solidjs/web';
import type { Input } from '@web/protocol';
import { createSignal } from 'solid-js';
import { TextField } from '../parts/field';
import { useT } from '../parts/text';
import form from './form.module.scss';
import { looksPrivate } from './private-key';

export const createOwnKey = () => {
  const [text, setText] = createSignal('');
  const [passphrase, setPassphrase] = createSignal('');
  /** Set once somebody pressed the button: nobody is told off while typing. */
  const [wrong, setWrong] = createSignal(false);
  return {
    text,
    passphrase,
    setPassphrase,
    wrong,
    write: (value: string): void => {
      setText(value);
      setWrong(false);
    },
    /** Whether it looks like one; when not, the field says so. */
    check: (): boolean => {
      const looks = looksPrivate(text());
      setWrong(!looks);
      return looks;
    },
    input: (): Input<'key.set'> => ({
      privateKey: text(),
      ...(passphrase() === '' ? {} : { passphrase: passphrase() }),
    }),
    clear: (): void => {
      setText('');
      setPassphrase('');
    },
  };
};

export function OwnKey(props: {
  readonly of: ReturnType<typeof createOwnKey>;
  readonly rows: number;
  readonly autofocus?: boolean | undefined;
  readonly onEnter?: (() => void) | undefined;
}): JSX.Element {
  const t = useT();
  return (
    <>
      <p class={form.words}>{t('setup.key.bringWords')}</p>
      <TextField
        autofocus={props.autofocus}
        label={t('setup.key.private')}
        machine
        rows={props.rows}
        value={props.of.text()}
        placeholder={t('setup.key.privateExample')}
        error={props.of.wrong() ? t('setup.key.notPrivate') : undefined}
        onInput={props.of.write}
      />
      <TextField
        label={t('setup.key.passphrase')}
        hint={t('setup.key.passphraseHint')}
        type="secret"
        value={props.of.passphrase()}
        onInput={props.of.setPassphrase}
        onEnter={props.onEnter}
      />
    </>
  );
}
