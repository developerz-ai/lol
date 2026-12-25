import { expect, test } from 'bun:test';
import type { Problem } from '@web/protocol';
import { control, MOST, unescaped } from './control';

const encoder = new TextEncoder();
const decoder = new TextDecoder();

/** A tmux that answers what it is told to, and nothing by itself. */
const stage = () => {
  const lines: string[] = [];
  let text = '';
  let ends = 0;
  let number = 100;
  const typed: string[] = [];
  const reasons: (Problem['code'] | undefined)[] = [];
  const term = control({
    session: "a'b",
    cols: 80,
    rows: 24,
    send: (line) => void lines.push(line),
    data: (bytes) => {
      text += decoder.decode(bytes);
    },
    asked: () => void typed.push('asked'),
    answered: () => void typed.push(`answered after ${text.length}`),
    end: ({ why }) => {
      ends += 1;
      reasons.push(why?.code);
    },
  });
  const say = (line: string): void => term.feed(encoder.encode(`${line}\n`));
  const answer = (...answers: readonly string[]): void => {
    for (const each of answers) {
      number += 1;
      say(`%begin 1 ${number} 1`);
      if (each !== '') say(each);
      say(`%end 1 ${number} 1`);
    }
  };
  return {
    term,
    lines,
    typed,
    reasons,
    say,
    answer,
    type: (keys: string) => term.write(encoder.encode(keys)),
    text: () => text,
    ends: () => ends,
    /** Attached, with this state and these screens. */
    begin(state: string, history: string, saved: string, screen: string) {
      answer('');
      // switch-client, refresh-client twice.
      answer('', '', '');
      answer(state, history, saved, screen);
    },
  };
};

//             id history alt x y upper lower height cursor ckeys keypad insert origin wrap mouse×4
const plain = '%0 0 0 2 1 0 23 24 1 0 0 0 0 1 0 0 0 0';
const vim = '%0 2 1 0 4 1 22 24 0 1 1 1 1 0 1 1 1 1';

test('a session that is gone is an end, once', () => {
  const it = stage();
  it.answer('', '', '', '');
  it.say('%begin 1 200 1');
  it.say("can't find session: a'b");
  it.say('%error 1 200 1');
  it.say('%exit');
  it.say('%output %0 late');
  expect(it.ends()).toBe(1);
  expect(it.text()).toBe('');
});

const zeros = (count: number): Uint8Array => new Uint8Array(count).fill(0x30);

test('output without a line end is the end of the terminal, not of the memory', () => {
  const it = stage();
  let fed = 0;
  while (it.ends() === 0 && fed < 2 * MOST) {
    it.term.feed(zeros(32 * 1024));
    fed += 32 * 1024;
  }
  expect(it.reasons).toEqual(['no_terminal']);
  expect(fed).toBeLessThanOrEqual(MOST + 32 * 1024);
  // Whatever else comes: said once, and nothing is asked of that server any more.
  it.term.feed(zeros(MOST + 1));
  it.answer('', '', '', '');
  it.type('x');
  expect(it.ends()).toBe(1);
  expect(it.lines).toEqual([]);
});

test('an answer without an end is one too, also when its lines are empty', () => {
  for (const line of ['0'.repeat(200), '']) {
    const it = stage();
    it.say('%begin 1 7 1');
    const lines = encoder.encode(`${line}\n`.repeat(1000));
    let fed = 0;
    for (; it.ends() === 0 && fed < 2 * MOST; fed += lines.length) it.term.feed(lines);
    expect(it.reasons).toEqual(['no_terminal']);
  }
});

test('the answers for one screen count together: each alone would fit', () => {
  const it = stage();
  it.answer('', '', '', '');
  const large = '0'.repeat(MOST * 0.6);
  it.answer(plain, large);
  expect(it.ends()).toBe(0);
  it.answer(large);
  expect(it.reasons).toEqual(['no_terminal']);
  expect(it.text()).toBe('');
});

test('a line without its end counts with the answers before it', () => {
  const it = stage();
  it.answer('', '', '', '');
  it.answer(plain, '0'.repeat(MOST * 0.6));
  it.say('%begin 1 900 1');
  it.say('0'.repeat(MOST * 0.2));
  expect(it.ends()).toBe(0);
  it.term.feed(zeros(MOST * 0.3));
  expect(it.reasons).toEqual(['no_terminal']);
});

test('a screen that was shown counts no more: the next one has all the room again', () => {
  const it = stage();
  const large = '0'.repeat(MOST * 0.6);
  it.begin(plain, large, '', '');
  for (let n = 0; n < 3; n += 1) {
    it.say('%pause %0');
    it.answer('', plain, large, '', `new ${n}`);
  }
  expect(it.ends()).toBe(0);
  expect(it.text()).toContain('new 2');
});

test('input that went to tmux counts no more either', () => {
  const it = stage();
  it.type('x'.repeat(MOST * 0.6));
  it.begin(plain, '0'.repeat(MOST * 0.6), '', 'here');
  expect(it.ends()).toBe(0);
  expect(it.text()).toContain('here');
});

test('input for a pane nobody names is not kept without end', () => {
  const it = stage();
  for (let n = 0; n < 40; n += 1) it.term.write(zeros(MOST / 32));
  expect(it.reasons).toEqual(['no_terminal']);
});

test('a long line in many pieces costs what it costs in one, and comes whole', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  const before = it.text().length;
  it.term.feed(encoder.encode('%output %0 '));
  // Copied anew with each piece this would be 60 GB.
  for (let n = 0; n < 250_000; n += 1) it.term.feed(zeros(2));
  it.term.feed(encoder.encode('!\n%output %0 next\n'));
  expect(it.text().length - before).toBe(500_005);
  expect(it.text()).toEndWith('0!next');
  expect(it.ends()).toBe(0);
});

test('a file that looks like the end of an answer does not end it', () => {
  const it = stage();
  it.answer('', '', '', '');
  it.answer(plain, '', '');
  it.say('%begin 1700000000 9 1');
  for (const line of ['%end 1 9 1', '%end 1700000000 9 0', '%error 9', '%exit', '%begin 1 9 1']) {
    it.say(line);
  }
  it.say('%end 1700000000 9 1 more');
  expect(it.text()).toBe('');
  it.say('%end 1700000000 9 1');
  expect(it.text()).toContain('%end 1 9 1\r\n%end 1700000000 9 0\r\n%error 9\r\n%exit\r\n%begin');
  expect(it.ends()).toBe(0);
});

test('a pane by another name than tmux gives is not put into a command', () => {
  const it = stage();
  it.answer('', '', '', '');
  it.answer("%0'\\;kill-server 0 0");
  expect(it.reasons).toEqual(['no_terminal']);
  expect(it.lines.join('')).not.toContain('kill-server');
});

test('it claims the size and asks for all of the screen in one line', () => {
  const it = stage();
  expect(it.lines).toEqual([]);
  it.answer('');
  expect(it.lines[0]).toBe("switch-client -t '=a'\\''b'\n");
  expect(it.lines[1]).toBe('refresh-client -C 80,24\n');
  expect(it.lines[2]).toBe('refresh-client -f pause-after=5\n');
  expect(it.lines[3]).toStartWith("display-message -p -t '=a'\\''b:' ");
  expect(it.lines[3]?.match(/capture-pane/g)).toHaveLength(3);
  expect(it.lines).toHaveLength(4);
});

test('a pane without history: its first line, which tmux gives instead, is not shown twice', () => {
  const it = stage();
  it.say('%output %0 before');
  it.begin(plain, '$ ls', '', '$ ls\na  b');
  expect(it.text()).toBe('$ ls\r\na  b\x1b[m\x1b[2;3H\x1b[?2004h');
});

test('vim comes back with the screen under it, its region and its modes', () => {
  const it = stage();
  it.begin(vim, 'one\ntwo', '$ vim', '~\n~');
  expect(it.text()).toBe(
    [
      'one\r\ntwo\r\n$ vim\x1b[m\x1b[?1049h\x1b[H~\r\n~\x1b[m',
      '\x1b[2;23r\x1b[5;1H\x1b[?6h\x1b[4;1H',
      '\x1b[?1h\x1b=\x1b[4h\x1b[?7l',
      '\x1b[?1000h\x1b[?1002h\x1b[?1003h\x1b[?1006h\x1b[?25l\x1b[?2004h',
    ].join(''),
  );
});

test('output goes through as it was written, wherever it is cut', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  const before = it.text().length;
  const line = encoder.encode('%output %0 \\033[1mé\\134n\\015\\012\n');
  for (const byte of line) it.term.feed(new Uint8Array([byte]));
  it.say('%extended-output %0 12 : a : b\\012');
  it.say('%output %1 another pane');
  it.say('%layout-change @0 b25f,80x24,0,0,0');
  expect(it.text().slice(before)).toBe('\x1b[1mé\\n\r\na : b\n');
  expect(unescaped(encoder.encode('plain'))).toEqual(encoder.encode('plain'));
});

test('a line of the screen that looks like the end of an answer is a line', () => {
  const it = stage();
  it.begin(plain, '', '', '%end 1 7 1\n%output %0 x');
  expect(it.text()).toStartWith('%end 1 7 1\r\n%output %0 x');
});

test('typed before the screen is there: kept, in order, any bytes', () => {
  const it = stage();
  it.type('l');
  it.term.write(new Uint8Array([0xc3, 0xa9, 0x00]));
  it.begin(plain, '', '', '');
  expect(it.lines.slice(4)).toEqual([
    "send-keys -t '%0' -H 6c\n",
    "send-keys -t '%0' -H c3 a9 0\n",
  ]);
});

test('much input goes in lines of bounded length', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  it.type('x'.repeat(1100));
  expect(it.lines.slice(4).map((line) => line.split(' ').length - 4)).toEqual([512, 512, 76]);
});

test('a paste is given to tmux, which knows whether the program wants it marked', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  it.type('\x1b[200~a"\r\x1b[201~');
  expect(it.lines.slice(4)).toEqual([
    'set-buffer -b lol-web "\\141\\042\\015"\n',
    "paste-buffer -b lol-web -t '%0' -p -r -d\n",
  ]);
  it.type(`\x1b[200~${'y'.repeat(600)}\x1b[201~`);
  expect(it.lines[7]).toStartWith('set-buffer -a -b lol-web ');
  const count = it.lines.length;
  it.type('\x1b[200~\x1b[201~');
  expect(it.lines).toHaveLength(count);
});

test('where in the output a key was taken is said', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  const from = it.text().length;
  it.type('\x03');
  it.say('%output %0 old');
  expect(it.typed).toEqual(['asked']);
  it.answer('');
  it.say('%output %0 new');
  expect(it.typed).toEqual(['asked', `answered after ${from + 3}`]);
  // What tmux is not given gets no answer, so it is not counted either.
  it.type('\x1b[0n');
  expect(it.typed).toHaveLength(2);
});

test('answers of the browser to questions tmux has answered are dropped, keys are not', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  for (const answer of ['\x1b[?1;2c', '\x1b[>0;276;0c', '\x1b[0n', '\x1b[4;12R', '\x1b[?4;12R']) {
    it.type(answer);
  }
  expect(it.lines).toHaveLength(4);
  it.type('\x1b[A');
  it.type('\x1b]11;rgb:1212/1212/1414\x07');
  expect(it.lines).toHaveLength(6);
});

test('a page that lags: the screen is taken anew, and nothing between is shown', () => {
  const it = stage();
  it.begin(plain, '', '', 'old');
  const before = it.text().length;
  it.say('%pause %0');
  it.say('%extended-output %0 9000 : stale');
  it.type('q');
  expect(it.lines[4]).toStartWith("refresh-client -A '%0:continue' ; display-message -p -t '%0' ");
  it.answer('', plain, '', '', 'new');
  expect(it.text().slice(before)).toStartWith('\x1bcnew');
  expect(it.lines[5]).toBe("send-keys -t '%0' -H 71\n");
});

test('a page that takes nothing: tmux keeps the output, and the screen comes when it goes on', () => {
  const it = stage();
  it.begin(plain, '', '', 'old');
  const before = it.text();
  it.term.pause();
  it.term.pause();
  expect(it.lines.slice(4)).toEqual(["refresh-client -A '%0:pause'\n"]);
  it.say('%output %0 on its way');
  it.say('%pause %0');
  it.answer('');
  expect(it.text()).toBe(before);
  // Typed in the meantime it goes through: it may be what ends the flood.
  it.type('\x03');
  expect(it.lines[5]).toBe("send-keys -t '%0' -H 3\n");
  it.answer('');
  it.term.resume();
  expect(it.lines[6]).toStartWith("refresh-client -A '%0:continue' ; display-message -p -t '%0' ");
  expect(it.lines[6]).toContain(' -S -1000 ');
  it.answer('', plain, '', '', 'now');
  expect(it.text().slice(before.length)).toStartWith('\x1bcnow');
  it.say('%output %0 !');
  expect(it.text()).toEndWith('!');
});

test('held again before the screen came: it is not told, and comes with the next', () => {
  const it = stage();
  it.term.pause();
  it.term.resume();
  it.term.pause();
  it.begin(plain, '', '', 'first');
  expect(it.text()).toBe('');
  expect(it.lines.at(-1)).toBe("refresh-client -A '%0:pause'\n");
  it.answer('');
  it.term.resume();
  // Asked for once, however often it goes on.
  it.term.resume();
  const from = it.lines.length;
  it.answer('', plain, '', '', 'second');
  it.term.resume();
  expect(it.lines).toHaveLength(from);
  expect(it.text()).toStartWith('\x1bcsecond');
});

test('Ctrl+C gets through while the screen is still being taken anew', () => {
  const it = stage();
  it.begin(plain, '', '', '$ yes');
  it.say('%pause %0');
  const from = it.lines.length;
  it.type('\x03');
  expect(it.lines.slice(from)).toEqual(["send-keys -t '%0' -H 3\n"]);
  // Its answer comes after those for the screen, and the screen is right.
  it.answer('', plain, '', '', '$ ');
  it.answer('');
  it.say('%output %0 on');
  expect(it.text()).toEndWith('on');
});

test('a new size, and the same one again: the page that spoke last decides', () => {
  const it = stage();
  it.begin(plain, '', '', '');
  it.term.resize(55, 30);
  it.term.resize(55, 30);
  expect(it.lines.slice(4)).toEqual([
    "switch-client -t '=a'\\''b'\n",
    'refresh-client -C 55,30\n',
    "switch-client -t '=a'\\''b'\n",
    'refresh-client -C 55,30\n',
  ]);
});
