// Static server for the built fpvDROID web site, for use inside Docker.
// Based on fpvDROID's web/serve.mjs; the difference is that it listens on HOST (0.0.0.0 in the container) so the
// published port reaches it. It sends the cross-origin isolation headers the WebAssembly threads need.
// The browser opens http://localhost:PORT, which counts as a secure context, so WebUSB is allowed.
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { extname, join, normalize, resolve, sep } from 'node:path';

const port = Number(process.env.PORT ?? 8080);
const host = process.env.HOST ?? '0.0.0.0';
const root = resolve(process.env.SITE_DIR ?? '/srv/site');
const TYPES = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.mjs': 'text/javascript',
  '.wasm': 'application/wasm', '.css': 'text/css', '.svg': 'image/svg+xml', '.png': 'image/png',
};

createServer(async (req, res) => {
  let path;
  try {
    path = normalize(decodeURIComponent(new URL(req.url, 'http://x').pathname));
  } catch {
    return res.writeHead(400).end();
  }
  if (path === '/healthz') return res.writeHead(200).end('ok');
  const file = join(root, path.endsWith('/') ? path + 'index.html' : path);
  if (file !== root && !file.startsWith(root + sep)) return res.writeHead(403).end();
  try {
    const body = await readFile(file);
    res.writeHead(200, {
      'Content-Type': TYPES[extname(file)] ?? 'application/octet-stream',
      'Cross-Origin-Opener-Policy': 'same-origin',
      'Cross-Origin-Embedder-Policy': 'require-corp',
      'Cache-Control': 'no-store',
    });
    res.end(body);
  } catch {
    res.writeHead(404).end('not found');
  }
}).listen(port, host, () => console.log(`fpvDROID web: open http://localhost:${port}/ in Chrome or Edge`));
