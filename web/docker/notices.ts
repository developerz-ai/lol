// The licence texts of what an image holds of others, on stdout: both Dockerfiles write them to
// /THIRD-PARTY-NOTICES.
//
//   bun docker/notices.ts <dir>...
//
// Each directory is a node_modules, or Go's module cache: a directory per package, <name>@<version>.
// Nothing is listed by hand, and a package without a text ends the build. Bun's own text comes
// along, in the version that runs this: the images hold it, and no package brings it.
import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { join, relative } from 'node:path';

interface Package {
  /** With its version. */
  readonly name: string;
  readonly texts: readonly string[];
}

const TEXT = /^(licen[sc]e|copying|copyright|notice)/i;
const CODE = /\.([cm]?[jt]sx?|json|map|s?css|html|go)$/i;

/** Its licences wherever it keeps them: pdf.js has those of its fonts beside the fonts. */
const textsIn = (dir: string): string[] =>
  readdirSync(dir, { withFileTypes: true }).flatMap((entry) => {
    const path = join(dir, entry.name);
    if (entry.isDirectory()) return entry.name === 'node_modules' ? [] : textsIn(path);
    return entry.isFile() && TEXT.test(entry.name) && !CODE.test(entry.name)
      ? [readFileSync(path, 'utf8')]
      : [];
  });

/** A few small packages have it in their README alone: from that heading to the end. */
const inReadme = (dir: string): string[] => {
  const name = readdirSync(dir).find((file) => /^readme(\.md|\.markdown|\.txt)?$/i.test(file));
  const text = name === undefined ? '' : readFileSync(join(dir, name), 'utf8');
  const at = text.search(/^#+ *licen[sc]e\b/im);
  return at === -1 ? [] : [text.slice(at)];
};

const packageAt = (dir: string, name: string): Package => {
  const texts = textsIn(dir);
  return { name, texts: texts.length > 0 ? texts : inReadme(dir) };
};

/** The packages of a node_modules, those of Bun's store in it too; a link is one of them again. */
const npm = (modules: string): Package[] => {
  if (!existsSync(modules)) return [];
  return readdirSync(modules, { withFileTypes: true }).flatMap((entry) => {
    const dir = join(modules, entry.name);
    if (!entry.isDirectory()) return [];
    if (entry.name === '.bun') {
      return readdirSync(dir).flatMap((store) => npm(join(dir, store, 'node_modules')));
    }
    if (entry.name.startsWith('@')) return npm(dir);
    if (!existsSync(join(dir, 'package.json'))) return [];
    const { name, version } = JSON.parse(readFileSync(join(dir, 'package.json'), 'utf8'));
    return [packageAt(dir, `${name} ${version}`), ...npm(join(dir, 'node_modules'))];
  });
};

/** As Go's module cache names them: a path has slashes, and `!b` in it is a `B`. */
const go = (root: string, dir = root): Package[] =>
  readdirSync(dir, { withFileTypes: true }).flatMap((entry) => {
    if (!entry.isDirectory()) return [];
    const path = join(dir, entry.name);
    if (entry.name.lastIndexOf('@') < 1) return go(root, path);
    const name = relative(root, path).replace(/@(?=[^@]*$)/, ' ');
    return [
      packageAt(
        path,
        name.replace(/!([a-z])/g, (_, letter: string) => letter.toUpperCase()),
      ),
    ];
  });

export const packagesIn = (dir: string): Package[] =>
  /(^|\/)node_modules\/?$/.test(dir) ? npm(dir) : go(dir);

/** Each text once, under the names of all it is for; or the names of those that have none. */
export const notices = (
  packages: readonly Package[],
): { readonly text: string; readonly without: readonly string[] } => {
  const byText = new Map<string, Set<string>>();
  for (const { name, texts } of packages) {
    for (const raw of texts) {
      const text = raw.replaceAll('\r\n', '\n').trim();
      byText.set(text, (byText.get(text) ?? new Set()).add(name));
    }
  }
  const parts = [...byText]
    .map(([text, names]) => `${[...names].sort().join(', ')}\n\n${text}\n`)
    .sort();
  const head = 'This image holds the software below. Each part is under its own licence.\n';
  return {
    text: [head, ...parts].join(`\n${'='.repeat(80)}\n`),
    without: packages.filter(({ texts }) => texts.length === 0).map(({ name }) => name),
  };
};

const bunOwn = async (): Promise<Package> => {
  const url = `https://raw.githubusercontent.com/oven-sh/bun/bun-v${Bun.version}/LICENSE.md`;
  for (let tries = 1; ; tries += 1) {
    const text = await fetch(url, { signal: AbortSignal.timeout(30_000) }).then(
      (response) => (response.ok ? response.text() : null),
      () => null,
    );
    if (text !== null) return { name: `bun ${Bun.version}`, texts: [text] };
    if (tries === 5) return { name: `bun ${Bun.version} (${url})`, texts: [] };
    await Bun.sleep(tries * 2_000);
  }
};

if (import.meta.main) {
  const dirs = process.argv.slice(2);
  const found = dirs.map((dir) => ({ dir, packages: packagesIn(dir) }));
  const empty = found.filter(({ packages }) => packages.length === 0).map(({ dir }) => dir);
  for (const dir of empty) console.error(`notices: no packages in ${dir}`);
  const whole = (packages: readonly Package[]): string => {
    const { text, without } = notices(packages);
    for (const name of without) console.error(`notices: ${name} has no licence text`);
    if (dirs.length === 0 || without.length > 0 || empty.length > 0) process.exit(1);
    return text;
  };
  const packages = found.flatMap((each) => each.packages);
  whole(packages); // what is wrong here is said without the network
  await Bun.write(Bun.stdout, whole([...packages, await bunOwn()]));
}
