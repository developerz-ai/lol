// What the list over the field offers while a command is typed: lol's commands, and for those that
// need a word, the words. On its terminal lol opens lists for them; here they are chosen first.

/** Those a page can use: what only the terminal can draw is left out. The most used first. */
export const COMMANDS = [
  { name: 'goal', takes: true },
  { name: 'feature', takes: true },
  { name: 'planx', takes: true },
  { name: 'model', takes: true },
  { name: 'effort', takes: true },
  { name: 'status', takes: false },
  { name: 'usage', takes: false },
  { name: 'compact', takes: false },
  { name: 'clear', takes: false },
  { name: 'init', takes: false },
] as const;

export type CommandName = (typeof COMMANDS)[number]['name'];

/** From lol's own choice up. A model that lacks one says which it takes. */
export const LEVELS = ['auto', 'off', 'low', 'medium', 'high', 'xhigh', 'max'] as const;

export type Level = (typeof LEVELS)[number];

export interface Model {
  readonly ref: string;
  readonly name: string;
}

export type Offer =
  | { readonly is: 'command'; readonly name: CommandName; readonly line: string }
  /** The line is whole with these: taking one sends it. */
  | { readonly is: 'level'; readonly name: Level; readonly line: string }
  | { readonly is: 'model'; readonly name: string; readonly ref: string; readonly line: string };

/** Hundreds of models: whoever looks for one types a part of its name. */
const MOST = 40;

/** The model's name is looked for in the field: the list has to be read. */
export const wantsModels = (text: string): boolean => /^\/model\s/.test(text);

const commandsFor = (typed: string): readonly Offer[] => {
  const starts = COMMANDS.filter(({ name }) => name.startsWith(typed));
  const holds = COMMANDS.filter(({ name }) => !name.startsWith(typed) && name.includes(typed));
  return [...starts, ...holds].map(({ name, takes }) => ({
    is: 'command',
    name,
    line: `/${name}${takes ? ' ' : ''}`,
  }));
};

const modelsFor = (typed: string, models: readonly Model[]): readonly Offer[] => {
  const words = typed.toLowerCase().split(/\s+/);
  const found = models.filter(({ ref, name }) => {
    const all = `${ref} ${name}`.toLowerCase();
    return words.every((word) => all.includes(word));
  });
  return found
    .slice(0, MOST)
    .map(({ ref, name }) => ({ is: 'model', name, ref, line: `/model ${ref}` }));
};

/** Those that fit what is typed; none for a line that is none of these, or is whole already. */
export const offered = (text: string, models: readonly Model[]): readonly Offer[] => {
  const [, command, , rest = ''] = /^\/([\w-]*)(\s+(.*))?$/.exec(text) ?? [];
  if (command === undefined) return [];
  if (!/\s/.test(text)) return commandsFor(command);
  const word = rest.trim();
  const values: readonly Offer[] =
    command === 'effort'
      ? LEVELS.filter((name) => name.startsWith(word)).map((name) => ({
          is: 'level',
          name,
          line: `/effort ${name}`,
        }))
      : command === 'model'
        ? modelsFor(word, models)
        : [];
  return values.some(({ line }) => line === `/${command} ${word}`) ? [] : values;
};

/** A line the page answers itself: lol would open a list on its terminal, or end. */
export type Meant =
  /** It lacks its word. */
  | 'word'
  /** A list only the terminal has. */
  | 'terminal'
  | 'close'
  | 'send';

export const meantBy = (line: string): Meant => {
  if (/^\/(model|effort)$/.test(line)) return 'word';
  if (line === '/resume') return 'terminal';
  return line === '/exit' ? 'close' : 'send';
};
