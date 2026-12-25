// Who is signed in, as the hub last said it to this browser: `me.uid`, or nothing. The deck asks
// before it draws what the last visit left here, so the next person at the device sees none of it.
// A cookie, because it is the one thing the hub can set before the page runs. It opens nothing:
// the session is another cookie, which no script can read.
export const WHO_COOKIE = '__Host-lol_who';

export const whoIn = (cookies: string): string | undefined => {
  const mine = cookies.split('; ').find((each) => each.startsWith(`${WHO_COOKIE}=`));
  const value = mine?.slice(WHO_COOKIE.length + 1) ?? '';
  try {
    return value === '' ? undefined : decodeURIComponent(value);
  } catch {
    // Not written by the hub.
    return undefined;
  }
};

/** Also without a network. `undefined`: nobody, or nobody knows. */
export const whoIsHere = (): string | undefined => whoIn(document.cookie);
