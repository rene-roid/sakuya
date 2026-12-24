import type { KeyboardEvent, MouseEvent } from 'react';

export type Press = MouseEvent | KeyboardEvent;

/**
 * Props that let the keyboard reach and press something that can't be a `<button>`, such as a card
 * with buttons of its own.
 */
export function pressable(onPress: (e: Press) => void) {
  return {
    role: 'button',
    tabIndex: 0,
    onClick: onPress,
    onKeyDown: (e: KeyboardEvent) => {
      if (e.target !== e.currentTarget || e.repeat || (e.key !== 'Enter' && e.key !== ' ')) return;
      e.preventDefault();
      onPress(e);
    },
  };
}
