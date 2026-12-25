import { expect, renderRoute, unitTest } from '@ultimat3/testing';
import { useT } from '@web/i18n';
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
  for (const why of ['cancelled', 'again', 'github', 'broken'] as const) {
    const view = await at(`?why=${why}`);
    expect(view.text).toContain(t(`hub.signIn.why.${why}`));
    expect(view.html).toContain('href="/auth/sso/github"');
    // Red, and read out at once, only when something broke.
    const broke = why === 'github' || why === 'broken';
    expect(view.html).toContain(broke ? 'role="alert"' : 'role="status"');
  }
});
