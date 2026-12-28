// Elements for the viewers that draw without Solid: every text is a text node.
import { styles } from './styles.gen';

type Child = Node | string;

/** `make('div', 'pages', [child])`; the class is one of the viewers' own stylesheet. */
export const make = <K extends keyof HTMLElementTagNameMap>(
  tag: K,
  className?: keyof typeof styles,
  children: readonly Child[] = [],
): HTMLElementTagNameMap[K] => {
  const element = document.createElement(tag);
  if (className !== undefined) element.className = styles[className];
  // One by one: spread, some hundred thousand are more arguments than a call can have.
  for (const child of children) element.append(child);
  return element;
};
