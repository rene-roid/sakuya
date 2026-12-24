import { sqlite, searchPathSql } from '../db';

const dropRow = sqlite.prepare('DELETE FROM media_fts WHERE rowid = ?');
const writeRow = sqlite.prepare(
  `INSERT INTO media_fts (rowid, path, tags)
   SELECT m.id, ${searchPathSql('m')},
          COALESCE((SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id
                    WHERE mt.media_id = m.id), '')
   FROM media m WHERE m.id = ?`,
);

/**
 * Run `write`, which changes many of one item's tag links, in a transaction that touches the item's
 * search-index row once. Every media_tags write rewrites that whole row through a trigger, and the cost
 * grows with the index: with the row out of the way the triggers match nothing, and it goes back once
 * at the end in the same form they produce.
 */
export function rewritingLinks<T>(mediaId: number, write: () => T): T {
  return sqlite.transaction(() => {
    dropRow.run(mediaId);
    const result = write();
    writeRow.run(mediaId);
    return result;
  })();
}
