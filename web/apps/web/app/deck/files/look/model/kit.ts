// What the model viewer needs of three.js, by name: whatever is not named here is not in its script.
// Asked for and not imported above, as the server reads every file of the app when it starts.

export const loadKit = async () => {
  const {
    Box3,
    BufferAttribute,
    BufferGeometry,
    Color,
    DirectionalLight,
    DoubleSide,
    Group,
    LineBasicMaterial,
    LineSegments,
    LoadingManager,
    Mesh,
    MeshStandardMaterial,
    NeutralToneMapping,
    PerspectiveCamera,
    PMREMGenerator,
    Points,
    PointsMaterial,
    Scene,
    Sphere,
    Spherical,
    WebGLRenderer,
  } = await import('three');
  const { OrbitControls } = await import('three/examples/jsm/controls/OrbitControls.js');
  const { RoomEnvironment } = await import('three/examples/jsm/environments/RoomEnvironment.js');
  return {
    Box3,
    BufferAttribute,
    BufferGeometry,
    Color,
    DirectionalLight,
    DoubleSide,
    Group,
    LineBasicMaterial,
    LineSegments,
    LoadingManager,
    Mesh,
    MeshStandardMaterial,
    NeutralToneMapping,
    OrbitControls,
    PerspectiveCamera,
    PMREMGenerator,
    Points,
    PointsMaterial,
    RoomEnvironment,
    Scene,
    Sphere,
    Spherical,
    /** Another one in a test, which has no graphics card. */
    rendererFor: (canvas: HTMLCanvasElement) =>
      new WebGLRenderer({ canvas, antialias: true, alpha: true }),
  };
};

export type Kit = Awaited<ReturnType<typeof loadKit>>;
