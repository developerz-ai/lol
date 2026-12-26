// Signs `gh` in on a box, by a code the member types on GitHub's page, or with the sign-in of
// another box of theirs.
import { refuse } from '../problem';
import common from './scripts/setup/common.sh' with { type: 'text' };
import githubScript from './scripts/setup/github.sh' with { type: 'text' };
import loginScript from './scripts/setup/login.sh' with { type: 'text' };
import type { Outcome } from './setup';
import { outcomeOf } from './setup';
import type { Line } from './ssh/line';

type Runs = Pick<Line, 'run'>;
// The common part closes stdin for all programs of a step; the token comes by it.
const script = `exec 3<&0\n${common}${githubScript}`;
const CODE = /\b([A-Z0-9]{4}-[A-Z0-9]{4})\b/;
const CODE_TIMEOUT_MS = 60_000;
/** gh says some lines. What goes on and on is not gh. */
const MAX_SAID = 64 * 1024;

/** `null` when it is not signed in there. */
export const readToken = async (line: Runs): Promise<string | null> => {
  const ran = await line.run(script, { args: ['token'] });
  const token = ran.out.trim();
  return ran.code === 0 && /^\S{1,500}$/.test(token) ? token : null;
};

/** The `github` step: as it is, or signed in with `token`. */
export const signIn = async (line: Runs, token: string | null): Promise<Outcome> =>
  outcomeOf(
    await line.run(script, {
      args: [token === null ? 'status' : 'copy'],
      ...(token === null ? {} : { input: `${token}\n` }),
      timeoutMs: 3 * 60_000,
    }),
  );

export interface Login {
  readonly url: string;
  readonly code: string;
  /** Whether the member typed it in time. */
  readonly done: Promise<boolean>;
}

/** Starts the sign-in with a code; gh itself waits there until it is typed or runs out. */
export const startLogin = async (line: Pick<Line, 'terminal'>): Promise<Login> => {
  const channel = await line.terminal(loginScript, [], { cols: 200, rows: 24 });
  const code = Promise.withResolvers<string>();
  const done = Promise.withResolvers<boolean>();
  let text = '';
  let answered = 0;
  const giveUp = (): void => {
    text = '';
    code.reject(
      refuse(
        'no_code',
        'gh on the server gave no code.',
        'Try it in a terminal there: gh auth login',
      ),
    );
    channel.close();
  };
  const timer = setTimeout(giveUp, CODE_TIMEOUT_MS);
  let status: number | null = null;
  channel.on('data', (bytes: Buffer) => {
    // biome-ignore lint/suspicious/noControlCharactersInRegex: the colours of a terminal
    text += bytes.toString('utf8').replace(/\x1b\[[\d;?]*[A-Za-z]/g, '');
    if (text.length > MAX_SAID) return giveUp();
    const found = CODE.exec(text)?.[1];
    if (found !== undefined) {
      clearTimeout(timer);
      code.resolve(found);
    }
    // It asks one or two things, by version: whether git may use it, and Enter to open a browser.
    const asks = text.match(/\(Y\/n\)|Press Enter/g)?.length ?? 0;
    for (; answered < asks; answered += 1) channel.write('\r');
  });
  channel.on('exit', (exit: number | null) => {
    status = exit;
  });
  channel.on('error', () => undefined);
  channel.on('close', () => {
    clearTimeout(timer);
    done.resolve(status === 0);
    const last = text.trim().split(/\r?\n/).at(-1) ?? '';
    code.reject(
      refuse(
        'no_code',
        last || 'gh could not start on the server.',
        'Run the setup of the server again.',
      ),
    );
  });
  return { url: 'https://github.com/login/device', code: await code.promise, done: done.promise };
};
