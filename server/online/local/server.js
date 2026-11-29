#!/usr/bin/env node
// Development server: the cfb-online Worker (src/worker.js) on one port over node:http and node:sqlite, without Cloudflare.
//   node server/online/local/server.js [--host 127.0.0.1] [--port 8790] [--db <file>|:memory:] [--unlimited] [--verbose]
//                                      [--seed-friends <identity.ini> --seed-friends <identity.ini>]
//                                      [--test-observed-address] [--test-admin]
// The first line on stdout is "listening http://<host>:<port>", printed once everything accepts requests; log lines follow.
// Lobby clients use ws://<host>:<port>/, the launcher's reports http://<host>:<port>/v1/..., the dashboard /admin.
// Storage is in memory unless --db names a file, which then holds both objects' tables (their names never collide):
// accounts, friend codes, friends, ratings and reports survive restarts; rooms never do.
// Loopback clients are exempt from the lobby's per-address limits; --unlimited lifts the report desk's limits. Only
// loopback clients reach /v1 and /admin, whatever --host is; other hosts are for LAN lobby clients.
// The dashboard token comes from CFB_DASHBOARD_TOKEN, or with --test-admin from CFB_TEST_ADMIN_TOKEN (16 characters or
// more), never from the command line. With --test-observed-address a loopback client may connect to /?observed=<address>
// and be treated as coming from it, which is how the tests stand in for a public network.
// When stdin is a pipe, its end stops the server (a parent process closes it to stop us).
import { readFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { Socket } from 'node:net';
import { pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

import { answerMetrics } from '../src/lobby/internal.js';
import { LIMITS, Lobby } from '../src/lobby/lobby.js';
import { LocalConn, LocalHost, allowWorkerImport, objectBinding, sqliteState, sqliteStore } from './host.js';
import { upgrade } from './ws.js';

const MOST_BODY_BYTES = 1024 * 1024;
const LOOPBACK = new Set(['127.0.0.1', '::1', '::ffff:127.0.0.1']);

export const isLoopback = (address) => LOOPBACK.has(address ?? '');

// What a log line may show of a client message: never the secret.
function describe(text) {
  try {
    const msg = JSON.parse(text);
    if (msg && typeof msg === 'object') {
      if ('secret' in msg) msg.secret = '<hidden>';
      if ('code' in msg) msg.code = '<hidden>';
      if ('private_code' in msg) msg.private_code = '<hidden>';
      return JSON.stringify(msg).slice(0, 300);
    }
  } catch {
    // Not JSON: shown as is below.
  }
  return text.slice(0, 120);
}

// A client's online_identity.ini (src/net/identity.cpp): account and secret.
export function readIdentity(file, name) {
  const lines = readFileSync(file, 'utf8').split(/\r?\n/);
  const values = Object.fromEntries(lines.map((line) => line.split('=')).filter((kv) => kv.length === 2));
  if (!/^[1-9][0-9]{0,19}$/.test(values.account ?? '') || !/^[0-9a-f]{64}$/.test(values.secret ?? '')) {
    throw new Error(`${file} is not an online identity`);
  }
  return { account: values.account, secret: values.secret, name };
}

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

// The lobby here is not a Durable Object (Node has no WebSocketPair), so its binding answers only the internal metrics
// routes, with the same code the object uses.
function lobbyBinding(lobby) {
  const stub = {
    fetch: async (input, init) => answerMetrics(lobby, input instanceof Request ? input : new Request(input, init))
      ?? new Response('Not found', { status: 404 }),
  };
  return { idFromName: (name) => name, get: () => stub };
}

export async function startOnlineServer({ host: address = '127.0.0.1', port = 8790, db = ':memory:', unlimited = false,
  verbose = false, seedFriends = [], testObservedAddress = false, adminToken = '', log = () => {} } = {}) {
  allowWorkerImport();
  const worker = await import('../src/worker.js');
  const { ReportDesk } = await import('../src/reports/desk.js');

  const host = new LocalHost(sqliteStore(db), { log });
  const lobby = new Lobby(host, { local: true });
  host.onAlarm = () => lobby.alarm();
  const ghosts = lobby.clearRooms();
  if (seedFriends.length === 2) {
    lobby.seedFriends(seedFriends[0], seedFriends[1]);
    log('Lobby: test friends seeded');
  }
  if (db !== ':memory:') {
    const stats = lobby.stats();
    log(`Lobby: persistent test state ${db}`);
    log(`Lobby: loaded ${stats.accounts} accounts, ${stats.friendships} friendships, ${stats.requests} pending requests` +
      (ghosts ? `; ${ghosts} rooms of the previous run removed` : ''));
  }

  const state = sqliteState(db);
  const env = { CFB_DASHBOARD_TOKEN: adminToken ?? '', LOBBY: lobbyBinding(lobby) };
  const { binding, object: reports } = objectBinding(worker.CfbReportsObject, env, state, (object) => {
    if (unlimited) object.desk = new ReportDesk(worker.storageHost(state), { limits: false });
  });
  env.REPORTS = binding;

  const server = createServer(async (req, res) => {
    try {
      const remote = req.socket.remoteAddress ?? '';
      if (!isLoopback(remote)) {
        res.writeHead(403, { 'Content-Type': 'text/plain; charset=utf-8' }).end('Only the lobby is served beyond loopback.\n');
        return;
      }
      const body = req.method === 'GET' || req.method === 'HEAD' ? undefined : await readBody(req);
      if (body === null) {
        res.writeHead(413).end();
        return;
      }
      const headers = new Headers();
      for (const [name, value] of Object.entries(req.headers)) if (typeof value === 'string') headers.set(name, value);
      headers.set('CF-Connecting-IP', remote);
      const request = new Request(`http://${address}:${server.address().port}${req.url}`, { method: req.method, headers, body });
      const response = await worker.routeRequest(request, env, (text) => log(text));
      const bytes = Buffer.from(await response.arrayBuffer());
      const out = Object.fromEntries(response.headers.entries());
      out['content-length'] = String(bytes.length);
      res.writeHead(response.status, out).end(bytes);
    } catch (error) {
      log(`http: ${error?.message ?? error}`);
      if (!res.headersSent) res.writeHead(500);
      res.end();
    }
  });

  // Sockets closing after close() was called never reach the lobby: its database is closed.
  let stopping = false;
  server.on('upgrade', (req, socket) => {
    const remote = req.socket.remoteAddress?.replace(/^::ffff:/, '') ?? '';
    const observed = testObservedAddress && remote === '127.0.0.1' ? new URL(req.url, 'ws://lobby').searchParams.get('observed') : null;
    const ip = observed ?? remote;
    const first = lobby.admit(ip);
    if (!first) {
      socket.end('HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\n\r\n');
      return;
    }
    let conn = null;
    const transport = upgrade(req, socket, {
      maxMessage: LIMITS.frameBytes,
      onText(text) {
        if (text === 'ping') {
          conn.notePing();
          return transport.send('pong');
        }
        if (verbose) log(`<- ${first.cid} ${describe(text)}`);
        lobby.message(conn, text);
      },
      onBinary(bytes) {
        lobby.binary(conn, new Uint8Array(bytes));
      },
      onClose() {
        if (!conn || stopping) return;
        lobby.closed(conn);
        host.conns.delete(conn);
        log(`socket ${first.cid} closed (${host.conns.size} open)`);
      },
    });
    if (!transport) {
      socket.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      return;
    }
    const send = transport.send;
    transport.send = (text) => {
      if (verbose) log(`-> ${first.cid} ${describe(text)}`);
      send(text);
    };
    conn = new LocalConn(host, transport);
    conn.setAttachment(first);
    host.conns.add(conn);
    log(`socket ${first.cid} from ${ip} (${host.conns.size} open)`);
  });

  await new Promise((resolve) => server.listen(port, address, resolve));
  const chosen = server.address().port;
  return {
    port: chosen,
    url: `http://${address}:${chosen}`,
    server,
    lobby,
    host,
    reports,
    state,
    close: () => new Promise((done) => {
      stopping = true;
      host.onAlarm = null;
      clearTimeout(host.timer);
      for (const conn of host.conns) conn.close(1001, 'server stopping');
      server.close(() => {
        host.sql.close();
        state.store.close();
        done();
      });
      server.closeAllConnections?.();
    }),
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { values } = parseArgs({
    options: {
      host: { type: 'string', default: '127.0.0.1' },
      port: { type: 'string', default: '8790' },
      db: { type: 'string', default: ':memory:' },
      unlimited: { type: 'boolean', default: false },
      verbose: { type: 'boolean', default: false },
      'seed-friends': { type: 'string', multiple: true, default: [] },
      'test-observed-address': { type: 'boolean', default: false },
      'test-admin': { type: 'boolean', default: false },
    },
  });
  const seeds = values['seed-friends'];
  if (seeds.length !== 0 && seeds.length !== 2) throw new Error('--seed-friends takes two identity files');
  const adminToken = values['test-admin'] ? process.env.CFB_TEST_ADMIN_TOKEN ?? '' : process.env.CFB_DASHBOARD_TOKEN ?? '';
  if (values['test-admin'] && adminToken.length < 16) throw new Error('--test-admin needs CFB_TEST_ADMIN_TOKEN of 16 characters or more');
  const stamp = () => new Date().toISOString().slice(11, 23);
  // Nothing may come before the listening line: the tests read the address from the first line.
  let held = [];
  const log = (text) => {
    const line = `${stamp()} ${text}`;
    if (held) held.push(line);
    else console.log(line);
  };
  const started = await startOnlineServer({ host: values.host, port: Number(values.port), db: values.db, unlimited: values.unlimited,
    verbose: values.verbose, testObservedAddress: values['test-observed-address'], adminToken,
    seedFriends: seeds.map((file, i) => readIdentity(file, `Client${'AB'[i]}`)), log });
  process.stdout.write(`listening ${started.url}\n`);
  for (const line of held) console.log(line);
  held = null;
  log(`Catherine online service on ws://${values.host}:${started.port}/ and ${started.url} (database ${values.db}); Ctrl+C stops it`);
  if (process.stdin instanceof Socket && !process.stdin.isTTY) {
    process.stdin.resume();
    process.stdin.on('end', () => process.exit(0));
  }
}
