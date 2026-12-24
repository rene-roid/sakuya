/**
 * Copy text to the clipboard. Browsers only offer `navigator.clipboard` on https and localhost, and
 * Sakuya is often opened over plain http from another device on the network.
 */
export async function copyText(text: string): Promise<void> {
  if (navigator.clipboard) return navigator.clipboard.writeText(text);
  const field = document.createElement('textarea');
  field.value = text;
  field.style.cssText = 'position:fixed;opacity:0';
  // Everything outside an open modal is inert, and an inert field can't be selected.
  ([...document.querySelectorAll('dialog[open]')].pop() ?? document.body).append(field);
  field.select();
  const copied = document.execCommand('copy');
  field.remove();
  if (!copied) throw new Error('The browser did not allow copying');
}
