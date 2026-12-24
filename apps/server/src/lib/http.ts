import path from 'node:path';
import type { Request as ExpressRequest, Response, NextFunction, RequestHandler } from 'express';

/** Express 4 doesn't forward async rejections to the error handler. */
export function wrap(fn: (req: ExpressRequest, res: Response, next: NextFunction) => Promise<unknown>): RequestHandler {
  return (req, res, next) => {
    fn(req, res, next).catch(next);
  };
}

/** Where this machine reaches a server bound to `host`. */
export function localUrl(host: string, port: number): string {
  if (host === '0.0.0.0' || host === '::') host = 'localhost';
  return `http://${host.includes(':') ? `[${host}]` : host}:${port}`;
}

export function intParam(value: string): number {
  const n = Number(value);
  if (!Number.isInteger(n) || n < 0) throw Object.assign(new Error('Invalid id'), { status: 400 });
  return n;
}

/**
 * Send a file with the given Cache-Control directives, for the browser only: everything under /api is
 * behind the login, so a shared cache in front of the server must not keep a copy.
 */
export function sendPrivate(res: Response, file: string, cacheControl: string): void {
  res.set('Cache-Control', `private, ${cacheControl}`);
  res.sendFile(file, { cacheControl: false });
}

/** Opaque pagination cursor: the sort key and tiebreakers of the last row served. */
export function encodeCursor(parts: unknown[]): string {
  return Buffer.from(JSON.stringify(parts)).toString('base64url');
}

type CursorPart = string | number | null;

const isCursorPart = (part: unknown): part is CursorPart =>
  part === null || typeof part === 'string' || typeof part === 'number';

/** The parts encodeCursor packed; anything that isn't one is a 400. */
export function decodeCursor(cursor: string): CursorPart[] {
  let parts: unknown;
  try {
    parts = JSON.parse(Buffer.from(cursor, 'base64url').toString('utf8'));
  } catch {
    parts = undefined;
  }
  if (!Array.isArray(parts) || !parts.every(isCursorPart)) {
    throw Object.assign(new Error('Invalid cursor'), { status: 400 });
  }
  return parts;
}

/** Buffer the raw body and let Bun's fetch primitives parse the multipart form. */
export async function readFormData(req: ExpressRequest) {
  const chunks: Buffer[] = [];
  for await (const chunk of req) chunks.push(chunk as Buffer);
  const request = new Request('http://localhost' + req.originalUrl, {
    method: 'POST',
    headers: { 'content-type': req.headers['content-type'] ?? '' },
    body: Buffer.concat(chunks),
  });
  return request.formData().catch((err: Error) => {
    throw Object.assign(err, { status: 400 });
  });
}

/** The File parts of a form field; string parts are dropped. */
export function formFiles(form: Awaited<ReturnType<typeof readFormData>>, field: string) {
  return form.getAll(field).filter((f) => typeof f !== 'string');
}

/**
 * A client-supplied filename made safe to join onto a directory. The name comes straight from the
 * multipart header, so a crafted request can send `../../x` and write outside the target folder.
 */
export function sanitizeFilename(name: string): string {
  // Letters and digits of any script: "東京.png" used to be stored, and searched, as "_.png".
  let safe = path.basename(name).replace(/[^\p{L}\p{N}\p{M}_.\-()[\] ]+/gu, '_');
  // Filesystems stop at 255 bytes, a CJK letter takes three, and callers put a prefix in front.
  while (Buffer.byteLength(safe) > 180) safe = safe.replace(/^./su, '');
  return safe;
}

/**
 * Start a server-sent event stream. `send` writes one JSON event; the returned cleanup hook runs
 * once the client disconnects, alongside stopping the keep-alive ping.
 */
export function openEventStream(
  req: ExpressRequest,
  res: Response,
): { send: (event: unknown) => void; onClose: (fn: () => void) => void } {
  res.writeHead(200, {
    'Content-Type': 'text/event-stream',
    'Cache-Control': 'no-cache',
    Connection: 'keep-alive',
  });
  const heartbeat = setInterval(() => res.write(': ping\n\n'), 25_000);
  const cleanups: (() => void)[] = [() => clearInterval(heartbeat)];
  req.on('close', () => {
    for (const fn of cleanups) fn();
  });
  return {
    send: (event) => res.write(`data: ${JSON.stringify(event)}\n\n`),
    onClose: (fn) => cleanups.push(fn),
  };
}
