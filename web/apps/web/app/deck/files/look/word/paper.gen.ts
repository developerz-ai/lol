// Written by styles.build.ts from paper.scss; styles.test.ts holds the two together.
// biome-ignore-all format: one rule, one line
export const css = [
  '.docx-wrapper{padding:var(--space-3) 0;gap:var(--space-3);background:none}',
  '.docx-wrapper>section.docx{margin:0;background:Canvas;color:CanvasText;box-shadow:none}',
  '[role=link]{color:LinkText;text-decoration:underline;cursor:pointer}',
  'img{max-inline-size:100%}',
].join('');
