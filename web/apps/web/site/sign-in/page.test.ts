import { expect, renderRoute, unitTest } from '@ultimat3/testing';
import { useT } from '@web/i18n';
import { CHECK_PAGE } from '../../shared/captcha';
import * as page from './page';

const at = (query: string) => renderRoute(page, { url: `https://hub.example.com/sign-in${query}` });

unitTest('a reason nobody sends is not repeated on the page', async () => {
  for (const query of ['', '?why=', '?why=%3Cscript%3E', '?why=toString']) {
    const view = await at(query);
    expect(view.html).not.toMatch(/role="(alert|status)"/);
    expect(view.html).not.toContain('<script>');
  }
});

unitTest('each refusal is a sentence, with the button to try again', async () => {
  const t = useT();
  for (const why of [
    'cancelled',
    'again',
    'github',
    'broken',
    'check',
    'refused',
    'blocked',
  ] as const) {
    const view = await at(`?why=${why}`);
    expect(view.text).toContain(t(`hub.signIn.why.${why}`));
    expect(view.html).toContain('href="/auth/sso/github"');
    // Red, and read out at once, only when something broke.
    const broke = why === 'github' || why === 'broken' || why === 'blocked';
    expect(view.html).toContain(broke ? 'role="alert"' : 'role="status"');
  }
});

/** With hCaptcha's keys, which a page reads when it is asked for. */
async function withKeys<T>(run: () => Promise<T>): Promise<T> {
  const names = ['HCAPTCHA_SITE_KEY', 'HCAPTCHA_SECRET'] as const;
  const held = names.map((name) => process.env[name]);
  process.env.HCAPTCHA_SITE_KEY = 'the-site-key';
  process.env.HCAPTCHA_SECRET = 'a-word-for-nobody';
  try {
    return await run();
  } finally {
    names.forEach((name, at) => {
      process.env[name] = held[at] ?? '';
    });
  }
}

unitTest('without hCaptcha’s keys it is a link and no script', async () => {
  const view = await at('');
  expect(view.islands).toEqual([]);
  expect(view.html).not.toMatch(/hcaptcha/i);
  expect(view.html).toContain('href="/auth/sso/github"');
});

unitTest('with them the page alone asks nothing of hCaptcha, and holds no secret', async () => {
  const t = useT();
  const view = await withKeys(() => at(''));
  expect(view.islands.map(({ entry, props }) => ({ entry, props }))).toEqual([
    {
      entry: './check.island.tsx',
      props: {
        page: CHECK_PAGE,
        siteKey: 'the-site-key',
        title: t('hub.signIn.check.title'),
        waits: t('hub.signIn.check.waits'),
        passed: t('hub.signIn.check.passed'),
      },
    },
  ]);
  // Its address is in what the press will use, and in nothing a browser loads by itself.
  expect(view.html).not.toMatch(/<(iframe|link|img)\b/);
  expect(view.html).not.toMatch(/(src|href)="[^"]*hcaptcha/i);
  expect(view.html).not.toContain('a-word-for-nobody');
});

unitTest(
  'with them the button is a link still, and a browser without scripts reads why',
  async () => {
    const t = useT();
    const view = await withKeys(() => at('?why=check'));
    expect(view.html).toContain('href="/auth/sso/github"');
    expect(view.html).toContain(`<noscript>`);
    expect(view.html).toContain(t('hub.signIn.check.needsScript'));
  },
);
