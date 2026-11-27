#!/usr/bin/env node
// Development report service: the Worker (src/worker.js) over node:http and node:sqlite, without Cloudflare.
//   node server/reports/local/server.js [--host 127.0.0.1] [--port 8791] [--db <file>|:memory:] [--unlimited]
// Prints "listening http://<host>:<port>" once it accepts requests. Only loopback addresses are accepted for --host.
// The dashboard token comes from the CFB_DASHBOARD_TOKEN environment variable, never from the command line.
import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

import { allowWorkerImport, objectBinding, sqliteState } from './host.js';

const MOST_BODY_BYTES = 1024 * 1024;

async function readBody(req) {
  const parts = [];
  let size = 0;
  for await (const part of req) {
    size += part.length;
    if (size > MOST_BODY_BYTES) return null;
    parts.push(part);
  }
  return Buffer.concat(parts);
}

export async function startReportServer({ host = '127.0.0.1', port = 8791, db = ':memory:', unlimited = false, token = '' } = {}) {
  if (!['127.0.0.1', 'localhost', '::1'].includes(host)) throw new Error('the development server listens on loopback only');
  allowWorkerImport();
  const { CfbReportsObject, routeRequest } = await import('../src/worker.js');
  const { ReportDesk } = await import('../src/desk.js');
  const { storageHost } = await import('../src/worker.js');
  const state = sqliteState(db);
  const env = { CFB_DASHBOARD_TOKEN: token };
  const { binding } = objectBinding(CfbReportsObject, env, state, (object) => {
    if (unlimited) object.desk = new ReportDesk(storageHost(state), { limits: false });
  });
  env.REPORTS = binding;
  const server = createServer(async (req, res) => {
    try {
      const body = req.method === 'GET' || req.method === 'HEAD' ? undefined : await readBody(req);
      if (body === null) {
        res.writeHead(413).end();
        return;
      }
      const headers = new Headers();
      for (const [name, value] of Object.entries(req.headers)) if (typeof value === 'string') headers.set(name, value);
      headers.set('CF-Connecting-IP', req.socket.remoteAddress ?? '');
      const request = new Request(`http://${host}:${server.address().port}${req.url}`, { method: req.method, headers, body });
      const response = await routeRequest(request, env, () => {});
      const bytes = Buffer.from(await response.arrayBuffer());
      const out = Object.fromEntries(response.headers.entries());
      out['content-length'] = String(bytes.length);
      res.writeHead(response.status, out).end(bytes);
    } catch {
      res.writeHead(500).end();
    }
  });
  await new Promise((resolve) => server.listen(port, host, resolve));
  return { server, url: `http://${host}:${server.address().port}`, state };
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  const { values } = parseArgs({ options: {
    host: { type: 'string', default: '127.0.0.1' }, port: { type: 'string', default: '8791' }, db: { type: 'string', default: ':memory:' },
    unlimited: { type: 'boolean', default: false } } });
  const { url } = await startReportServer({ host: values.host, port: Number(values.port), db: values.db, unlimited: values.unlimited,
    token: process.env.CFB_DASHBOARD_TOKEN ?? '' });
  process.stdout.write(`listening ${url}\n`);
  process.stdin.resume();
  process.stdin.on('end', () => process.exit(0));
}
