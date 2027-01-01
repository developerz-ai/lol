// What a relay sends the hub to have its member told: `POST /api/notify`.

/** A title of more letters than this is refused. */
export const NOTICE_TITLE_MOST = 120;

/**
 * The header of one that was sent before, and may have reached some of the devices: on those it
 * takes the place of the first and rings no second time. A hub from before does not look at it.
 */
export const NOTICE_AGAIN = 'x-lol-again';
