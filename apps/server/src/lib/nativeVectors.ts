import fs from 'node:fs';
import path from 'node:path';
import { dlopen, FFIType, suffix } from 'bun:ffi';

type Score = (rows: Uint16Array, query: Float32Array, count: number, dims: number, scores: Float64Array) => void;

function load(): Score | null {
  const file = path.resolve(import.meta.dir, `../../native/build/vectors.${suffix}`);
  if (!fs.existsSync(file)) return null;
  try {
    const { symbols } = dlopen(file, {
      vectors_supported: { args: [], returns: FFIType.i32 },
      vectors_score: {
        args: [FFIType.ptr, FFIType.ptr, FFIType.i32, FFIType.i32, FFIType.ptr],
        returns: FFIType.void,
      },
    });
    return symbols.vectors_supported() ? symbols.vectors_score : null;
  } catch (err) {
    // Built for another system, say. Search works without it.
    console.warn(`[sakuya] native vector search not loaded: ${(err as Error).message}`);
    return null;
  }
}

/** Scores every row against the query in C (native/vectors.c), or null where that isn't available. */
export const scoreNative = load();
