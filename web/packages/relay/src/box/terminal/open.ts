// Terminals: one of our sessions through tmux's control mode, or somebody's own tmux session as
// `tmux attach` shows it, with their windows, their prefix and their status bar.
import type { TermEnd, Terminal, TermSink } from '../port';
import { type Line, type Pipe, put, STUCK } from '../ssh/line';
import { control } from './control';
import { pace } from './pace';

/** With the code of what ran there, when it has ended by itself, as a last line. */
const OURS = `tmux -u -L lol -C attach-session -t "=$1"
read -r code 2>/dev/null <~/.lol/web/$1/code && echo "%code $code"`;
/** What it ends with when there is no such session; `attach` says 1 for that and for more. */
const NO_SESSION = 3;
const OTHER = `tmux -u has-session -t "=$1" 2>/dev/null
[ $? != 1 ] || exit ${NO_SESSION}
exec tmux -u attach-session -t "=$1"`;

const LOST: TermEnd = {
  why: { code: 'offline', message: 'The connection to the server was lost.' },
};

const GONE: TermEnd = {
  why: { code: 'not_found', message: 'This tmux session is not there any more.' },
};

/** What a terminal can have; a page that is just being laid out says 0. */
const size = (cells: number): number => Math.min(1000, Math.max(2, Math.trunc(cells) || 2));

const later = (fn: () => void, ms: number): (() => void) => {
  const timer = setTimeout(fn, ms);
  return () => clearTimeout(timer);
};

export const openTerminal = async (
  line: Line,
  target: { readonly name: string; readonly ours: boolean },
  cols: number,
  rows: number,
  sink: TermSink,
): Promise<Terminal> => {
  let over = false;
  const end = (how: TermEnd): void => {
    if (over) return;
    over = true;
    sink.end(how);
  };

  if (!target.ours) {
    const channel = await line.terminal(OTHER, [target.name], {
      cols: size(cols),
      rows: size(rows),
    });
    const going = pace({
      pipe: { pause: () => void channel.pause(), resume: () => void channel.resume() },
      later,
    });
    let how: TermEnd = LOST;
    channel.on('data', (bytes: Uint8Array) => {
      if (over) return;
      sink.data(bytes);
      going.sent(bytes.length);
    });
    channel.on('exit', (code: number | null) => {
      how = code === NO_SESSION ? GONE : {};
    });
    channel.on('error', () => undefined);
    channel.on('close', () => {
      going.end();
      end(how);
    });
    return {
      write: (bytes) => {
        if (over || put(channel, bytes)) return;
        going.end();
        end({ why: STUCK });
        channel.close();
      },
      resize: (c, r) => channel.setWindow(size(r), size(c), 0, 0),
      seen: going.seen,
      pause: going.pause,
      resume: going.resume,
      close: () => {
        over = true;
        going.end();
        channel.close();
      },
    };
  }

  let pipe: Pipe | null = null;
  const going = pace({
    pipe: { pause: () => pipe?.pause(), resume: () => pipe?.resume() },
    screen: { pause: () => term.pause(), resume: () => term.resume() },
    later,
  });
  const term = control({
    session: target.name,
    cols: size(cols),
    rows: size(rows),
    send: (command) => {
      if (over || pipe === null || pipe.write(command)) return;
      going.end();
      end({ why: STUCK });
      pipe.close();
    },
    data: (bytes) => {
      if (over) return;
      sink.data(bytes);
      going.sent(bytes.length);
    },
    asked: going.asked,
    answered: going.answered,
    end: (how) => {
      going.end();
      end(how);
      pipe?.close();
    },
  });
  pipe = await line.pipe(OURS, [target.name], {
    data: (bytes) => term.feed(bytes),
    end: (code) => {
      going.end();
      end(code === null ? LOST : {});
    },
    quiet: true, // an empty line would let go of the session
  });
  term.begin();
  const opened = pipe;
  return {
    write: (bytes) => term.write(bytes),
    resize: (c, r) => term.resize(size(c), size(r)),
    seen: going.seen,
    pause: going.pause,
    resume: going.resume,
    close: () => {
      over = true;
      going.end();
      opened.close();
    },
  };
};
