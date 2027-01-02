// Fields: the name above, an example inside, what it needs to know below, the error in its place.
// List, choice and switch are the kit's. The text field is ours: the kit's `Field` makes the input
// anew when an error comes or goes, and the focus and what was typed are gone with the old one.

import type { JSX } from '@solidjs/web';
import { Icon, Switch as KitSwitch, Radio, SearchableSelect } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconEye } from '@ultimat3/ui/icons/eye';
import { iconEyeOff } from '@ultimat3/ui/icons/eye-off';
import { createSignal, createUniqueId, onSettled, Show } from 'solid-js';
import { IconButton } from './button';
import styles from './field.module.scss';
import { useT } from './text';

interface Named {
  readonly label: string;
  /** Read out, not shown: where what stands around it already names it. */
  readonly bare?: boolean | undefined;
  /** Answers what the name leaves open. */
  readonly hint?: string | undefined;
  /** What is wrong and what to do. */
  readonly error?: string | undefined;
}

/** What the control names as its description, when something stands there. */
const noteOf = (props: Pick<Named, 'hint' | 'error'>, id: string): string | undefined =>
  (props.error ?? props.hint) === undefined ? undefined : `${id}-note`;

const Note = (props: Pick<Named, 'hint' | 'error'> & { readonly id: string }): JSX.Element => (
  <Show when={props.error ?? props.hint}>
    {(note) => (
      <p
        id={`${props.id}-note`}
        class={[styles.note, { [styles.wrong ?? '']: props.error !== undefined }] as string[]}
        role={props.error === undefined ? undefined : 'alert'}
      >
        {note()}
      </p>
    )}
  </Show>
);

const Frame = (
  props: Named & { readonly id: string; readonly children: JSX.Element },
): JSX.Element => (
  <div class={styles.field}>
    <label class={[props.bare === true ? styles.hidden : styles.label] as string[]} for={props.id}>
      {props.label}
    </label>
    {props.children}
    <Note id={props.id} hint={props.hint} error={props.error} />
  </div>
);

export interface TextFieldProps extends Named {
  readonly value: string;
  readonly onInput: (value: string) => void;
  readonly placeholder?: string | undefined;
  /** `secret` has a button that shows it. */
  readonly type?: 'text' | 'url' | 'number' | 'search' | 'secret' | undefined;
  readonly autocomplete?: string | undefined;
  /** A path, a host, a key: in the machine's letters, nothing corrected. */
  readonly machine?: boolean | undefined;
  /** More than one line, this many to begin with. */
  readonly rows?: number | undefined;
  readonly autofocus?: boolean | undefined;
  readonly disabled?: boolean | undefined;
  readonly min?: number | undefined;
  readonly max?: number | undefined;
  /** Enter, in a field of one line. */
  readonly onEnter?: (() => void) | undefined;
}

export function TextField(props: TextFieldProps): JSX.Element {
  const t = useT();
  const id = createUniqueId();
  const [shown, setShown] = createSignal(false);
  let input: HTMLElement | undefined;
  onSettled(() => {
    // `autofocus` works on a page's first paint only.
    if (props.autofocus === true) input?.focus();
  });
  const machine = (): boolean => props.machine === true || props.type === 'secret';
  const kind = (): string => {
    if (props.type === 'secret') return shown() ? 'text' : 'password';
    return props.type ?? 'text';
  };
  return (
    <Frame id={id} label={props.label} bare={props.bare} hint={props.hint} error={props.error}>
      <Show
        when={props.rows}
        fallback={
          <div class={styles.box}>
            <input
              id={id}
              ref={(el) => {
                input = el;
              }}
              class={[styles.input, { [styles.machine ?? '']: machine() }] as string[]}
              type={kind()}
              value={props.value}
              placeholder={props.placeholder}
              autocomplete={props.autocomplete ?? 'off'}
              autocapitalize={machine() ? 'none' : undefined}
              spellcheck={machine() ? 'false' : undefined}
              disabled={props.disabled === true}
              min={props.min}
              max={props.max}
              aria-invalid={props.error === undefined ? undefined : 'true'}
              aria-describedby={noteOf(props, id)}
              onInput={(event) => props.onInput(event.currentTarget.value)}
              onKeyDown={(event) => {
                if (event.key === 'Enter' && !event.isComposing) props.onEnter?.();
              }}
            />
            <Show when={props.type === 'secret'}>
              <IconButton
                small
                icon={shown() ? iconEyeOff : iconEye}
                label={shown() ? t('deck.hide') : t('deck.show')}
                onClick={() => setShown((was) => !was)}
              />
            </Show>
          </div>
        }
      >
        <textarea
          id={id}
          ref={(el) => {
            input = el;
          }}
          class={[styles.input, styles.area, { [styles.machine ?? '']: machine() }] as string[]}
          rows={props.rows}
          value={props.value}
          placeholder={props.placeholder}
          autocapitalize={machine() ? 'none' : undefined}
          spellcheck={machine() ? 'false' : undefined}
          disabled={props.disabled === true}
          aria-invalid={props.error === undefined ? undefined : 'true'}
          aria-describedby={noteOf(props, id)}
          onInput={(event) => props.onInput(event.currentTarget.value)}
        />
      </Show>
    </Frame>
  );
}

export interface Option<V extends string> {
  readonly value: V;
  readonly label: string;
  /** What choosing it means, in a few words. */
  readonly hint?: string | undefined;
}

export interface SelectFieldProps<V extends string> extends Named {
  readonly value: V;
  readonly options: readonly Option<V>[];
  readonly onChange: (value: V) => void;
  readonly disabled?: boolean | undefined;
}

const pick =
  <V extends string>(props: SelectFieldProps<V>) =>
  (event: { readonly currentTarget: { readonly value: string } }): void => {
    const picked = props.options.find((each) => each.value === event.currentTarget.value);
    if (picked !== undefined) props.onChange(picked.value);
  };

/**
 * A press that opens the list selects what stands there, as Tab does: what is typed then looks for
 * another one. The element itself listens, for the kit opens the list at the document.
 */
const writeAnew = (el: HTMLElement): void => {
  el.addEventListener('click', ({ target }) => {
    const field = target as HTMLInputElement;
    if (field.getAttribute('aria-expanded') === 'false') field.select();
  });
};

/** One of many, found by typing a part of it. */
export function SelectField<V extends string>(props: SelectFieldProps<V>): JSX.Element {
  const id = createUniqueId();
  /** What is chosen can leave the list, as a server that goes offline: it stands there until another is. */
  const options = (): readonly Option<V>[] =>
    props.options.some(({ value }) => value === props.value)
      ? props.options
      : [{ value: props.value, label: props.value }, ...props.options];
  return (
    <Frame id={id} label={props.label} bare={props.bare} hint={props.hint} error={props.error}>
      <div class={styles.select} ref={writeAnew}>
        <SearchableSelect
          id={id}
          name={id}
          options={options().map(({ value, label, hint }) => ({
            value,
            label,
            description: hint,
          }))}
          value={props.value}
          disabled={props.disabled}
          required
          aria-invalid={props.error !== undefined}
          aria-describedby={noteOf(props, id)}
          onChange={(value) => pick(props)({ currentTarget: { value } })}
        />
        <Icon glyph={iconChevronDown} />
      </div>
    </Frame>
  );
}

/** One of a few, all in sight. */
export function Choice<V extends string>(props: SelectFieldProps<V>): JSX.Element {
  const id = createUniqueId();
  return (
    <div class={styles.field}>
      <Radio
        appearance="segmented"
        class={props.bare === true ? `${styles.choice} ${styles.bare}` : styles.choice}
        name={id}
        legend={props.label}
        options={props.options.map(({ value, label, hint }) => ({
          value,
          label,
          description: hint,
        }))}
        value={props.value}
        disabled={props.disabled}
        aria-describedby={noteOf(props, id)}
        onChange={pick(props)}
      />
      <Note id={id} hint={props.hint} error={props.error} />
    </div>
  );
}

export interface SwitchProps {
  /** The state it is in when it is on: "Email me when a build fails". */
  readonly label: string;
  readonly hint?: string | undefined;
  readonly checked: boolean;
  readonly disabled?: boolean | undefined;
  readonly onChange: (checked: boolean) => void;
}

export function Switch(props: SwitchProps): JSX.Element {
  const id = createUniqueId();
  return (
    <div class={styles.switch}>
      <KitSwitch
        label={props.label}
        labelPosition="start"
        checked={props.checked}
        disabled={props.disabled}
        aria-describedby={noteOf(props, id)}
        onChange={(event) => {
          const on = event.currentTarget.checked;
          // The browser has ticked it already, and the kit writes only a `checked` that changes: a
          // refusal changes nothing, so the tick would stay. Taken back until it is so.
          event.currentTarget.checked = props.checked;
          props.onChange(on);
        }}
      />
      <Note id={id} hint={props.hint} />
    </div>
  );
}
