/**
 * LIKE pattern matching `text` as a literal substring, for use with ESCAPE '\\'. Unescaped, `_` is a
 * single-character wildcard, and it appears in most tag names: searching "long_h" also matched "longXh…".
 */
export function likeContains(text: string): string {
  return `%${text.replace(/[\\%_]/g, (c) => '\\' + c)}%`;
}
