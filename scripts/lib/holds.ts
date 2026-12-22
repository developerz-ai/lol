// What a run that builds and tests holds until it ends, red, green or interrupted: the lock on each
// build dir it uses, one slot of the machine's queue, and its tests' TMPDIR. bin/test, bin/check
// and bin/soak own one each (`using`).

import { join } from 'node:path';
import { holderNote, type LockWait, lockBuild } from './cmake';
import type { Runner } from './exec';
import { type SlotOptions, takeSlot } from './heavy';
import type { Lock } from './lock';
import type { Steps } from './log';
import { type RunTmp, type RunTmpOptions, runTmp } from './run-tmp';

export interface HoldsOptions {
  readonly script: string;
  readonly root: string;
  readonly run: Runner;
  readonly steps: Steps;
  /** The environment the steps run with: process.env, or a test's. */
  readonly env?: Record<string, string | undefined>;
  readonly wait?: LockWait;
  readonly queue?: Partial<SlotOptions>;
  readonly tmp?: RunTmpOptions;
}

export class Holds implements Disposable {
  private readonly held: Disposable[] = [];
  private tmp: RunTmp | undefined;

  constructor(private readonly o: HoldsOptions) {}

  /**
   * These presets' build dirs are this run's until it ends, then it queues for its slot. Once a
   * run, with every preset it builds and in one order everywhere: a run that holds a slot and
   * waits for a dir whose holder waits for a slot would block the machine.
   */
  async build(...presets: string[]): Promise<void> {
    const { script, root, steps, env = process.env, wait } = this.o;
    const locks: Lock[] = [];
    for (const preset of presets.sort()) {
      const lock = await lockBuild(steps, root, preset, script, { env, ...wait });
      locks.push(lock);
      steps.locks.push(lock);
      this.held.push(lock);
    }
    const slot = await takeSlot({
      label: `${script}${env['LOL_BUILD_SUFFIX'] ?? ''}`,
      env,
      logFile: join(steps.logs, '00-heavy.log'),
      say: (text) => steps.say(text.replace(`${root}/`, '')),
      ...this.o.queue,
    });
    if (slot === undefined) return;
    this.held.push(slot);
    for (const lock of locks) lock.note(holderNote(script, false));
    if (slot.waitedMs >= 1000) steps.note(`queued ${Math.round(slot.waitedMs / 1000)}s`);
  }

  /** The environment of a step that runs tests; the summary line says where TMPDIR is. */
  async testEnv(): Promise<{ TMPDIR: string }> {
    if (this.tmp === undefined) {
      this.tmp = await runTmp(this.o.run, { say: (t) => this.o.steps.say(t), ...this.o.tmp });
      this.held.push(this.tmp);
      this.o.steps.locks.push(this.tmp.lock);
      this.o.steps.note(this.tmp.where);
    }
    return { TMPDIR: this.tmp.path };
  }

  [Symbol.dispose](): void {
    for (const held of this.held.splice(0).reverse()) held[Symbol.dispose]();
  }
}
