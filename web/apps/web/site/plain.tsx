// A page with one thing to say: signing in, being offline. `errors/*.html` are drawn like it.
import type { JSX } from '@solidjs/web';
import { Container, Stack } from '@ultimat3/ui';
import './kit/sheets';
import { Mark, type Mood } from './mark';
import styles from './plain.module.scss';

export interface PlainProps {
  readonly title: string;
  readonly mood?: Mood;
  readonly children: JSX.Element;
}

export function Plain(props: PlainProps) {
  return (
    <Container as="main" size="lg" gutter={5} class={styles.page}>
      <Mark class={styles.mark} mood={props.mood ?? 'open'} />
      <Stack gap={6} align="start">
        <h1>{props.title}</h1>
        {props.children}
      </Stack>
    </Container>
  );
}
