// A key held down on the key bar comes again and again, as on a keyboard.

const FIRST_MS = 420;
const NEXT_MS = 70;

export interface Held {
  down(): void;
  up(): void;
}

export const holdKey = (
  press: () => void,
  later: (fn: () => void, ms: number) => () => void,
): Held => {
  let off = (): void => {};
  const again = (): void => {
    press();
    off = later(again, NEXT_MS);
  };
  return {
    down() {
      off();
      press();
      off = later(again, FIRST_MS);
    },
    up: () => off(),
  };
};
