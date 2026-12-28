// Compiles the stylesheets of the viewers into scripts: bun apps/web/app/deck/files/look/styles.build.ts
// An import of a sheet itself would put it into the one stylesheet of the deck (`styles.ts`).
import { join } from 'node:path';
import { compileStylesheet } from '@ultimat3/render/server';

const at = (path: string): string => join(import.meta.dir, path);

export const SHEETS = [
  { source: at('look.module.scss'), target: at('styles.gen.ts') },
  { source: at('word/paper.scss'), target: at('word/paper.gen.ts') },
] as const;

const text = (value: string): string => value.replaceAll('\\', '\\\\').replaceAll("'", "\\'");

/** One line for each rule, so that a change of one is a change of one line. */
export const generated = async (source: string): Promise<string> => {
  const { css, classes } = compileStylesheet(source, await Bun.file(source).text());
  const rules = css.split(/(?<=\})/).map((rule) => `  '${text(rule)}',\n`);
  const names = Object.keys(classes)
    .toSorted()
    .map((name) => `  ${name}: '${classes[name]}',\n`);
  const styles =
    names.length === 0 ? '' : `\nexport const styles = {\n${names.join('')}} as const;\n`;
  return `// Written by styles.build.ts from ${source.slice(source.lastIndexOf('/') + 1)}; styles.test.ts holds the two together.
// biome-ignore-all format: one rule, one line
export const css = [
${rules.join('')}].join('');
${styles}`;
};

if (import.meta.main) {
  for (const { source, target } of SHEETS) await Bun.write(target, await generated(source));
}
