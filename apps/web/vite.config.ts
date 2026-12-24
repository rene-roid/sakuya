import path from 'node:path';
import { defineConfig, type Plugin } from 'vite';
import { marked } from 'marked';
import react from '@vitejs/plugin-react';
import tailwindcss from '@tailwindcss/vite';
import pkg from '../../package.json';
// Relative, not @sakuya/shared/config: Vite bundles relative imports of its config, while a bare
// workspace import would be handed to Node as raw TypeScript.
import { loadConfig } from '../../packages/shared/src/config';
import { unsupportedBunMessage } from '../../packages/shared/src/runtime';

// Under an old Bun the /api proxy below buffers video without bound (see runtime.ts). Node-hosted
// Vite has no Bun version and passes.
const tooOld = unsupportedBunMessage();
if (tooOld) throw new Error(tooOld);

const fromHere = (dir: string) => path.resolve(import.meta.dirname, dir);

// Same sakuya.config.json as the server, so changing server.port or server.host there can't leave
// the proxy pointing at the old address. Read-only: the server side creates the file.
const { config } = loadConfig();

// Connect to the server over loopback when it listens on every interface; otherwise to the one
// address it bound. IPv6 literals need brackets in a URL.
const wildcard = config.server.host === '0.0.0.0' || config.server.host === '::';
const apiHost = wildcard ? '127.0.0.1' : config.server.host;

// Release notes ship as HTML: each src/releases/*.md import becomes its rendered markup, so the
// markdown parser stays out of the bundle.
const markdown: Plugin = {
  name: 'markdown-html',
  transform(src, id) {
    if (id.split('?')[0].endsWith('.md'))
      return `export default ${JSON.stringify(marked.parse(src, { async: false }))};`;
  },
};

// The stylesheet is what names the font, so without this the text paints before the download starts.
const preloadFont: Plugin = {
  name: 'preload-font',
  transformIndexHtml: (_html, { bundle }) =>
    Object.keys(bundle ?? {})
      .filter((file) => /inter-latin-wght-normal.*\.woff2$/.test(file))
      .map((file) => ({
        tag: 'link',
        attrs: { rel: 'preload', href: `/${file}`, as: 'font', type: 'font/woff2', crossorigin: '' },
      })),
};

export default defineConfig({
  plugins: [react(), tailwindcss(), markdown, preloadFont],
  define: { __APP_VERSION__: JSON.stringify(pkg.version) },
  server: {
    // The web UI is useless on the network without the API behind it, and the API is exposed on
    // purpose when server.host is — so the two follow one setting.
    host: config.server.host,
    port: config.web.port,
    // What run.sh serves the app with, so it answers to the whole network, and it knows nothing of the
    // login. Left alone, Vite hands out any file of the repository: sakuya.config.json with the
    // password in it, and apps/server/data with the database.
    fs: {
      allow: ['index.html', 'src', 'node_modules', '../../packages/shared/src', '../../node_modules'].map(fromHere),
    },
    // Vite's own default lets a page on any other port of this machine read answers, /api included.
    cors: false,
    proxy: {
      '/api': {
        target: `http://${apiHost.includes(':') ? `[${apiHost}]` : apiHost}:${config.server.port}`,
        changeOrigin: true,
        // The login limit counts attempts per device, so the server has to know which one is asking.
        xfwd: true,
      },
    },
  },
});
