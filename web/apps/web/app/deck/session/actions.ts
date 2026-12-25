// What can be done with a task, from its header, its report, its rail and its keys alike.
import { createContext, useContext } from 'solid-js';

export interface Actions {
  /** Clears it for the next task in the same folder. */
  again(): void;
  /** Goes on with work that stopped, or a lol that is gone. */
  goOn(): void;
  stop(): void;
  /** To what only lol's own screen can show. */
  terminal(): void;
  /** Asks first where something would end by it. */
  close(): void;
}

export const ActionsContext = createContext<Actions>();

export const useActions = (): Actions => useContext(ActionsContext);
