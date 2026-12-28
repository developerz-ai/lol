// What a relay sends and the page hands on to be pasted or typed elsewhere. Somebody else may run
// the relay, so each kind is held to its shape before it is shown.

/**
 * No sign that is copied and not seen: control characters (an escape ends a terminal's paste mode,
 * and the rest runs as if it were typed), marks that turn the reading direction, and blanks of no
 * width. New lines and tabs stay; so do the joiners that emoji and Persian are written with.
 */
const UNSEEN =
  // biome-ignore lint/suspicious/noControlCharactersInRegex: these are the ones to take out
  /[\u0000-\u0008\u000b-\u001f\u007f-\u009f\u00ad\u061c\u200b\u200e\u200f\u2028-\u202e\u2060-\u206f\ufeff\u{e0000}-\u{e007f}]/gu;

/** A lone `\r` ends a line as well, or two words would be one; the last sign of a text ends none. */
export const asSeen = (text: string): string =>
  text
    .replaceAll('\r\n', '\n')
    .replace(/\r(?!$)/g, '\n')
    .replace(UNSEEN, '');

/**
 * For a `copy` of what is marked on a page: it is pasted into a shell, too. What has no such sign is
 * copied by the browser, in all its forms, and a field where a file is edited keeps its text as it is.
 */
export const copyAsSeen = (event: ClipboardEvent): void => {
  if ((event.target as Partial<Element> | null)?.localName === 'textarea') return;
  const marked = String(document.getSelection() ?? '');
  const seen = asSeen(marked);
  if (seen === marked || event.defaultPrevented) return;
  event.clipboardData?.setData('text/plain', seen);
  event.preventDefault();
};

/** The code of a sign-in on another device, to be typed there (RFC 8628). */
export const deviceCode = (sent: unknown): string | undefined =>
  typeof sent === 'string' && /^[A-Za-z0-9](?:[A-Za-z0-9 -]{1,30}[A-Za-z0-9])$/.test(sent)
    ? sent
    : undefined;

/** Where a code of GitHub's is typed. Ours, not the relay's: the button beside the code says GitHub. */
export const GITHUB_DEVICE = 'https://github.com/login/device';
