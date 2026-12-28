// A picture: all of it in sight, larger by a click, a wheel, two fingers or a key, and moved.

import { make } from '../dom';
import { because } from '../errors';
import type { Shown, Viewer } from '../viewer';
import { type Address, drawingAt, pictureAt } from './address';
import { takeHands } from './hands';
import { fitted, moved, type Place, STEP, zoomed } from './place';

/** Somebody asked for this one: a photo of 200 million pixels is one, and takes most of a gigabyte. */
const MOST = { bytes: 64 * 1024 * 1024, pixels: 256 * 1024 * 1024 };
/** From here on a pixel is seen as a square. */
const SQUARES = 3;
/** Pixels an arrow key moves it. */
const ARROW = 60;
/** A drawing that does not say how large it is. */
const UNSAID = 512;

const showing = async (
  [stage, hooks]: Parameters<Viewer>,
  { src, letGo }: Address,
): Promise<Shown> => {
  const image = make('img', 'picture');
  image.alt = stage.source.name;
  image.draggable = false;
  image.src = src;
  try {
    await image.decode();
  } catch {
    letGo();
    throw because('broken');
  }
  const surface = make('div', 'surface', [image]);
  stage.el.append(surface);
  const picture = {
    width: image.naturalWidth || UNSAID,
    height: image.naturalHeight || UNSAID,
  };
  stage.facts(
    stage.t('look.facts', { width: String(picture.width), height: String(picture.height) }),
  );
  const room = () => ({ width: surface.clientWidth, height: surface.clientHeight });
  let isFitted = true;
  let place: Place = fitted(picture, room());
  image.style.inlineSize = `${picture.width}px`;
  image.style.blockSize = `${picture.height}px`;
  const draw = (next: Place): void => {
    place = next;
    surface.style.setProperty('--scale', String(place.scale));
    isFitted = next.scale === fitted(picture, room()).scale;
    image.style.transform = `translate(-50%, -50%) translate(${place.x}px, ${place.y}px) scale(${place.scale})`;
    image.style.imageRendering = place.scale >= SQUARES ? 'pixelated' : '';
    surface.dataset.fitted = String(isFitted);
    hooks.changed();
  };
  const by = (factor: number, at?: Parameters<typeof zoomed>[4]): void =>
    draw(zoomed(place, factor, picture, room(), at));
  const fit = (): void => draw(fitted(picture, room()));
  const closed = new AbortController();
  takeHands(
    surface,
    {
      move: (way) => draw(moved(place, way, picture)),
      zoom: by,
      // As in a browser: to its real size and back; what is small already goes on from there.
      press: (at) => (isFitted ? by(Math.max(1 / place.scale, 2), at) : fit()),
    },
    closed.signal,
  );
  const watch = new ResizeObserver(() => (isFitted ? fit() : draw(place)));
  watch.observe(surface);
  fit();
  return {
    zoom: {
      larger: () => by(STEP),
      smaller: () => by(1 / STEP),
      fit,
      value: () => stage.percent(place.scale),
    },
    move: (x, y) => draw(moved(place, { x: -x * ARROW, y: -y * ARROW }, picture)),
    dispose: () => {
      closed.abort();
      watch.disconnect();
      letGo();
    },
  };
};

export const image: Viewer = async (stage, hooks) =>
  showing([stage, hooks], await pictureAt(stage.source, MOST, stage.progress));

export const drawing: Viewer = async (stage, hooks) =>
  showing([stage, hooks], await drawingAt(stage.source, stage.progress));
