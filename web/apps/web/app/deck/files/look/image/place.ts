// Where a picture stands in its window: how large, and how far from the middle. Numbers only.

export interface Size {
  readonly width: number;
  readonly height: number;
}
export interface Spot {
  readonly x: number;
  readonly y: number;
}
/** Of the middle of the picture from the middle of the window; `scale` 1 is a pixel for a pixel. */
export interface Place extends Spot {
  readonly scale: number;
}

/** Of what is in sight at first: a small one is not blown up. */
export const fitted = (picture: Size, room: Size): Place => ({
  x: 0,
  y: 0,
  scale: Math.min(1, room.width / picture.width, room.height / picture.height) || 1,
});

const LARGEST = 32;
/** One step of a button or a key. */
export const STEP = 1.5;

/** Not out of the window: an edge of the picture is never past the middle. */
const kept = (place: Place, picture: Size): Place => {
  const half = (side: number) => (side * place.scale) / 2;
  const within = (value: number, most: number) => Math.min(most, Math.max(-most, value));
  return {
    scale: place.scale,
    x: within(place.x, half(picture.width)),
    y: within(place.y, half(picture.height)),
  };
};

/** Larger or smaller `by` so much; what is at `at`, from the middle of the window, stays there. */
export const zoomed = (
  place: Place,
  by: number,
  picture: Size,
  room: Size,
  at: Spot = { x: 0, y: 0 },
): Place => {
  const least = fitted(picture, room).scale;
  const scale = Math.min(LARGEST, Math.max(least, place.scale * by));
  const grown = scale / place.scale;
  if (scale === least) return { x: 0, y: 0, scale };
  return kept(
    { scale, x: at.x - (at.x - place.x) * grown, y: at.y - (at.y - place.y) * grown },
    picture,
  );
};

export const moved = (place: Place, by: Spot, picture: Size): Place =>
  kept({ ...place, x: place.x + by.x, y: place.y + by.y }, picture);
