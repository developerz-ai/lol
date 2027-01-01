// What the agent wrote, as it meant it: markdown as elements, every string a text node, so nothing
// in it can become markup. A block that did not change keeps its element while the last one grows.
import type { JSX } from '@solidjs/web';
import { createMemo, For } from 'solid-js';
import { AwayLink } from '../nav/away-link';
import { asSeen } from '../parts/from-relay';
import { useT } from '../parts/text';
import { webPage } from '../parts/web-page';
import { Wide } from '../parts/wide';
import { CopyButton } from './copy-button';
import { equal } from './equal';
import styles from './prose.module.scss';
import { type Blocks, createReader } from './reading';

type Block = Blocks[number];
type Inline = Extract<Block, { kind: 'paragraph' }>['children'][number];

/** A model's `javascript:` or a file's path is text. */
const away = (href: string, children: JSX.Element): JSX.Element =>
  webPage(href) !== undefined ? (
    <AwayLink href={href} class={styles.link}>
      {children}
    </AwayLink>
  ) : (
    children
  );

const inline = (node: Inline): JSX.Element => {
  switch (node.kind) {
    case 'text':
      return node.text;
    case 'code':
      return <code class={styles.code}>{node.text}</code>;
    case 'em':
      return <em>{node.children.map(inline)}</em>;
    case 'strong':
      return <strong>{node.children.map(inline)}</strong>;
    case 'del':
      return <del>{node.children.map(inline)}</del>;
    case 'link':
      return away(node.href, node.children.map(inline));
    case 'image':
      // Loaded, it would tell its host who reads this: a link says as much.
      return away(node.src, node.alt === '' ? node.src : node.alt);
    case 'break':
      return <br />;
  }
};

const Code = (props: { readonly text: string }): JSX.Element => {
  const t = useT();
  return (
    <Wide class={styles.pre} name={t('session.wide.code')}>
      <code>{asSeen(props.text)}</code>
    </Wide>
  );
};

/** It can be wider than the page as well, and has its name for the same. */
const Table = (props: { readonly children: JSX.Element }): JSX.Element => {
  const t = useT();
  return (
    // biome-ignore lint/a11y/useSemanticElements: a fieldset is for the fields of a form
    <div class={styles.table} role="group" aria-label={t('session.wide.table')} tabindex="0">
      <table>{props.children}</table>
    </div>
  );
};

const itemOf = (children: readonly Block[]): JSX.Element => {
  const [only] = children;
  // The one paragraph of a short item is its text.
  if (children.length === 1 && only?.kind === 'paragraph') return only.children.map(inline);
  return children.map(blockOf);
};

const blockOf = (block: Block): JSX.Element => {
  switch (block.kind) {
    case 'heading':
      return block.level < 3 ? (
        <h3 class={styles.heading}>{block.children.map(inline)}</h3>
      ) : (
        <h4 class={styles.heading}>{block.children.map(inline)}</h4>
      );
    case 'paragraph':
      return <p class={styles.lines}>{block.children.map(inline)}</p>;
    case 'code':
      return (
        <div class={styles.block}>
          <Code text={block.text} />
          <span class={styles.copy}>
            <CopyButton text={block.text} />
          </span>
        </div>
      );
    case 'quote':
      return <blockquote class={styles.quote}>{block.children.map(blockOf)}</blockquote>;
    case 'list': {
      const items = block.items.map((item) => (
        <li class={item.checked === null ? undefined : styles.task}>
          {item.checked === null ? null : <input type="checkbox" checked={item.checked} disabled />}
          {itemOf(item.children)}
        </li>
      ));
      return block.ordered ? <ol start={block.start}>{items}</ol> : <ul>{items}</ul>;
    }
    case 'table':
      return (
        <Table>
          <thead>
            <tr>
              {block.head.map((cell, at) => (
                <th scope="col" data-align={block.align[at] ?? undefined}>
                  {cell.map(inline)}
                </th>
              ))}
            </tr>
          </thead>
          <tbody>
            {block.rows.map((row) => (
              <tr>
                {row.map((cell, at) => (
                  <td data-align={block.align[at] ?? undefined}>{cell.map(inline)}</td>
                ))}
              </tr>
            ))}
          </tbody>
        </Table>
      );
    case 'rule':
      return <hr />;
    case 'text':
      return <p class={styles.lines}>{block.text}</p>;
  }
};

export function Prose(props: { readonly text: string }): JSX.Element {
  const read = createReader();
  let last: Blocks = [];
  const blocks = createMemo(() => {
    const next = read(props.text);
    // Only the end of a text that streams in is new; `For` keeps the row of the same object.
    last = next.map((block, at) => {
      const before = last[at];
      return before !== undefined && equal(before, block) ? before : block;
    });
    return last;
  });
  return (
    <div class={styles.prose}>
      <For each={blocks()}>{(block) => <>{blockOf(block)}</>}</For>
    </div>
  );
}
