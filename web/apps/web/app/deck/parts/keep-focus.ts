// Who has the keys after a press with the mouse.

/** Letters are text here. Without a focus a press comes from the page, or from the window itself. */
export const isField = (target: EventTarget | null): boolean =>
  target instanceof Element &&
  ((target as HTMLElement).isContentEditable ||
    /^(?:INPUT|TEXTAREA|SELECT)$/.test(target.nodeName));

/** For a button beside a field: the field has the keys still when it was pressed. */
export const keepFocus = (event: MouseEvent): void => event.preventDefault();

/**
 * The same for every button of the page, where somebody types in a terminal or to lol: Enter and the
 * space bar would press the button once more, and what it opens gives the keys back to who had them.
 * Not by a finger: the keyboard would stay over what the press shows. Nor in a dialog, which has its
 * own ways with them.
 */
export const keepTyping = (event: MouseEvent): void => {
  const button = event.target instanceof Element ? event.target.closest('button') : null;
  if (button === null || button.closest('dialog') !== null) return;
  if (!isField(document.activeElement) || matchMedia('(pointer: coarse)').matches) return;
  keepFocus(event);
};
