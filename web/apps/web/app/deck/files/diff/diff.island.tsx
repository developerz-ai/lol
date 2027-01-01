// The view of the changes over two texts that are made up, for tests and pictures. No page names
// it, so no visitor loads it.
import { render } from '@solidjs/web';
import { mountOver } from '@ultimat3/render/client';
import { filesStrings } from '@web/i18n/files';
import { createSignal, flush } from 'solid-js';
import { Kit, startKit } from '../../parts/kit';
import { Text } from '../../parts/text';
import { DiffView } from './diff-view';
import { SCENES, type Scene, type SceneName } from './sample';
import { keepSideBySide } from './sides';

export interface DiffProps {
  readonly scene: SceneName;
  readonly label: string;
  /** Somebody has asked for two columns before. */
  readonly isWide?: boolean;
}

/** What a test gets to hold: a hand on the texts, and what the view has asked for. */
export interface DiffHook {
  lolDiff?: {
    /** Before anything is drawn. */
    readonly begin: (held: {
      readonly to: (texts: { readonly was?: string; readonly now?: string }) => void;
      readonly asked: readonly (readonly [what: string, value: string | number])[];
    }) => void;
    /** It is made, and has no size yet. */
    readonly view: (element: HTMLElement) => void;
  };
}

export function mount(el: HTMLElement, props: DiffProps): () => void {
  startKit();
  if (props.isWide === true) keepSideBySide(() => localStorage, true);
  const [texts, setTexts] = createSignal<Scene>(SCENES[props.scene]);
  const asked: [string, string | number][] = [];
  const to = (next: Partial<ReturnType<typeof texts>>): void => {
    setTexts((before) => ({ ...before, ...next }));
    flush();
  };
  const { lolDiff } = globalThis as DiffHook;
  lolDiff?.begin({ to, asked });
  return mountOver(el, (root) =>
    render(
      () => (
        <Text strings={filesStrings}>
          <Kit>
            <div
              style={{
                // The page of a picture has a margin, and is cut off by as much.
                margin: '-0.5rem',
                display: 'flex',
                'inline-size': 'calc(100vw - 1rem)',
                'block-size': '100dvh',
              }}
            >
              <DiffView
                was={texts().was}
                now={texts().now}
                isNew={texts().isNew}
                language="script"
                label={props.label}
                ref={(element) => lolDiff?.view(element)}
                onRevert={(now) => {
                  asked.push(['text', now]);
                  to({ now });
                }}
                onLine={(line) => asked.push(['line', line])}
                onEnd={(way) => asked.push(['end', way])}
              />
            </div>
          </Kit>
        </Text>
      ),
      root,
    ),
  );
}
