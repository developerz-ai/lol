// The keys that go from one change to the next. The view hears them itself while it has the focus;
// what is around it hands them over: `onKeyDown={(event) => passKey(event, view)}`.

/** What a view is told when the keys were pressed beside it. */
export const STEP = 'lol-step';

export type Way = 1 | -1;

type Key = Pick<
  KeyboardEvent,
  'key' | 'shiftKey' | 'ctrlKey' | 'altKey' | 'metaKey' | 'defaultPrevented' | 'preventDefault'
>;

/** On is 1. None when it is another key, or somebody has had it already. */
export const wayOf = (event: Key): Way | undefined => {
  if (event.key !== 'F7' || event.defaultPrevented) return undefined;
  if (event.ctrlKey || event.altKey || event.metaKey) return undefined;
  return event.shiftKey ? -1 : 1;
};

/** `view` is the element that `DiffView` gave to `ref`. */
export const passKey = (event: Key, view: EventTarget | undefined): void => {
  const way = wayOf(event);
  if (way === undefined || view === undefined) return;
  event.preventDefault();
  view.dispatchEvent(new CustomEvent<Way>(STEP, { detail: way }));
};
