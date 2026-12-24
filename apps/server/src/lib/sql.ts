/**
 * LIKE pattern matching `text` as a literal substring, for use with ESCAPE '\\'. Unescaped, `_` is a
 * single-character wildcard, and it appears in most tag names: searching "long_h" also matched "longXh…".
 */
export function likeContains(text: string): string {
  return `%${text.replace(/[\\%_]/g, (c) => '\\' + c)}%`;
}

/** Every shuffleSql() value is below this prime. */
export const SHUFFLE_RANGE = 2147483647;

/**
 * SQL for a pseudo-random number that is stable per `id` and `seed`. Squared, because a plain
 * multiply-and-add modulo a prime only rotates one fixed circle of items: each shuffle started somewhere
 * else on it, but every picture was always followed by the same one.
 */
export function shuffleSql(id: string, seed: number): string {
  const k = `((${id} * 1103515245 + ${Math.trunc(seed) % SHUFFLE_RANGE}) % ${SHUFFLE_RANGE})`;
  return `((${k} * ${k}) % ${SHUFFLE_RANGE})`;
}
