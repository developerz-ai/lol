// The providers most people have a key for. Addresses and names are those of `lol init`
// (src/lol/app/init.cpp): a key entered here and one entered there land in the same place.

export interface Preset {
  readonly id: 'openrouter' | 'anthropic' | 'openai' | 'zai' | 'deepseek';
  /** As the company writes it: nothing to translate. */
  readonly label: string;
  readonly url: string;
  /** Where one makes a key. */
  readonly keys: string;
}

export const PRESETS: readonly Preset[] = [
  {
    id: 'openrouter',
    label: 'OpenRouter',
    url: 'https://openrouter.ai/api/v1',
    keys: 'https://openrouter.ai/settings/keys',
  },
  {
    id: 'anthropic',
    label: 'Anthropic',
    url: 'https://api.anthropic.com',
    keys: 'https://platform.claude.com/settings/keys',
  },
  {
    id: 'openai',
    label: 'OpenAI',
    url: 'https://api.openai.com/v1',
    keys: 'https://platform.openai.com/api-keys',
  },
  {
    id: 'zai',
    label: 'z.ai',
    url: 'https://api.z.ai/api/coding/paas/v4',
    keys: 'https://z.ai/manage-apikey/apikey-list',
  },
  {
    id: 'deepseek',
    label: 'DeepSeek',
    url: 'https://api.deepseek.com',
    keys: 'https://platform.deepseek.com/api_keys',
  },
];

export type Kind = Preset['id'] | 'router' | 'other';

export const presetOf = (kind: Kind): Preset | undefined =>
  PRESETS.find((preset) => preset.id === kind);

/** Hidden characters come along when one copies a key. */
export const cleanKey = (typed: string): string => typed.replace(/[\s\p{C}]+/gu, '');

/** As the relay wants it: whole, whatever was typed. `undefined`: this is no address. */
export const readUrl = (typed: string): string | undefined => {
  const text = typed.trim();
  const local = /^(localhost|127\.|\[::1\])/i.test(text);
  const full = /^[a-z][a-z0-9+.-]*:\/\//i.test(text) ? text : `http${local ? '' : 's'}://${text}`;
  if (text === '' || /\s/.test(text) || !URL.canParse(full)) return undefined;
  return /^https?:/i.test(full) ? full : undefined;
};

/** `api.example.com` → `example`; numbered while another provider has the name. */
export const nameFor = (url: string, taken: readonly string[]): string => {
  const full = /^[a-z][a-z0-9+.-]*:\/\//i.test(url) ? url : `https://${url}`;
  const host = URL.canParse(full) ? new URL(full).hostname : '';
  const parts = host.replace(/^(api|www)\.(?=.*\.)/, '').split('.');
  const word = /^[\d.]*$|:|^localhost$/.test(host) ? 'local' : (parts[0] ?? '');
  const base = word.replace(/[^a-z0-9_-]+/gi, '') || 'local';
  for (let number = 1; ; number += 1) {
    const name = number === 1 ? base : `${base}-${number}`;
    if (!taken.includes(name)) return name;
  }
};
