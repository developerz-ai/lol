// GitHub for a machine with no GitHub App: `x dev` signs you in as Ada, through the same routes,
// cookies and tables as the real one. Mounted in development only, when GITHUB_CLIENT_ID is unset.
import type { OAuthFetch } from '@ultimat3/auth';
import type { Route } from '@ultimat3/http';
import { redirect } from '@ultimat3/http';

export const DEV_AUTHORIZE_PATH = '/_dev/github';

export const DEV_CREDENTIALS = { clientId: 'dev', clientSecret: 'dev' } as const;

const ADA = { id: 1815, login: 'ada', name: 'Ada Lovelace', avatar_url: null };

export const devGithubFetch: OAuthFetch = async (url) => {
  if (url === 'https://github.com/login/oauth/access_token') {
    return Response.json({ access_token: 'dev', token_type: 'bearer', scope: '' });
  }
  if (url === 'https://api.github.com/user') return Response.json(ADA);
  return new Response(null, { status: 404 });
};

/** GitHub's page, where nobody is asked: back to the callback at once. */
export const devGithubRoute: Route = {
  method: 'GET',
  path: DEV_AUTHORIZE_PATH,
  meta: { name: 'dev.github', auth: 'public' },
  handler(request) {
    const { searchParams, origin } = request.url;
    const back = new URL(searchParams.get('redirect_uri') ?? '/', origin);
    back.searchParams.set('code', 'dev');
    back.searchParams.set('state', searchParams.get('state') ?? '');
    return redirect(back.href);
  },
};
