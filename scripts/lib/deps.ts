// The module dependency rule of docs/idea/12-architecture.md § Modules, as a table, and the check
// that every `#include` between modules under src/lol/ follows it. The doc states the rule; this
// file is the one machine-readable copy, and a change to either changes both in the same PR.

import { INCLUDE, moduleOf, resolveInclude } from './includes';

const LEAVES = ['simd', 'proc', 'os'] as const;
const STORAGE = ['net', 'store', 'config', ...LEAVES] as const;

/**
 * The modules each module may include, besides itself. Tiers, top down:
 *   app → { ui, agent, cli, update } · agent → tools/guards/provider/prompt → net/store/config
 *   → simd, proc, os (leaves: any module may use them; proc sits on os, the others on none). ui sits
 *   on the leaves only.
 */
export const RULE: Readonly<Record<string, readonly string[]>> = {
  app: ['ui', 'agent', 'cli', 'update', 'tools', 'guards', 'provider', 'prompt', ...STORAGE],
  ui: LEAVES,
  cli: ['tools', ...LEAVES],
  agent: ['tools', 'guards', 'provider', 'prompt', ...STORAGE],
  tools: ['guards', ...STORAGE],
  guards: ['tools', ...STORAGE],
  provider: STORAGE,
  prompt: STORAGE,
  update: ['net', ...LEAVES],
  net: LEAVES,
  store: ['config', ...LEAVES],
  config: LEAVES,
  simd: [],
  proc: ['os'],
  os: [],
};

/**
 * Edges the rule allows only through some headers: guards sit in the tools tier, on fs and walk; the
 * command line on near.hpp (did you mean …).
 */
export const ONLY_HEADERS: Readonly<Record<string, Readonly<Record<string, readonly string[]>>>> = {
  cli: { tools: ['src/lol/tools/near.hpp'] },
  guards: { tools: ['src/lol/tools/fs.hpp', 'src/lol/tools/walk.hpp'] },
};

/** The module of a file under src/lol/; undefined for src/main.cpp, tests/ and the rest. */
export const moduleOfSource = (path: string): string | undefined =>
  path.startsWith('src/lol/') ? moduleOf(path) : undefined;

export interface Edge {
  readonly file: string;
  readonly line: number;
  readonly from: string;
  readonly to: string;
  readonly header: string;
}

/** Every include under src/lol/ that crosses modules (resolved as includes.ts resolves them). */
export function edges(sources: ReadonlyMap<string, string>): Edge[] {
  const out: Edge[] = [];
  for (const [file, text] of sources) {
    const from = moduleOfSource(file);
    if (from === undefined) continue;
    // Line numbers counted forward from the previous match: one pass over the text.
    let line = 1;
    let counted = 0;
    for (const match of text.matchAll(INCLUDE)) {
      for (let i = counted; i < match.index; i++) if (text.charCodeAt(i) === 10) line++;
      counted = match.index;
      const header = resolveInclude(file, match[1] ?? '', (c) => sources.has(c));
      const to = header === undefined ? undefined : moduleOfSource(header);
      if (header === undefined || to === undefined || to === from) continue;
      out.push({ file, line, from, to, header });
    }
  }
  return out;
}

/** One `file:line: from → to (header): why` per include the rule does not allow, sorted. */
export function violations(
  sources: ReadonlyMap<string, string>,
  rule: Readonly<Record<string, readonly string[]>> = RULE,
  onlyHeaders: typeof ONLY_HEADERS = ONLY_HEADERS,
): string[] {
  const out: string[] = [];
  const unknown = new Set<string>();
  for (const file of sources.keys()) {
    const m = moduleOfSource(file);
    if (m !== undefined && rule[m] === undefined) unknown.add(m);
  }
  for (const m of [...unknown].sort())
    out.push(
      `src/lol/${m}: module ${m} is not in the dependency rule: place it in docs/idea/12-architecture.md and scripts/lib/deps.ts`,
    );
  for (const e of edges(sources)) {
    if (unknown.has(e.from)) continue;
    const where = `${e.file}:${e.line}: ${e.from} → ${e.to} (${e.header})`;
    if (!(rule[e.from] ?? []).includes(e.to)) {
      out.push(`${where}: ${e.from} may not include ${e.to} (docs/idea/12-architecture.md)`);
      continue;
    }
    const only = onlyHeaders[e.from]?.[e.to];
    if (only !== undefined && !only.includes(e.header))
      out.push(`${where}: ${e.from} may include only ${only.join(', ')} of ${e.to}`);
  }
  return out.sort();
}
