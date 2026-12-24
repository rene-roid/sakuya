import fs from 'node:fs';
import { sqlite } from '../db';
import { chunkIds } from '../lib/mediaByIds';
import { thumbPathFor } from './thumbnailer';
import { transcodePathFor } from './transcoder';
import { spritePathFor } from './videoSprite';
import { refreshUsageCounts } from './tagger';
import { characterCropDirFor } from './characters';

/** Each row costs a search-index delete and one per tag link; 100 keep a step well under 100 ms. */
const STEP = 100;

/**
 * Remove media rows and everything derived from them: tag links, board memberships, tag vetoes and
 * character detections (FK cascade), the search index row (trigger), a library cover pointing at
 * them, and the cached thumbnail, sprite, transcode and character crops on disk. The source file
 * itself is the caller's call — a pruned file is already gone, and a folder detach must leave it alone.
 *
 * Every delete path used to hand-roll a subset of this, so tag usage counts went stale after any
 * delete (the tag sidebar kept offering tags whose only media was gone) and a scan prune leaked
 * transcodes.
 *
 * It works in steps, each its own transaction, and lets requests in between them: deleting a
 * 100k-item library in one go froze the server for over 20 s. `alongside` runs inside each step's
 * transaction with the ids it removes.
 *
 * media rows go before media_tags on purpose: the media_tags delete trigger rewrites the search-index
 * row of the affected media, once per link, unless the media is already gone.
 */
export async function removeMediaRows(ids: number[], alongside?: (part: number[]) => void): Promise<void> {
  const touchedTags = new Set<number>();
  try {
    for (const part of chunkIds(ids, STEP)) {
      const placeholders = part.map(() => '?').join(',');
      sqlite.transaction(() => {
        alongside?.(part);
        const tagRows = sqlite
          .query(`SELECT DISTINCT tag_id FROM media_tags WHERE media_id IN (${placeholders})`)
          .all(...part) as { tag_id: number }[];
        for (const row of tagRows) touchedTags.add(row.tag_id);
        sqlite.query(`DELETE FROM media WHERE id IN (${placeholders})`).run(...part);
        sqlite.query(`DELETE FROM media_tags WHERE media_id IN (${placeholders})`).run(...part);
        sqlite
          .query(`UPDATE libraries SET thumbnail_media_id = NULL WHERE thumbnail_media_id IN (${placeholders})`)
          .run(...part);
      })();
      for (const id of part) {
        fs.rm(thumbPathFor(id), { force: true }, () => {});
        fs.rm(transcodePathFor(id), { force: true }, () => {});
        fs.rm(characterCropDirFor(id), { recursive: true, force: true }, () => {});
        fs.rm(spritePathFor(id), { force: true }, () => {});
      }
      await Bun.sleep(0);
    }
  } finally {
    refreshUsageCounts([...touchedTags]);
  }
}
