// Where xterm comes from: files of their own, fetched when the first terminal is looked at. The
// stage puts one that draws nothing here.
import { createContext, useContext } from 'solid-js';
import type { Xterm } from './screen';

export type LoadXterm = () => Promise<Xterm>;

/** Never at the top of a module: the server reads these files too, and xterm keeps it from ending. */
const load: LoadXterm = async () => {
  const [{ Terminal }, { FitAddon }, { Unicode11Addon }, { WebLinksAddon }, { WebglAddon }] =
    await Promise.all([
      import('@xterm/xterm'),
      import('@xterm/addon-fit'),
      import('@xterm/addon-unicode11'),
      import('@xterm/addon-web-links'),
      import('@xterm/addon-webgl'),
    ]);
  return { Terminal, FitAddon, Unicode11Addon, WebLinksAddon, WebglAddon };
};

export const XtermSource = createContext<LoadXterm>(load);

export const useXterm = (): LoadXterm => useContext(XtermSource);
