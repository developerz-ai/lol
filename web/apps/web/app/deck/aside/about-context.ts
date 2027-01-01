// What the right sidebar says is loaded after the page that has it. Its `import()` stands in
// `app.tsx`: named by the pages, whose code it shares, the island build would have two chunks that
// name each other, and refuses that.
import type { JSX } from '@solidjs/web';
import { createContext, useContext } from 'solid-js';
import type { AboutProps } from './about';

export const AboutContext = createContext<(props: AboutProps) => JSX.Element>();

export const useAbout = (): ((props: AboutProps) => JSX.Element) => useContext(AboutContext);
