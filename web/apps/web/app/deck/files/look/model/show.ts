// A model on the graphics card: in light that shows its form, turned and moved by hand. It is drawn
// when something about it changes and not all the time.
import type { BufferAttribute, Group, Material, Mesh, Object3D, Spherical, Texture } from 'three';
import type { Kit } from './kit';
import type { Shape } from './parse';

/** Grey, as what comes without a colour is. */
const PLAIN = 0.42;
const VIEW = 40;
/** From where one looks first: a little from above and from the side. */
const FROM = [0.7, 0.5, 1] as const;
const TURN = Math.PI / 12;
const SHARPEST = 2;

export const objectOf = (kit: Kit, shapes: readonly Shape[]): Group => {
  const { BufferGeometry, Color, DoubleSide, Group, LineBasicMaterial } = kit;
  const { LineSegments, Mesh, MeshStandardMaterial, Points, PointsMaterial } = kit;
  const numbersOf = (list: Shape['position'], size: number): BufferAttribute =>
    new kit.BufferAttribute(list, size);
  const group = new Group();
  for (const { is, position, normal, color, index } of shapes) {
    const geometry = new BufferGeometry();
    geometry.setAttribute('position', numbersOf(position, 3));
    if (normal !== undefined) geometry.setAttribute('normal', numbersOf(normal, 3));
    if (color !== undefined) geometry.setAttribute('color', numbersOf(color, 3));
    if (index !== undefined) geometry.setIndex(numbersOf(index, 1));
    const vertexColors = color !== undefined;
    const look = { color: new Color().setScalar(vertexColors ? 1 : PLAIN), vertexColors };
    if (is === 'mesh') {
      // Its inside too: a scan has holes.
      const material = new MeshStandardMaterial({ ...look, roughness: 0.65, side: DoubleSide });
      group.add(new Mesh(geometry, material));
    } else if (is === 'lines') group.add(new LineSegments(geometry, new LineBasicMaterial(look)));
    else {
      const material = new PointsMaterial({ ...look, size: SHARPEST, sizeAttenuation: false });
      group.add(new Points(geometry, material));
    }
  }
  return group;
};

/** What it is made of. */
export const partsIn = (
  object: Object3D,
): { readonly triangles: number; readonly points: number } => {
  let [triangles, points] = [0, 0];
  object.traverse((one) => {
    const { type, geometry } = one as Partial<Mesh>;
    const count = geometry?.index?.count ?? geometry?.getAttribute('position')?.count ?? 0;
    if (type === 'Points') points += count;
    else if ((one as Partial<Mesh>).isMesh) triangles += Math.floor(count / 3);
  });
  return { triangles, points };
};

const materialsOf = (one: Object3D): readonly Material[] => {
  const { material } = one as Mesh;
  if (material === undefined) return [];
  return Array.isArray(material) ? material : [material];
};

/** What the card holds for it is not collected by itself. */
export const letGo = (object: Object3D): void => {
  object.traverse((one) => {
    (one as Mesh).geometry?.dispose();
    for (const material of materialsOf(one)) {
      for (const value of Object.values(material)) {
        if ((value as Partial<Texture> | null)?.isTexture) (value as Texture).dispose();
      }
      material.dispose();
    }
  });
};

export interface View {
  /** Around it, by steps. */
  turn(x: number, y: number): void;
  /** Nearer or farther; 1 is where `fit` puts it. */
  zoom(by: number): void;
  fit(): void;
  scale(): number;
  size(width: number, height: number): void;
  dispose(): void;
}

export interface ViewInput {
  readonly kit: Kit;
  readonly canvas: HTMLCanvasElement;
  readonly object: Object3D;
  /** Its up is the third axis, as in files for a printer. */
  readonly isUpright: boolean;
  readonly changed: () => void;
  readonly lost: () => void;
}

/**
 * A page may have few of these at once, and one is enough: the last one goes when a new one comes, and
 * is told that the card is no longer its.
 */
let alive: { readonly retire: () => void } | undefined;

export const viewOf = (input: ViewInput): View => {
  alive?.retire();
  const { kit, canvas, object } = input;
  const { Box3, DirectionalLight, Group, OrbitControls, PerspectiveCamera, PMREMGenerator } = kit;
  const { RoomEnvironment, Scene, Sphere } = kit;
  const renderer = kit.rendererFor(canvas);
  renderer.toneMapping = kit.NeutralToneMapping;
  const scene = new Scene();
  const rooms = new PMREMGenerator(renderer);
  const room = rooms.fromScene(new RoomEnvironment());
  scene.environment = room.texture;
  scene.environmentIntensity = 0.45;
  if (input.isUpright) object.rotation.x = -Math.PI / 2;
  const holder = new Group();
  holder.add(object);
  const { center, radius } = new Box3().setFromObject(holder).getBoundingSphere(new Sphere());
  const large = radius > 0 ? radius : 1;
  holder.position.copy(center).negate();
  scene.add(holder);
  const camera = new PerspectiveCamera(VIEW, 1, large / 100, large * 100);
  // Goes along with who looks, so that no side is dark.
  const lamp = new DirectionalLight(undefined, 1.3);
  lamp.position.set(-0.5, 1, 1);
  camera.add(lamp);
  scene.add(camera);
  const controls = new OrbitControls(camera, canvas);
  controls.minDistance = large / 20;
  controls.maxDistance = large * 40;
  controls.zoomToCursor = true;

  const away = (): number => {
    const half = (VIEW / 2) * (Math.PI / 180);
    // The narrower side of the window counts.
    return large / Math.sin(Math.atan(Math.tan(half) * Math.min(1, camera.aspect)));
  };
  const draw = (): void => {
    renderer.render(scene, camera);
    input.changed();
  };
  const fit = (): void => {
    controls.target.set(0, 0, 0);
    camera.position.set(...FROM).setLength(away());
    // Says itself that something changed, if it did.
    if (!controls.update()) draw();
  };
  const moved = (change: (spot: Spherical) => void): void => {
    const spot = new kit.Spherical().setFromVector3(camera.position.clone().sub(controls.target));
    change(spot);
    spot.makeSafe();
    camera.position.setFromSpherical(spot).add(controls.target);
    if (!controls.update()) draw();
  };
  const lost = (event: Event): void => {
    event.preventDefault();
    input.lost();
  };
  controls.addEventListener('change', draw);
  canvas.addEventListener('webglcontextlost', lost);
  let isFitted = true;
  controls.addEventListener('start', () => {
    isFitted = false;
  });
  const dispose = (): void => {
    if (alive !== mine) return;
    alive = undefined;
    canvas.removeEventListener('webglcontextlost', lost);
    controls.dispose();
    letGo(object);
    room.dispose();
    rooms.dispose();
    renderer.dispose();
    renderer.forceContextLoss();
  };
  const mine = {
    retire: () => {
      dispose();
      input.lost();
    },
  };
  alive = mine;
  return {
    turn: (x, y) => {
      isFitted = false;
      moved((spot) => {
        spot.theta += x * TURN;
        spot.phi += y * TURN;
      });
    },
    zoom: (by) => {
      isFitted = false;
      moved((spot) => {
        spot.radius = Math.min(
          controls.maxDistance,
          Math.max(controls.minDistance, spot.radius / by),
        );
      });
    },
    fit: () => {
      isFitted = true;
      fit();
    },
    scale: () => away() / camera.position.distanceTo(controls.target),
    size: (width, height) => {
      if (width === 0 || height === 0) return;
      renderer.setPixelRatio(Math.min(SHARPEST, devicePixelRatio));
      renderer.setSize(width, height, false);
      camera.aspect = width / height;
      camera.updateProjectionMatrix();
      if (isFitted) fit();
      else draw();
    },
    dispose,
  };
};
