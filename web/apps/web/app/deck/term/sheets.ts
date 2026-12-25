// xterm puts <style> elements of its own into the page, and the page's policy refuses every inline
// style it has not hashed. While xterm makes its parts, a <style> is an element that writes into
// an adopted sheet instead: script may do that under any policy, and the policy stays as it is.
// (Its option `documentOverride` is not enough: xterm 6.0.0 makes the scrollbar's style without it.)

const standIn = (page: Document, make: Document['createElement']): HTMLElement => {
  const element = make.call(page, 'span');
  const sheet = new CSSStyleSheet();
  let text = '';
  page.adoptedStyleSheets = [...page.adoptedStyleSheets, sheet];
  Object.defineProperty(element, 'textContent', {
    get: () => text,
    set(next: string) {
      text = next;
      sheet.replaceSync(next);
    },
  });
  const remove = element.remove.bind(element);
  element.remove = () => {
    page.adoptedStyleSheets = page.adoptedStyleSheets.filter((each) => each !== sheet);
    remove();
  };
  return element;
};

/** Runs `make` with styles that go into adopted sheets. Nothing else runs meanwhile. */
export const withSheets = <T>(page: Document, make: () => T): T => {
  const own = page.createElement;
  page.createElement = ((name: string, options?: ElementCreationOptions) =>
    name === 'style' ? standIn(page, own) : own.call(page, name, options)) as typeof own;
  try {
    return make();
  } finally {
    page.createElement = own;
  }
};
