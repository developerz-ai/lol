import { expect, test } from '@ultimat3/testing';
import { again } from '../../../../../../../packages/relay/dev/samples/hostile';
import { picture, drawing as svg } from '../../../../../../../packages/relay/dev/samples/make';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { drawing, image } from './image';

/** As a browser that has read it: 960 × 600. */
const decoded = (el: El): void => {
  Object.assign(el, { decode: async () => undefined, naturalWidth: 960, naturalHeight: 600 });
};

const shown = async (viewer = image, file: Uint8Array = picture()) => {
  const at = aStage('/a.png', { '/a.png': file });
  const now = await viewer(at.stage, at.hooks);
  const [img] = at.el.all('img');
  const surface = img?.parent;
  if (img === undefined || surface === undefined) expect.unreachable('no picture');
  return { ...at, shown: now, img, surface };
};

test('a picture is there whole, with its size, and lets go of its bytes', async () => {
  using page = aPage();
  page.onMade = decoded;
  const { shown: it, img, surface, told } = await shown();
  expect([img.alt, told.facts]).toEqual(['a.png', '960 × 600']);
  expect(page.urls.get(String(img.src))?.type).toBe('image/png');
  expect([it.zoom?.value(), surface.dataset.fitted]).toEqual(['42%', 'true']);
  it.dispose();
  expect([page.urls.size, page.watching()]).toEqual([0, 0]);
});

test('larger, smaller, moved and back, by keys and by a press', async () => {
  using page = aPage();
  page.onMade = decoded;
  const { shown: it, img, surface, told } = await shown();
  const { zoom, move } = it;
  zoom?.larger();
  expect([zoom?.value(), surface.dataset.fitted]).toEqual(['63%', 'false']);
  zoom?.smaller();
  expect(surface.dataset.fitted).toBe('true');
  // To its real size, where it was pressed.
  const press = (clientX: number) => {
    surface.fire('pointerdown', { clientX, clientY: 150, pointerId: 1, button: 0 });
    surface.fire('pointerup', { clientX, clientY: 150, pointerId: 1, button: 0 });
  };
  press(300);
  expect(zoom?.value()).toBe('100%');
  const before = img.style.transform;
  move?.(1, 0);
  expect(img.style.transform).not.toBe(before);
  press(200);
  expect(zoom?.value()).toBe('42%');
  for (let step = 0; step < 6; step += 1) zoom?.larger();
  expect(img.style.imageRendering).toBe('pixelated');
  const [changes, scale] = [told.changes, zoom?.value()];
  // One that somebody has made larger stays so in another window; a whole one fits it again.
  surface.clientWidth = 200;
  page.resized();
  expect(zoom?.value()).toBe(scale);
  zoom?.fit();
  expect(zoom?.value()).toBe('21%');
  surface.clientWidth = 400;
  page.resized();
  expect(zoom?.value()).toBe('42%');
  expect(told.changes).toBeGreaterThan(changes);
});

test('a drawing is an address with all of it, which belongs to no page', async () => {
  using page = aPage();
  page.onMade = (el) => void Object.assign(el, { decode: async () => undefined });
  const { shown: it, img, told } = await shown(drawing, svg());
  expect(String(img.src)).toStartWith('data:image/svg+xml;charset=utf-8,%3Csvg');
  // It says no size of its own.
  expect(told.facts).toBe('512 × 512');
  expect(page.urls.size).toBe(0);
  it.dispose();
});

test('a drawing that would stop the page never gets there', async () => {
  using _ = aPage();
  const { stage, hooks, el } = aStage('/a.svg', { '/a.svg': again() });
  const error = await drawing(stage, hooks).catch((thrown: unknown) => thrown);
  expect([toldIn(error).reason, el.children.length]).toEqual(['tooMuch', 0]);
});

test('one of more pixels than a page can hold is not drawn', async () => {
  using page = aPage();
  let drawn = 0;
  const asked = async (naturalWidth: number, naturalHeight: number) => {
    page.onMade = (el) => {
      const decode = async () => {
        drawn += 1;
      };
      Object.assign(el, { decode, naturalWidth, naturalHeight });
    };
    const { stage, hooks } = aStage('/a.png', { '/a.png': picture() });
    const it = await image(stage, hooks).catch(toldIn);
    if ('dispose' in it) it.dispose();
    return [drawn, page.urls.size, ...('reason' in it ? [it.reason, it.vars] : [])];
  };
  const size = { width: '16385', height: '16384' };
  expect(await asked(16_385, 16_384)).toEqual([0, 0, 'manyPixels', size]);
  // The largest photo a phone takes.
  expect(await asked(16_320, 12_240)).toEqual([1, 0]);
});

test('what only is called a picture is not handed to the browser', async () => {
  using page = aPage();
  const reason = async (file: string | Uint8Array) => {
    const { stage, hooks, el } = aStage('/a.png', { '/a.png': file });
    const error = await image(stage, hooks).catch((thrown: unknown) => thrown);
    return [toldIn(error).reason, el.children.length, page.urls.size];
  };
  expect(await reason('<script>1</script>')).toEqual(['broken', 0, 0]);
  page.onMade = (el) => void Object.assign(el, { decode: () => Promise.reject(new RangeError()) });
  expect(await reason(picture().slice(0, 50))).toEqual(['broken', 0, 0]);
});
