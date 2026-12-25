// What is typed to a lol from the page: lines, Esc, answers, through the `in` of its link.
import type { LinkInput } from '@web/protocol';
import { refuse } from '../problem';
import type { SeenSession } from './probe';
import common from './scripts/common.sh' with { type: 'text' };
import into from './scripts/into.sh' with { type: 'text' };
import sayScript from './scripts/say.sh' with { type: 'text' };
import type { Ran, RunOptions } from './ssh/line';

/** One line of lol's input: docs/idea/15-contracts.md § 14. */
const MAX_LINE_BYTES = 1024 * 1024;
/** How long a page waits for a lol that takes nothing in. */
const TAKE_S = 15;

export const inputLine = (input: LinkInput): string => {
  const line = JSON.stringify(input);
  if (Buffer.byteLength(line) > MAX_LINE_BYTES) {
    throw refuse('too_long', 'This is too long. Put it in a file and name the file.');
  }
  return line;
};

/** Why a script of the sessions did not do it: the exit codes of session.sh and say.sh. */
export const failed = (ran: Ran): ReturnType<typeof refuse> => {
  if (/no space left/i.test(ran.err)) {
    return refuse('disk_full', 'The disk of the server is full.', 'Free some space on its page.');
  }
  switch (ran.code) {
    case 3:
      return refuse('not_found', 'This session is not there any more.');
    case 4:
      return refuse('no_dir', 'This folder is not on the server.');
    case 5:
      return refuse('no_tmux', 'The server has no tmux.', 'Run the setup of the server again.');
    case 7:
      return refuse(
        'not_taken',
        'lol has not taken this in: other lines wait there already.',
        'Send it again when lol has gone on.',
      );
    case 8:
      return refuse('offline', 'The connection to the server was lost. Send it again.');
    case 9:
      return refuse('not_ready', 'lol is still starting there.', 'Send it again in a moment.');
    case 75:
      return refuse('busy', 'The server is busy with another start. Try again.');
    default:
      return refuse('box_failed', ran.err === '' ? `It ended with ${ran.code}.` : ran.err);
  }
};

export interface TalkEnv {
  /** Throws for one that is not there. */
  find(id: string): SeenSession;
  run(script: string, options: RunOptions): Promise<Ran>;
  poke(): void;
}

export class Talk {
  readonly #env: TalkEnv;
  /** The last thing said to each lol: what is said next waits for it. */
  readonly #last = new Map<string, Promise<unknown>>();

  constructor(env: TalkEnv) {
    this.#env = env;
  }

  forget(id: string): void {
    this.#last.delete(id);
  }

  async #put(id: string, input: LinkInput): Promise<void> {
    const seen = this.#env.find(id);
    if (seen.meta.kind === 'shell') {
      throw refuse('invalid', 'This is a plain terminal: type into it.');
    }
    if (seen.queued) throw refuse('not_started', 'It waits in the queue. Start it first.');
    const gone = () =>
      refuse('not_running', 'lol does not run here any more.', 'Resume it, or start a new one.');
    if (!seen.live) throw gone();
    const line = inputLine(input);
    const before = this.#last.get(seen.id) ?? Promise.resolve();
    const said = before
      .catch(() => undefined)
      .then(() =>
        this.#env.run(common + into + sayScript, {
          args: [seen.id, String(Buffer.byteLength(line)), String(TAKE_S)],
          input: line,
          // Longer than all the waits of the script together: it knows better why.
          timeoutMs: 90_000,
        }),
      );
    this.#last.set(seen.id, said);
    const ran = await said;
    if (ran.code === 3) {
      this.#env.poke();
      throw gone();
    }
    if (ran.code !== 0) throw failed(ran);
  }

  async say(id: string, text: string): Promise<void> {
    if (text.trim() !== '') await this.#put(id, { t: 'line', text });
  }

  async esc(id: string): Promise<void> {
    await this.#put(id, { t: 'esc' });
  }

  async answer(id: string, picks: readonly number[]): Promise<void> {
    const ask = this.#env.find(id).state?.ask;
    if (!ask) throw refuse('no_question', 'It does not wait for an answer any more.');
    const fits = ask.questions.every((question, i) => {
      const pick = picks[i];
      return pick !== undefined && Number.isInteger(pick) && question.options[pick] !== undefined;
    });
    if (!fits || picks.length !== ask.questions.length) {
      throw refuse('invalid', 'Each question needs one of its answers.');
    }
    await this.#put(id, { t: 'answer', picks });
  }

  async reset(id: string): Promise<void> {
    await this.#put(id, { t: 'line', text: '/clear' });
  }
}
