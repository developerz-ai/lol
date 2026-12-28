// The stylesheet of the viewers, put on the page with them. Every other one of the app is part of the
// deck's first load; this one is not, as few open such a file. `look.module.scss` is its source.
import { css } from './styles.gen';

let sheet: CSSStyleSheet | undefined;
let wearers = 0;

/** On the page for as long as somebody needs it; answers how to let go of it. */
export const putOn = (page: Pick<Document, 'adoptedStyleSheets'>): (() => void) => {
  if (sheet === undefined) {
    sheet = new CSSStyleSheet();
    sheet.replaceSync(css);
  }
  const mine = sheet;
  if (wearers === 0) page.adoptedStyleSheets = [...page.adoptedStyleSheets, mine];
  wearers += 1;
  let isOff = false;
  return () => {
    if (isOff) return;
    isOff = true;
    wearers -= 1;
    if (wearers > 0) return;
    page.adoptedStyleSheets = page.adoptedStyleSheets.filter((each) => each !== mine);
  };
};
