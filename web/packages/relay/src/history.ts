// The last 20 minutes of a box, for its lines on the page. In memory: a restart begins anew.
import type { Millis, Sample, Vitals } from '@web/protocol';

const SPAN = 20 * 60_000;
const POINTS = 120;
const STEP = SPAN / POINTS;

export class History {
  private readonly points: { readonly slot: number; readonly count: number; sample: Sample }[] = [];

  /** A watched box tells every 2 s: what falls into the same ten seconds becomes their mean. */
  add({ at, cpu, mem, net }: Vitals): void {
    const next = { cpu, mem: mem.total > 0 ? (mem.used / mem.total) * 100 : 0, ...net };
    const slot = Math.floor(at / STEP);
    const last = this.points.at(-1);
    if (last === undefined || slot > last.slot) {
      this.points.push({ slot, count: 1, sample: { at, ...next } });
      if (this.points.length > POINTS) this.points.shift();
      return;
    }
    if (slot < last.slot) return; // the clock of the box was set back
    const mean = (old: number, now: number) => old + (now - old) / (last.count + 1);
    const { sample } = last;
    this.points[this.points.length - 1] = {
      slot,
      count: last.count + 1,
      sample: {
        at,
        cpu: mean(sample.cpu, next.cpu),
        mem: mean(sample.mem, next.mem),
        rx: mean(sample.rx, next.rx),
        tx: mean(sample.tx, next.tx),
      },
    };
  }

  /** Counted back from the newest: the clock of a box is its own. */
  list(): readonly Sample[] {
    const newest: Millis = this.points.at(-1)?.sample.at ?? 0;
    return this.points.map(({ sample }) => sample).filter(({ at }) => newest - at < SPAN);
  }
}
