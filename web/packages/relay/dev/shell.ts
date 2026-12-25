// A scripted terminal: echoes, edits a line, and answers a few commands in colour.
import type { LinkEvent } from '@web/protocol';
import type { Terminal, TermSink } from '../src/box/port';
import type { Lol } from './lol';

const ESC = '\u001b[';
const paint = (code: string, text: string) => `${ESC}${code}m${text}${ESC}0m`;
const green = (text: string) => paint('32', text);
const blue = (text: string) => paint('34;1', text);
const dim = (text: string) => paint('2', text);

const palette = (): string => {
  const cells = (from: number) =>
    Array.from({ length: 8 }, (_, i) => paint(`48;5;${from + i}`, '    ')).join('');
  const ramp = Array.from({ length: 64 }, (_, i) =>
    paint(`48;2;${i * 4};${120};${255 - i * 4}`, ' '),
  ).join('');
  return [cells(0), cells(8), ramp].join('\r\n');
};

/** Holds output while the relay says that the page is slow. */
class Out {
  private held = false;
  private closed = false;
  private readonly waiting: string[] = [];

  constructor(private readonly sink: TermSink) {}

  write(text: string): void {
    if (this.closed) return;
    if (this.held) this.waiting.push(text);
    else this.sink.data(new TextEncoder().encode(text));
  }

  end(): void {
    if (!this.closed) this.sink.end();
    this.closed = true;
  }

  readonly flow = {
    pause: () => {
      this.held = true;
    },
    resume: () => {
      this.held = false;
      for (const text of this.waiting.splice(0)) this.write(text);
    },
    close: () => {
      this.closed = true;
    },
  };
}

/** A key each: an arrow or a function key is a sequence, any other one character. */
const KEYS = new RegExp(`${ESC.replace('[', '\\[')}[\\d;]*[A-Za-z~]|[\\s\\S]`, 'gu');

/** Line editing shared by both terminals: enough for typing, backspace and Ctrl+C. */
const editor = (out: Out, prompt: () => string, entered: (line: string) => void) => {
  let line = '';
  return (bytes: Uint8Array) => {
    for (const key of new TextDecoder().decode(bytes).match(KEYS) ?? []) {
      if (key === '\r') {
        const done = line;
        line = '';
        out.write('\r\n');
        entered(done);
      } else if (key === '\u007f' || key === '\b') {
        if (line !== '') out.write('\b \b');
        line = line.slice(0, -1);
      } else if (key === '\u0003') {
        line = '';
        out.write(`^C\r\n${prompt()}`);
      } else if (key >= ' ' && !key.startsWith('\u001b')) {
        line += key;
        out.write(key);
      }
    }
  };
};

export const shellTerminal = (
  host: string,
  dir: string,
  cols: number,
  rows: number,
  sink: TermSink,
  exited: () => void,
): Terminal => {
  const out = new Out(sink);
  let size = `${cols}x${rows}`;
  const prompt = () => `${green(`dev@${host}`)}:${blue(dir)}$ `;
  const files = ['CHANGELOG.md', 'package.json', 'README.md', blue('src'), blue('tests')];
  const commands: Record<string, (rest: string) => string> = {
    help: () => 'ls  colors  git  size  flood  echo <text>  clear  exit',
    ls: () => files.join('  '),
    colors: palette,
    git: () => `On branch ${green('main')}\r\nnothing to commit, working tree clean`,
    size: () => size,
    echo: (rest) => rest,
    clear: () => `${ESC}2J${ESC}H`,
    flood: () =>
      Array.from({ length: 5_000 }, (_, i) => `${dim(String(i))} ${'·'.repeat(60)}`).join('\r\n'),
  };
  const entered = (line: string) => {
    const [name = '', ...rest] = line.trim().split(/\s+/);
    if (name === 'exit') {
      out.end();
      exited();
      return;
    }
    const command = Object.hasOwn(commands, name) ? commands[name] : undefined;
    const said = command?.(rest.join(' ')) ?? `${name}: command not found`;
    out.write(`${name === '' ? '' : `${said}\r\n`}${prompt()}`);
  };
  out.write(`${dim('A scripted shell. Try: help')}\r\n${prompt()}`);
  return {
    ...out.flow,
    write: editor(out, prompt, entered),
    resize: (nextCols, nextRows) => {
      size = `${nextCols}x${nextRows}`;
    },
    seen: () => {},
  };
};

const asLine = (event: LinkEvent): string | null => {
  switch (event.t) {
    case 'text':
      return event.agent === 'main' ? event.delta.replaceAll('\n', '\r\n') : null;
    case 'say':
      return `\r\n${green('> ')}${event.text}\r\n`;
    case 'tool':
      return `${dim(`  ${event.name} ${Object.values(event.args).join(' ')}`)}\r\n`;
    case 'tool_result':
      return event.ok ? null : `${paint('31', `  ${event.summary}`)}\r\n`;
    case 'ask':
      return event.questions
        .map(
          ({ q, options }) =>
            `\r\n${paint('33;1', q)}\r\n${options.map((o, i) => `  ${i + 1}) ${o}\r\n`).join('')}`,
        )
        .join('');
    case 'done':
      return `\r\n${event.report.replaceAll('\n', '\r\n')}\r\n${green('> ')}`;
    default:
      return null;
  }
};

/** The same lol, as its own terminal shows it. */
export const lolTerminal = (lol: Lol, sink: TermSink): Terminal => {
  const out = new Out(sink);
  out.write(`${blue('lol')} ${dim('scripted')}\r\n`);
  const follow = lol.journal.follow(undefined, {
    events: (_from, _to, events) => {
      const text = events
        .map(asLine)
        .filter((line) => line !== null)
        .join('');
      if (text !== '') out.write(text);
    },
  });
  return {
    pause: () => {
      follow.pause();
      out.flow.pause();
    },
    resume: () => {
      out.flow.resume();
      follow.resume();
    },
    close: () => {
      follow.close();
      out.flow.close();
    },
    write: editor(
      out,
      () => green('> '),
      (line) => {
        if (line.trim() !== '') lol.say(line);
      },
    ),
    resize: () => {},
    seen: () => {},
  };
};
