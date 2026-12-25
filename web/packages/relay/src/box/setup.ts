// The setup of a box, step by step. Each step is a script that is safe to run again.
import type { StepId } from '@web/protocol';
import common from './scripts/setup/common.sh' with { type: 'text' };
import lolScript from './scripts/setup/lol.sh' with { type: 'text' };
import memoryScript from './scripts/setup/memory.sh' with { type: 'text' };
import systemScript from './scripts/setup/system.sh' with { type: 'text' };
import type { Line, Ran } from './ssh/line';

export const INSTALLER = 'https://developerz-ai.github.io/lol/install.sh';
/** The first lol that has the link (docs/idea/15-contracts.md § 14). */
export const OLDEST_LOL = '1.10.0';

export interface Outcome {
  readonly state: 'done' | 'skipped' | 'failed';
  readonly detail: string;
}

const SKIPPED = 10;
const MAX_DETAIL = 500;

export const outcomeOf = ({ code, out, err }: Ran): Outcome => ({
  state: code === 0 ? 'done' : code === SKIPPED ? 'skipped' : 'failed',
  // With every change of the box it goes to each page: a line, whatever is said there.
  detail: (
    out.trim().split('\n').at(-1) ||
    err.split('\n').at(-1) ||
    `It ended with ${code}.`
  ).slice(0, MAX_DETAIL),
});

/** A step that is one script. The others need something of the relay: a key, providers, a token. */
export type ScriptStep = Extract<StepId, 'system' | 'memory' | 'lol' | 'workspace'>;

const SCRIPTS: Readonly<Record<ScriptStep, string>> = {
  system: systemScript,
  memory: memoryScript,
  lol: lolScript,
  workspace:
    'mkdir -p "$HOME/workspace" && echo "~/workspace" || fail "~/workspace could not be made"',
};

export const runStep = async (
  line: Pick<Line, 'run'>,
  step: ScriptStep,
  installer = INSTALLER,
): Promise<Outcome> =>
  outcomeOf(
    await line.run(`${common}${SCRIPTS[step]}`, {
      args: step === 'lol' ? [installer, OLDEST_LOL] : [],
      timeoutMs: 20 * 60_000,
    }),
  );
