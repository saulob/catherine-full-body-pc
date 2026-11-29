// The unified Worker's routes: WebSocket upgrades reach the lobby object, /v1 and / the report routes, /admin the one
// dashboard, anything else 404, and no route of one service is answered by the other.
import assert from 'node:assert/strict';
import { mock, test } from 'node:test';

import { objectBinding } from '../local/host.js';
import { DurableObjectState } from './support/hibernation.js';
import { report } from './reports/harness.js';

const worker = await import('../src/worker.js');

mock.timers.enable({ apis: ['Date'], now: 1_700_000_000_000 });

const TOKEN = 'cfb-routing-test-token-0123456789';
const BASE = 'https://cfb-online.example.workers.dev';

// Both objects behind one env, each counting what reaches it.
async function online() {
  const state = new DurableObjectState();
  const lobbyObject = await state.wake();
  const env = { CFB_DASHBOARD_TOKEN: TOKEN };
  const reached = { lobby: [], reports: [] };
  // As the runtime does, the object always receives a Request, whatever the stub was given.
  env.LOBBY = { idFromName: (name) => name, get: () => ({ fetch: (input, init) => {
    const request = input instanceof Request ? input : new Request(input, init);
    reached.lobby.push(new URL(request.url).pathname);
    return lobbyObject.fetch(request);
  } }) };
  const { binding, object: reportsObject } = objectBinding(worker.CfbReportsObject, env);
  env.REPORTS = { idFromName: binding.idFromName, get: () => ({ fetch: (input, init) => {
    reached.reports.push(new URL(input instanceof Request ? input.url : input).pathname);
    return binding.get().fetch(input, init);
  } }) };
  const fetch = (path, init = {}) => worker.routeRequest(new Request(`${BASE}${path}`, init), env, () => {});
  const upgrade = (path, ip = '203.0.113.7') => fetch(path, { headers: { Upgrade: 'websocket', 'CF-Connecting-IP': ip } });
  return { env, state, lobbyObject, reportsObject, reached, fetch, upgrade };
}

test('the route table: admin first, then WebSocket upgrades, then the report routes, else nothing', () => {
  const kind = (path, headers = {}) => worker.routeKind(new Request(`${BASE}${path}`, { headers }));
  const ws = { Upgrade: 'websocket' };
  assert.deepEqual(['/admin', '/admin/', '/admin/app.js', '/admin/api/summary', '/admin/api/incidents'].map((p) => kind(p)), Array(5).fill('admin'));
  assert.equal(kind('/admin/api/summary', ws), 'admin');
  for (const path of ['/', '/v1/service', '/v1/incident', '/rooms', '/lobby']) assert.equal(kind(path, ws), 'lobby', path);
  assert.equal(kind('/', { Upgrade: 'WebSocket' }), 'lobby');
  for (const path of ['/', '/v1/service', '/v1/incident', '/v1/incident/dump', '/v1/anything']) assert.equal(kind(path), 'reports', path);
  for (const path of ['/v1', '/v1x/service', '/adminx', '/administrator', '/metrics/summary', '/internal/incidents', '/incidents',
    '/favicon.ico', '/ws']) {
    assert.equal(kind(path), 'none', path);
  }
});

test('a WebSocket upgrade reaches the lobby object on any path but /admin, and the lobby answers hello as before', async () => {
  const { upgrade, reached, state, lobbyObject } = await online();
  for (const path of ['/', '/v1/service', '/somewhere']) {
    const response = await upgrade(path);
    assert.equal(response.status, 101, path);
  }
  assert.deepEqual(reached.lobby, ['/', '/v1/service', '/somewhere']);
  assert.deepEqual(reached.reports, []);
  const ws = state.sockets.at(-1);
  state.deliver(lobbyObject, ws, JSON.stringify({ op: 'hello', seq: 1, proto: 1, game: 'CatherineFullBody', build: 'CUSA15036-1.01',
    account: '4242', secret: 'ab'.repeat(32), name: 'Router' }));
  const hello = JSON.parse(ws.sent.find((m) => typeof m === 'string' && m.startsWith('{"re":1')));
  assert.equal(hello.code, 'ok');
  assert.deepEqual(Object.keys(hello).sort(), ['account', 'backend', 'capabilities', 'code', 'friend_code', 'ip', 'name', 're', 'time']);
  state.deliver(lobbyObject, ws, 'ping');
  assert.equal(ws.sent.at(-1), 'pong');
  const admin = await upgrade('/admin/api/summary');
  assert.equal(admin.status, 401);
  assert.equal(reached.lobby.length, 3);
});

test('the report routes answer as the report service did, with the unified identity, and never reach the lobby', async () => {
  const { fetch, reached } = await online();
  for (const path of ['/', '/v1/service']) {
    const identity = await fetch(path);
    assert.equal(identity.status, 200);
    assert.deepEqual(await identity.json(), { code: 'ok', service: 'cfb-online', proto: 1, features: ['online'] });
    assert.equal(identity.headers.get('Cache-Control'), 'no-store');
  }
  const filed = await (await fetch('/v1/incident', { method: 'POST', body: JSON.stringify(report()),
    headers: { 'Content-Type': 'application/json', 'CF-Connecting-IP': '203.0.113.9' } })).json();
  assert.equal(filed.code, 'ok');
  assert.equal(filed.service, 'cfb-online');
  assert.match(filed.ticket, /^CFB-[A-HJ-NP-Z2-9]{6}$/);
  assert.match(filed.receipt, /^[0-9a-f]{64}$/);
  assert.equal((await fetch('/v1/incident')).status, 405);
  assert.equal((await fetch('/v1/incident/dump')).status, 405);
  assert.equal((await fetch('/v1/service', { method: 'POST', body: '{}' })).status, 404);
  assert.equal((await fetch('/v1/unknown')).status, 404);
  assert.deepEqual(reached.lobby, []);
  assert.deepEqual(reached.reports, ['/v1/incident']);
});

test('nothing else is served: internal routes of both objects, other paths and methods are 404 and reach no object', async () => {
  const { fetch, reached } = await online();
  for (const path of ['/metrics/summary', '/metrics/history?days=30', '/internal/incidents', '/incidents', '/rooms', '/favicon.ico',
    '/v1', '/adminx', '/administrator']) {
    const response = await fetch(path);
    assert.equal(response.status, 404, path);
    assert.equal(response.headers.get('X-Content-Type-Options'), 'nosniff', path);
    assert.equal(response.headers.get('Cache-Control'), 'no-store', path);
  }
  assert.equal((await fetch('/internal/incidents', { method: 'POST', body: '{}' })).status, 404);
  assert.deepEqual(reached, { lobby: [], reports: [] });
});

test('one /admin serves both services: the lobby API reads the lobby, the report API the report store, never the other', async () => {
  const { fetch, reached } = await online();
  const admin = (path, init = {}) => fetch(path, { ...init, headers: { Authorization: `Bearer ${TOKEN}`, ...(init.headers ?? {}) } });
  const summary = await admin('/admin/api/summary');
  assert.equal(summary.status, 200);
  assert.equal((await summary.json()).live.online, 0);
  assert.equal((await admin('/admin/api/history?days=7')).status, 200);
  assert.deepEqual(reached, { lobby: ['/metrics/summary', '/metrics/history'], reports: [] });
  const list = await admin('/admin/api/incidents');
  assert.equal(list.status, 200);
  assert.deepEqual((await list.json()).incidents, []);
  assert.equal((await admin('/admin/api/incidents/CFB-ZZZZZZ')).status, 404);
  assert.deepEqual(reached.lobby, ['/metrics/summary', '/metrics/history']);
  assert.deepEqual(reached.reports, ['/internal/incidents', '/internal/incidents/CFB-ZZZZZZ']);
  for (const path of ['/admin/api/summary/x', '/admin/api/history/7', '/admin/api/incidents/CFB-ZZZZZZ/log/x', '/admin/api/lobby',
    '/admin/api/reports', '/admin/api/metrics/summary', '/admin/api/internal/incidents']) {
    assert.equal((await admin(path)).status, 404, path);
  }
  assert.equal(reached.lobby.length, 2);
  assert.equal(reached.reports.length, 2);
});
