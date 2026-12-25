// The `events.jsonl` of a scripted session: lines with their byte offsets, and who follows them.
import type { LinkEvent, TodoItem } from '@web/protocol';
import type { EventSink, Follow } from '../src/box/port';

type OmitAt<T> = T extends unknown ? Omit<T, 'at'> : never;
/** An event as the script writes it; the journal adds the time. */
export type Told = OmitAt<LinkEvent>;

interface Line {
  readonly from: number;
  readonly to: number;
  readonly event: LinkEvent;
}

const LAST = 300;
const PAGE = 200;

export class Journal {
  private readonly lines: Line[] = [];
  private readonly followers = new Set<() => void>();

  get size(): number {
    return this.lines.at(-1)?.to ?? 0;
  }

  get events(): readonly LinkEvent[] {
    return this.lines.map((line) => line.event);
  }

  add(told: Told, at = Date.now()): void {
    const event = { ...told, at } as LinkEvent;
    const from = this.size;
    this.lines.push({ from, to: from + Buffer.byteLength(JSON.stringify(event)) + 1, event });
    for (const next of this.followers) next();
  }

  private todoBefore(index: number): readonly TodoItem[] {
    for (let at = index - 1; at >= 0; at -= 1) {
      const event = this.lines[at]?.event;
      if (event?.t === 'todo') return event.items;
    }
    return [];
  }

  follow(from: number | undefined, sink: EventSink): Follow {
    const found = this.lines.findIndex((line) => line.from >= (from ?? 0));
    const start = found === -1 ? this.lines.length : found;
    let index = from === undefined ? Math.max(0, this.lines.length - LAST) : start;
    let held = false;
    let closed = false;
    const next = () => {
      if (held || closed) return;
      const some = this.lines.slice(index, index + PAGE);
      const [first, last] = [some[0], some.at(-1)];
      if (first === undefined || last === undefined) return;
      index += some.length;
      sink.events(
        first.from,
        last.to,
        some.map((line) => line.event),
      );
      next();
    };
    const follow: Follow = {
      from: this.lines[index]?.from ?? this.size,
      todo: this.todoBefore(index),
      pause: () => {
        held = true;
      },
      resume: () => {
        held = false;
        next();
      },
      close: () => {
        closed = true;
        this.followers.delete(next);
      },
    };
    this.followers.add(next);
    queueMicrotask(next);
    return follow;
  }

  earlier(before: number): { readonly from: number; readonly events: readonly LinkEvent[] } {
    const older = this.lines.filter((line) => line.to <= before).slice(-PAGE);
    return { from: older[0]?.from ?? 0, events: older.map((line) => line.event) };
  }
}
