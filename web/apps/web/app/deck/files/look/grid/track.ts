// Where one is in all the rows. Together a million of them are taller than a browser lets anything
// be: Firefox ends at 17 million pixels, Chrome and Safari at 33. So the box that is scrolled is
// shorter then. A wheel, a finger or a key still moves the rows as far as it says; only the bar, one
// pixel of which is some hundred rows, counts as a share of all.

/** Of the box. Half of what the strictest browser takes. */
export const MOST_TALL = 8_000_000;
/** So near to both ends a place in the box is the same in the rows, or nobody would reach the ends. */
const END = 100_000;
/** More than is drawn above and below what is in sight. */
const NEAR = 2_000;

export class Track {
  /** The first pixel of the rows in sight. */
  top = 0;
  /** Where the box was scrolled to, when `top` was found. */
  place = 0;
  /** How tall the box is. */
  readonly box: number;
  readonly #lastTop: number;
  readonly #lastPlace: number;

  /** `whole`: all rows; `view`: as much as is in sight. In pixels. */
  constructor(
    readonly whole: number,
    readonly view: number,
  ) {
    this.box = Math.min(whole, MOST_TALL);
    this.#lastTop = Math.max(0, whole - view);
    this.#lastPlace = Math.max(0, this.box - view);
  }

  get isShort(): boolean {
    return this.box < this.whole;
  }

  /** How many pixels of the rows are one of the box, away from its ends. */
  get #share(): number {
    return (this.#lastTop - 2 * END) / (this.#lastPlace - 2 * END);
  }

  #placeOf(top: number): number {
    if (!this.isShort || top <= END) return top;
    const left = this.#lastTop - top;
    return left <= END ? this.#lastPlace - left : END + (top - END) / this.#share;
  }

  #topOf(place: number): number {
    if (!this.isShort || place <= END) return place;
    const left = this.#lastPlace - place;
    return left <= END ? this.#lastTop - left : END + (place - END) * this.#share;
  }

  /** The box was scrolled to here, by whatever. */
  scrolled(to: number): void {
    // Past its ends a phone lets it swing.
    const place = Math.min(this.#lastPlace, Math.max(0, to));
    const by = place - this.place;
    // The bar moves by half a pixel at least, which is this much of the box.
    const isStep = this.isShort && Math.abs(by) < this.box / this.view / 2;
    this.place = place;
    this.top = isStep ? Math.min(this.#lastTop, Math.max(0, this.top + by)) : this.#topOf(place);
  }

  /** Answers where the box has to be scrolled to, so that this pixel of the rows is the first one. */
  go(top: number): number {
    this.top = Math.min(this.#lastTop, Math.max(0, top));
    this.place = this.#placeOf(this.top);
    return this.place;
  }

  /** After many steps the box is somewhere else than the rows are, and would end before they do. */
  get isNearFalseEnd(): boolean {
    const near = NEAR + 4 * this.view;
    const left = this.#lastPlace - this.place;
    return (
      // A browser rounds where it scrolls to.
      (this.place < near && this.top > this.place + 1) ||
      (left < near && this.#lastTop - this.top > left + 1)
    );
  }
}
