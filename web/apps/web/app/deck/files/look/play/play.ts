// Video and sound in the browser's own player. It reads what it plays and what it is moved to, through
// the service worker; where there is none, a file that is not large is loaded whole.
import { duration } from '../../../parts/format';
import { make } from '../dom';
import { because } from '../errors';
import type { Stage, Viewer } from '../viewer';
import { canStream, feed } from './feed';

/** Without the worker: all of it in memory. */
const MOST = 128 * 1024 * 1024;
/** Seconds of an arrow key, and the share of the loudness. */
const SKIP = 5;
const LOUDER = 0.1;

const TYPES: Readonly<Record<string, string>> = {
  mp4: 'video/mp4',
  m4v: 'video/mp4',
  // What is in one is most often what an MP4 has, and by its own name no browser tries.
  mov: 'video/mp4',
  webm: 'video/webm',
  ogv: 'video/ogg',
  mp3: 'audio/mpeg',
  wav: 'audio/wav',
  ogg: 'audio/ogg',
  oga: 'audio/ogg',
  opus: 'audio/ogg',
  m4a: 'audio/mp4',
  aac: 'audio/aac',
  flac: 'audio/flac',
};

const addressOf = async (stage: Stage, type: string): Promise<readonly [string, () => void]> => {
  const { source, signal } = stage;
  const { serviceWorker } = navigator;
  if (await canStream(serviceWorker)) {
    const { address, stop } = feed(serviceWorker, source, type, (error) => {
      if (!signal.aborted) stage.fail(error);
    });
    return [address, stop];
  }
  const url = URL.createObjectURL(await source.blob(MOST, type, stage.progress));
  return [url, () => URL.revokeObjectURL(url)];
};

const playing =
  (tag: 'video' | 'audio'): Viewer =>
  async (stage) => {
    const { source, t } = stage;
    const ending = source.name.slice(source.name.lastIndexOf('.') + 1).toLowerCase();
    const [address, letGo] = await addressOf(stage, TYPES[ending] ?? '');
    const player = make(tag, tag);
    player.controls = true;
    player.preload = 'metadata';
    player.setAttribute('playsinline', '');
    player.setAttribute('aria-label', source.name);
    const stop = (): void => {
      player.pause();
      // Else the browser goes on loading, and keeps its decoder.
      player.removeAttribute('src');
      player.load();
      letGo();
    };
    const known = new Promise<void>((resolve, reject) => {
      player.onloadedmetadata = () => resolve();
      player.onerror = () => reject(because('notPlayed'));
      stage.signal.addEventListener('abort', () => reject(stage.signal.reason), { once: true });
    });
    player.src = address;
    stage.el.append(player);
    try {
      await known;
    } catch (error) {
      stop();
      throw error;
    }
    const isFilm = player instanceof HTMLVideoElement && player.videoWidth > 0;
    const long = Number.isFinite(player.duration) ? duration(t.locale, player.duration) : '';
    const size = isFilm
      ? t('look.facts', { width: String(player.videoWidth), height: String(player.videoHeight) })
      : '';
    stage.facts([size, long].filter(Boolean).join(' · '));
    player.onerror = () => stage.fail(because('notPlayed'));
    return {
      move: (x, y) => {
        if (x !== 0) player.currentTime = Math.max(0, player.currentTime + x * SKIP);
        else player.volume = Math.min(1, Math.max(0, player.volume - y * LOUDER));
      },
      press: () => void (player.paused ? player.play().catch(stage.fail) : player.pause()),
      dispose: () => {
        player.onerror = null;
        stop();
      },
    };
  };

export const film = playing('video');
export const sound = playing('audio');
