// Keeps the fragment of the address over a sign-in. The way to GitHub and back loses it, and it may
// hold a relay's password (a join link), so it waits in this tab and no server ever sees it.

const KEY = 'lol.place';

/** Before leaving for the sign-in page. */
export function keepPlace(): void {
  if (location.hash.length > 1) sessionStorage.setItem(KEY, location.hash);
}

/** Once, after coming back: `#/join/…`, or `null` when nothing was kept. */
export function takePlace(): string | null {
  const place = sessionStorage.getItem(KEY);
  sessionStorage.removeItem(KEY);
  return place;
}
