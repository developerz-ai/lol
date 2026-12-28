// As much of a browser's CSS as the viewers ask for: rules that hold each other, and declarations
// read back by name. What a browser makes of an odd spelling is for the test in a real one.

const kebab = (name: string): string =>
  name.replace(/[A-Z]/g, (letter) => `-${letter.toLowerCase()}`);

/** At each of `signs` that stands in no string, bracket or brace. */
const cut = (text: string, signs: string): readonly string[] => {
  const parts = [''];
  let depth = 0;
  for (const [part] of text.matchAll(/"[^"]*"|'[^']*'|[\s\S]/g)) {
    if (part === '(' || part === '{') depth += 1;
    if (depth === 0 && signs.includes(part)) parts.push('');
    else parts[parts.length - 1] += part;
    if (part === ')' || part === '}') depth -= 1;
    if (part === '}' && depth === 0) parts.push('');
  }
  return parts.map((part) => part.trim()).filter(Boolean);
};

export type Style = Record<string, string> &
  Iterable<string> & {
    setProperty(name: string, value: string): void;
    getPropertyValue(name: string): string;
  };

/** `style.fontSize = …` and `setProperty('--x', …)`, both read back as they were written. */
export const styleOf = (text = ''): Style => {
  const all = new Map<string, string>();
  const write = (css: string): void => {
    all.clear();
    for (const one of cut(css, ';')) {
      const colon = one.indexOf(':');
      if (colon > 0) all.set(one.slice(0, colon).trim(), one.slice(colon + 1).trim());
    }
  };
  write(text);
  const own: Record<PropertyKey, unknown> = {
    setProperty: (name: string, value: string) => void all.set(name, value),
    getPropertyValue: (name: string) => all.get(name) ?? '',
    [Symbol.iterator]: () => [...all.keys()][Symbol.iterator](),
  };
  return new Proxy(own, {
    get: (_, name) => {
      if (name === 'cssText') return [...all].map(([key, value]) => `${key}: ${value};`).join(' ');
      return own[name] ?? (typeof name === 'string' ? all.get(kebab(name)) : undefined);
    },
    set: (_, name, value) => {
      if (name === 'cssText') write(String(value));
      else all.set(kebab(String(name)), String(value));
      return true;
    },
  }) as Style;
};

interface Rule {
  readonly selectorText?: string;
  readonly style?: Style;
  readonly cssRules?: readonly Rule[];
  readonly cssText: string;
}

const rulesOf = (text: string, isStep = false): readonly Rule[] =>
  cut(text, ';').flatMap((cssText): Rule[] => {
    const open = cssText.indexOf('{');
    if (open < 0) return [];
    const head = cssText.slice(0, open).trim();
    const inside = cssText.slice(open + 1, -1);
    if (/^@(?:media|supports|keyframes)/.test(head)) {
      return [{ cssText, cssRules: rulesOf(inside, head.startsWith('@keyframes')) }];
    }
    const style = styleOf(inside);
    const isFor = !isStep && !head.startsWith('@');
    return [isFor ? { cssText, style, selectorText: head } : { cssText, style }];
  });

export class Sheet {
  css = '';
  cssRules: readonly Rule[] = [];
  replaceSync(css: string): void {
    this.css = css;
    this.cssRules = rulesOf(css);
  }
}
