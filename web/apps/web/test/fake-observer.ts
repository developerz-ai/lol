// What a browser says of an element coming into sight: at once, or never while `isOff`. A page
// without any takes everything for seen.
export class FakeObserver {
  static isOff = false;
  constructor(private readonly tell: (entries: readonly object[]) => void) {}
  observe(target: unknown): void {
    if (!FakeObserver.isOff) queueMicrotask(() => this.tell([{ target, isIntersecting: true }]));
  }
  unobserve(): void {}
  disconnect(): void {}
}
