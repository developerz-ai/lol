// The numbers of the server in the head of its terminals.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const GB = 1024 ** 3;

describeStage('shells', (it) => {
  const head = (): string => it.text('main header');
  const use = async (disk: number, state: 'online' | 'offline' = 'online'): Promise<void> => {
    const id = it.stage().deck.session('home/9')?.box ?? '';
    const vitals = it.stage().deck.vitals(id);
    if (vitals === undefined) expect.unreachable('the server has told nothing yet');
    it.stage().setBox(id, {
      state,
      vitals: {
        ...vitals,
        cpu: 34,
        mem: { used: 9.8 * GB, total: 16 * GB },
        disk: { used: disk * GB, total: 200 * GB },
      },
    });
    await it.settle();
  };

  test('what is used, in percent and in bytes, and nothing of a server that is away', async () => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    await use(100);
    expect(head()).toMatch(/cpu 34%.*mem 61% 9\.8GB\/16GB.*disk 50% 100GB\/200GB/);
    expect(it.button('disk 50% 100GB/200GB')).toBeUndefined();
    await use(100, 'offline');
    expect(head()).not.toContain('cpu');
  });

  test('a disk over 85 % is a way to a task that cleans it, and the draft is kept', async () => {
    it.kept.set('lol.draft.new', JSON.stringify({ text: 'my own words' }));
    await use(170); // 85 %
    expect(it.button('disk 85% 170GB/200GB')).toBeUndefined();
    await use(174);
    const words = 'disk 87% 174GB/200GB';
    expect(it.button(words)?.getAttribute('title')).toContain('it asks before it deletes');
    await it.press(words);
    await it.until(() => it.page().find('dialog textarea') !== null);
    expect(it.page().find('dialog textarea')?.value).toStartWith('Free disk space on this server.');
    expect(it.chosen('Server')).toBe(
      it.stage().deck.box(it.stage().deck.session('home/9')?.box ?? '')?.name ?? '',
    );
    await it.type('dialog textarea', 'Free disk space, but leave the caches.');
    it.stage().answer('session.start', () => it.stage().deck.session('home/1') as never);
    await it.press('Put in line'); // that server is full
    await it.until(() => it.asked('session.start').length === 1);
    expect(it.kept.get('lol.draft.new')).toContain('my own words');
  });
});
