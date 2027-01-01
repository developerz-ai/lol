// A text field as a browser has it: what is marked in it, and text put in where the caret is. The
// small page of the tests has fields with a value and no more.
import { expect } from '@ultimat3/testing';
import type { Driver } from './stage';

export interface FakeField {
  value: string;
  selectionStart: number;
  selectionEnd: number;
  selectionDirection: string;
}

/** `hasCommands`: whether `execCommand` does anything. Answers how to take it all away again. */
export const fakeField = (it: Driver, hasCommands: () => boolean): (() => void) => {
  const put = (field: FakeField, text: string, from: number, to: number): void => {
    field.value = field.value.slice(0, from) + text + field.value.slice(to);
    field.selectionStart = from + text.length;
    field.selectionEnd = from + text.length;
  };
  const added = {
    setSelectionRange(this: FakeField, from: number, to: number, way = 'none') {
      Object.assign(this, { selectionStart: from, selectionEnd: to, selectionDirection: way });
    },
    setRangeText(this: FakeField, text: string, from: number, to: number) {
      put(this, text, from, to);
    },
    select() {},
    dispatchEvent(this: Element, { type }: Event) {
      it.page().fire(this as never, type);
      return true;
    },
  };
  // Every test of this process has the same elements.
  const { prototype } = Element;
  const own = Object.keys(added).map(
    (name) => [name, Object.getOwnPropertyDescriptor(prototype, name)] as const,
  );
  Object.assign(prototype, added);
  Object.assign(document, {
    execCommand: (name: string, _: boolean, text = '') => {
      if (!hasCommands()) return false;
      const field = document.activeElement as unknown as FakeField;
      expect(['insertText', 'delete']).toContain(name);
      put(field, text, field.selectionStart, field.selectionEnd);
      it.page().fire(field as never, 'input');
      return true;
    },
  });
  return () => {
    for (const [name, was] of own) {
      if (was === undefined) Reflect.deleteProperty(prototype, name);
      else Object.defineProperty(prototype, name, was);
    }
  };
};
