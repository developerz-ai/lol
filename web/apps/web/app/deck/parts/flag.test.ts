// The flag of the country a server stands in: before its name, wherever the server itself is listed.
import { expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../test/stage';

const BOX = 'home/box-1';
const GERMANY = '\u{1f1e9}\u{1f1ea}';

const stand = async (it: Driver, country: string | undefined): Promise<void> => {
  it.stage().setBox(BOX, { country });
  await it.settle();
};
const flags = (it: Driver, where: string): readonly string[] =>
  it
    .page()
    .all(`${where} [role="img"][title]`)
    .filter((each) => /^[\u{1f1e6}-\u{1f1ff}]+$/u.test(each.textContent))
    .map((each) => `${each.getAttribute('title')} ${each.getAttribute('aria-label')}`);
const names = (it: Driver, where: string): readonly string[] =>
  it
    .page()
    .all(where)
    .map((each) => each.textContent);

describeStage('fleet', (it) => {
  test('a server has it on the page of all and in the sidebar, and a task has none', async () => {
    await it.settle();
    expect(flags(it, 'body')).toEqual([]);
    await stand(it, 'DE');
    expect(names(it, 'main h2')).toContain(`${GERMANY} box-1`);
    expect(names(it, 'main h2')).toContain('box-2');
    expect(flags(it, 'main')).toEqual(['Germany Germany']);
    expect(flags(it, 'nav')).toEqual(['Germany Germany']);
    expect(it.text('nav')).toContain(`${GERMANY} box-1`);
    // It can move, and a relay can stop to know.
    await stand(it, 'JP');
    expect(flags(it, 'main')).toEqual(['Japan Japan']);
    await stand(it, undefined);
    expect(flags(it, 'body')).toEqual([]);
  });
});

describeStage('switch', (it) => {
  test('the switcher has it before a server alone, and finds that by its name', async () => {
    await stand(it, 'DE');
    await it.until(() => names(it, 'dialog [role="option"]').length > 0);
    await it.type('dialog input', 'box-1');
    await it.until(() => flags(it, 'dialog').length > 0);
    const options = names(it, 'dialog [role="option"]');
    expect(options.filter((each) => each.includes(GERMANY))).toEqual([
      expect.stringMatching(new RegExp(`^${GERMANY} box-1`, 'u')),
    ]);
    expect(options.length).toBeGreaterThan(1);
  });

  test('so it has where one picks the server for a new terminal', async () => {
    await stand(it, 'DE');
    it.stage().nav.open({ name: 'switch', pick: 'terminal' });
    await it.until(() => flags(it, 'dialog').length > 0);
    expect(names(it, 'dialog [role="option"]')[0]).toStartWith(`${GERMANY} box-1`);
  });
});

describeStage('side-phone', (it) => {
  test('a phone has it in the list of everything', async () => {
    await stand(it, 'DE');
    it.stage().nav.open({ name: 'side' });
    await it.until(() => flags(it, 'dialog').length > 0);
    expect(flags(it, 'dialog')).toEqual(['Germany Germany']);
  });
});

describeStage('box', (it) => {
  test('the page of a server begins with it', async () => {
    it.stage().setBox('home/box-2', { country: 'DE' });
    await it.settle();
    expect(names(it, 'main h1')).toEqual([`${GERMANY} box-2`]);
  });
});

describeStage('settings', (it) => {
  test('so does its line in the settings', async () => {
    await stand(it, 'DE');
    await it.until(() => flags(it, 'main').length > 0);
    expect(it.text('main')).toContain(`${GERMANY} box-1`);
  });
});
