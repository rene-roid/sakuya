import fs from 'node:fs';
import path from 'node:path';
import { gzipSync } from 'node:zlib';
import express, { type Express } from 'express';

/**
 * The desktop app ships the built web UI next to the server, with no Vite or nginx in front, so the
 * server serves it itself — public, like nginx does, since the login screen is part of it.
 */
export function serveWebUi(app: Express, webDist: string): void {
  if (!fs.existsSync(webDist)) return;

  // Vite puts a content hash in every name under assets/, so a browser never has to ask twice.
  const assets = path.join(webDist, 'assets');
  const gzipped = new Map<string, Buffer>();
  app.get(/^\/assets\/([\w.-]+\.(?:js|css))$/, (req, res, next) => {
    const file = path.join(assets, req.params[0]);
    if (!req.acceptsEncodings('gzip') || !fs.existsSync(file)) return next();
    let body = gzipped.get(file);
    if (!body) gzipped.set(file, (body = gzipSync(fs.readFileSync(file))));
    res.type(path.extname(file));
    res.set({
      'Content-Encoding': 'gzip',
      'Cache-Control': 'public, max-age=31536000, immutable',
      Vary: 'Accept-Encoding',
    });
    res.send(body);
  });
  app.use('/assets', express.static(assets, { maxAge: '1y', immutable: true }), (_req, res) => {
    // Not index.html: the browser would run a missing chunk's HTML as a script.
    res.status(404).end();
  });
  app.use(express.static(webDist));
  app.get(/^(?!\/api\/)/, (_req, res) => res.sendFile(path.join(webDist, 'index.html')));
}
