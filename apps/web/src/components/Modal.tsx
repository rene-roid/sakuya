import { useLayoutEffect, useRef, type ReactNode, type RefObject } from 'react';

/** The open modals, the topmost last. What has to work above every one of them goes into that. */
let modals: HTMLDialogElement[] = [];
const modalListeners = new Set<() => void>();
function setModals(next: HTMLDialogElement[]) {
  modals = next;
  for (const listener of modalListeners) listener();
}
export const topModal = (): HTMLDialogElement | null => modals[modals.length - 1] ?? null;
export function onModalsChange(listener: () => void): () => void {
  modalListeners.add(listener);
  return () => modalListeners.delete(listener);
}

/**
 * Opens a `<dialog>` as a modal for as long as the component using it is mounted: focus stays inside,
 * the page behind can't be reached or scrolled (see index.css), and focus returns when it closes.
 * The caller handles the `cancel` event itself.
 */
export function useModalDialog(onClose?: () => void): RefObject<HTMLDialogElement> {
  const ref = useRef<HTMLDialogElement>(null);
  const onCloseRef = useRef(onClose);
  useLayoutEffect(() => {
    onCloseRef.current = onClose;
  });
  useLayoutEffect(() => {
    const dialog = ref.current;
    if (!dialog) return;
    const root = document.documentElement;
    let unmounting = false;
    // Chromium closes a dialog on a second Escape in a row even though `cancel` was prevented.
    // Treat that like any other dismissal, or reopen when the modal must not be dismissed.
    const onNativeClose = () => {
      // Already open again: the event is left over from StrictMode closing and reopening it.
      if (unmounting || dialog.open) return;
      if (onCloseRef.current) onCloseRef.current();
      else dialog.showModal();
    };
    dialog.addEventListener('close', onNativeClose);
    // The page keeps the width it had while its scrollbar is away, so nothing behind moves.
    root.toggleAttribute('data-has-scrollbar', window.innerWidth > root.clientWidth);
    dialog.showModal();
    setModals([...modals, dialog]);
    return () => {
      unmounting = true;
      setModals(modals.filter((open) => open !== dialog));
      dialog.removeEventListener('close', onNativeClose);
      dialog.close();
    };
  }, []);
  return ref;
}

/**
 * Centered modal on a native <dialog>: Escape and a click on the dimmed backdrop both call
 * `onClose`. Leave `onClose` out while something is in flight to make it undismissable.
 * Mount it to open it; unmount it to close it.
 */
export function Modal({
  onClose,
  className,
  label,
  children,
}: {
  onClose?: () => void;
  /** The panel's classes. */
  className: string;
  /** What a screen reader calls the dialog. */
  label: string;
  children: ReactNode;
}) {
  const ref = useModalDialog(onClose);
  // Selecting text in the panel and letting go outside it ends in a click on the backdrop too.
  const pressedBackdrop = useRef(false);

  return (
    <dialog
      ref={ref}
      aria-label={label}
      // The dialog itself is the full-screen dimmed layer, so a click that lands on it rather than
      // on the panel is a backdrop click.
      onPointerDown={(e) => (pressedBackdrop.current = e.target === e.currentTarget)}
      onClick={(e) => e.target === e.currentTarget && pressedBackdrop.current && onClose?.()}
      onCancel={(e) => {
        // A file picker inside the dialog reports its own cancel through here.
        if (e.target !== e.currentTarget) return;
        e.preventDefault();
        onClose?.();
      }}
      className="fade-in h-full max-h-none w-full max-w-none items-center justify-center bg-zinc-950/80 p-6 pt-[max(24px,var(--frame-h))] text-inherit backdrop-blur backdrop:bg-transparent open:flex"
    >
      <div className={className}>{children}</div>
    </dialog>
  );
}
