// Not built yet.
import { because } from '../errors';
import type { Viewer } from '../viewer';

export const notebook: Viewer = async () => {
  throw because('broken');
};
