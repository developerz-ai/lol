// A 3D model: turned with a mouse, a finger or the arrow keys, nearer with a wheel or two fingers.
import type { Object3D } from 'three';
import { count } from '../../../parts/format';
import { make } from '../dom';
import { because } from '../errors';
import type { Shown, Stage, Viewer } from '../viewer';
import { loadBeside, ownOnly, readGltf } from './gltf';
import { type Kit, loadKit } from './kit';
import type { Format } from './parse';
import { objectOf, partsIn, type View, viewOf } from './show';

const MOST = 128 * 1024 * 1024;
const STEP = 1.25;

const isParsed = (ending: string): ending is Format => /^(?:stl|obj|ply)$/.test(ending);

const gltfOf = async (kit: Kit, { source, progress }: Stage): Promise<Object3D> => {
  const [{ GLTFLoader }, { MeshoptDecoder }, bytes] = await Promise.all([
    import('three/examples/jsm/loaders/GLTFLoader.js'),
    import('three/examples/jsm/libs/meshopt_decoder.module.js'),
    source.whole(MOST, progress),
  ]);
  using beside = await loadBeside(readGltf(bytes), source);
  const manager = new kit.LoadingManager();
  manager.setURLModifier(ownOnly);
  const loader = new GLTFLoader(manager);
  // Asked for what it adds when the file is read, and before anything in it is loaded.
  loader.register(({ json }) => {
    beside.into(json);
    return { name: 'beside' };
  });
  loader.setMeshoptDecoder(MeshoptDecoder);
  const { scene } = await loader.parseAsync(bytes.buffer, '');
  return scene;
};

/** A script of its own, as it is loaded a second time as a worker. */
const parsed = async (kit: Kit, stage: Stage, format: Format): Promise<Object3D> => {
  const { source, still, progress } = stage;
  const [{ parseAside }, bytes] = await still(
    Promise.all([import('./parse'), source.whole(MOST, progress)]),
  );
  return objectOf(kit, await parseAside(format, bytes.buffer, still));
};

const drawn = async (
  [stage, hooks]: Parameters<Viewer>,
  kits: () => Promise<Kit>,
): Promise<Shown> => {
  const { source, still, t } = stage;
  const ending = source.name.slice(source.name.lastIndexOf('.') + 1).toLowerCase();
  const kit = await still(kits());
  const object = await still(isParsed(ending) ? parsed(kit, stage, ending) : gltfOf(kit, stage));
  const canvas = make('canvas', 'solid');
  stage.el.append(canvas);
  let view: View;
  try {
    view = viewOf({
      kit,
      canvas,
      object,
      isUpright: ending === 'stl',
      changed: hooks.changed,
      lost: () => stage.fail(because('noGraphics')),
    });
  } catch {
    throw because('noGraphics');
  }
  const { triangles, points } = partsIn(object);
  stage.facts(
    triangles === 0 && points > 0
      ? t('look.points', { many: count(t.locale, points) })
      : t('look.triangles', { many: count(t.locale, triangles) }),
  );
  const watch = new ResizeObserver(() => view.size(canvas.clientWidth, canvas.clientHeight));
  watch.observe(canvas);
  view.size(canvas.clientWidth, canvas.clientHeight);
  return {
    zoom: {
      larger: () => view.zoom(STEP),
      smaller: () => view.zoom(1 / STEP),
      fit: view.fit,
      value: () => stage.percent(view.scale()),
    },
    move: view.turn,
    dispose: () => {
      watch.disconnect();
      view.dispose();
    },
  };
};

/** With another kit in a test, which has no graphics card. */
export const modelBy =
  (kits: () => Promise<Kit>): Viewer =>
  (...given) =>
    drawn(given, kits);

export const model = modelBy(loadKit);
