// Words of a PDF stand each at a place of its own with nothing between them. Over that nothing a
// browser takes whatever comes last in the page for what is under the mouse, and a selection jumps
// to the end. So there is a floor under the words while somebody selects, and it lies in the page
// right beside the word that the selection has reached: over blank paper it stays there.

/** Listens until `signal` ends. The floor is the last thing in `words`. */
export const holdSelection = (
  words: HTMLElement,
  floor: HTMLElement,
  signal: AbortSignal,
): void => {
  let isSelecting = false;
  const end = (): void => {
    if (!isSelecting) return;
    isSelecting = false;
    delete words.dataset.selecting;
    words.append(floor);
  };
  const follow = (): void => {
    const { anchorNode, focusNode } = document.getSelection() ?? {};
    if (!isSelecting || !anchorNode || !focusNode) return;
    const reached = focusNode instanceof Element ? focusNode : focusNode.parentElement;
    if (reached === null || reached === words || reached === floor || !words.contains(reached))
      return;
    const isUp = anchorNode.compareDocumentPosition(focusNode) & Node.DOCUMENT_POSITION_PRECEDING;
    if (isUp) reached.before(floor);
    else reached.after(floor);
  };
  words.addEventListener(
    'pointerdown',
    () => {
      isSelecting = true;
      words.dataset.selecting = 'true';
    },
    { signal },
  );
  document.addEventListener('selectionchange', follow, { signal });
  for (const type of ['pointerup', 'pointercancel'] as const) {
    document.addEventListener(type, end, { signal });
  }
};
