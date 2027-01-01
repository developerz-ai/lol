import type { JSX } from '@solidjs/web';

/**
 * A text in lines that may be wider than its place, and is scrolled by itself then. The keys reach it
 * for that, so it says what it is.
 */
export function Wide(props: {
  readonly name: string;
  readonly class: string | undefined;
  readonly children: JSX.Element;
}): JSX.Element {
  return (
    // biome-ignore lint/a11y/useSemanticElements: a fieldset is for the fields of a form
    <pre class={props.class} role="group" aria-label={props.name} tabindex="0">
      {props.children}
    </pre>
  );
}
