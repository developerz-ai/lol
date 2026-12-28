// The last that is done to a text before it is shown. What is decoded, cut out or put together after it
// can hold again what it took out: an escape, which ends the paste mode of a terminal, and what comes
// after it runs as if it were typed.
import { asSeen } from '../../../parts/from-relay';

/** Half of a letter. Two of them, each in a text of its own, are one again when both are copied. */
const HALF = /\p{Surrogate}/gu;

export const clean = (text: string): string => asSeen(text.replace(HALF, '\ufffd'));
