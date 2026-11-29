// One token protects every dashboard API of both services: refused before either object is reached, with every protection
// the two dashboards had (minimum length, oversized header, missing secret, Bearer only, never in a URL or an answer).
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { allowWorkerImport, objectBinding } from '../local/host.js';
import { adminApi, handleAdmin, tokenMatches } from '../src/admin.js';
import { digestOf, frame, minidump, report } from './reports/harness.js';
import { INCIDENT } from '../src/reports/incidents.js';

allowWorkerImport();
const worker = await import('../src/worker.js');

const TOKEN = 'cfb-admin-test-token-0123456789abcdef';
const BASE = 'https://cfb-online.example.workers.dev';

function online(env = { CFB_DASHBOARD_TOKEN: TOKEN }) {
  const reached = [];
  const { binding } = objectBinding(worker.CfbReportsObject, env);
  env.REPORTS = { idFromName: binding.idFromName, get: () => ({ fetch: (input, init) => {
    const path = new URL(input instanceof Request ? input.url : input).pathname;
    if (path.startsWith('/internal/')) reached.push(['reports', path]);
    return binding.get().fetch(input, init);
  } }) };
  env.LOBBY = { idFromName: (name) => name, get: () => ({ fetch: async (input) => {
    reached.push(['lobby', new URL(input instanceof Request ? input.url : input).pathname]);
    return Response.json({ live: { online: 1 }, days: 30 });
  } }) };
  const fetch = (path, init = {}) => worker.routeRequest(new Request(`${BASE}${path}`, init), env, () => {});
  const admin = (path, init = {}, authorization = `Bearer ${TOKEN}`) =>
    fetch(path, { ...init, headers: { ...(authorization === null ? {} : { Authorization: authorization }), ...(init.headers ?? {}) } });
  const file = async (fields = {}, ip = '203.0.113.40') => (await fetch('/v1/incident', { method: 'POST', body: JSON.stringify(report(fields)),
    headers: { 'Content-Type': 'application/json', 'CF-Connecting-IP': ip } })).json();
  return { env, reached, fetch, admin, file };
}

// Every API of both services, with the method it takes.
const apis = (ticket) => [
  ['/admin/api/summary'], ['/admin/api/history?days=30'], ['/admin/api/incidents'], [`/admin/api/incidents/${ticket}`],
  [`/admin/api/incidents/${ticket}/log`], [`/admin/api/incidents/${ticket}/dump`],
  [`/admin/api/incidents/${ticket}/status`, { method: 'POST', body: '{"status":"investigating","fixed_version":"","player_message":""}' }],
  [`/admin/api/incidents/${ticket}`, { method: 'DELETE' }],
];

test('every API of both services is known to the one handler, and the two share no path', () => {
  const owners = apis('CFB-AAAAAA').map(([path]) => adminApi(new URL(path, BASE).pathname));
  assert.ok(owners.every(Boolean));
  assert.deepEqual(owners.map((a) => a.service), ['lobby', 'lobby', 'reports', 'reports', 'reports', 'reports', 'reports', 'reports']);
  assert.equal(adminApi('/admin/api/summary/incidents'), null);
  assert.equal(adminApi('/admin/api/incidents/summary/x'), null);
});

test('a missing, wrong, longer, shorter, Basic or oversized token is refused for every API before either object is read', async () => {
  const svc = online();
  const filed = await svc.file();
  const dump = minidump(INCIDENT.dumpChunkBytes);
  const crashed = await svc.file({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: dump.length, dump_sha256: digestOf(dump) }, '203.0.113.41');
  await svc.fetch('/v1/incident/dump', { method: 'POST', body: frame(crashed.ticket, crashed.receipt, 0, dump),
    headers: { 'Content-Type': 'application/octet-stream', 'CF-Connecting-IP': '203.0.113.41' } });
  const ended = await svc.fetch('/v1/incident', { method: 'POST', body: JSON.stringify({ op: 'incident.dump_end', proto: 1, ticket: crashed.ticket,
    receipt: crashed.receipt }), headers: { 'Content-Type': 'application/json', 'CF-Connecting-IP': '203.0.113.41' } });
  assert.equal((await ended.json()).code, 'ok');
  svc.reached.length = 0;
  const refused = [null, '', 'Bearer ', 'Bearer wrong-token-wrong-token-wrong', `Bearer ${TOKEN}x`, `Bearer ${TOKEN.slice(0, -1)}`, TOKEN,
    `Basic ${TOKEN}`, `bearer ${TOKEN}`, `Bearer ${TOKEN}${'x'.repeat(2000)}`, `Bearer ${'x'.repeat(4096)}`];
  for (const [path, init] of apis(filed.ticket)) {
    for (const authorization of refused) {
      const answer = await svc.admin(path, init, authorization);
      assert.equal(answer.status, 401, `${path} ${String(authorization).slice(0, 40)}`);
      assert.equal(answer.headers.get('WWW-Authenticate'), 'Bearer');
      assert.equal(answer.headers.get('Cache-Control'), 'no-store');
      assert.ok(!(await answer.text()).includes(TOKEN));
    }
    assert.equal((await svc.admin(`${path}${path.includes('?') ? '&' : '?'}token=${TOKEN}`, init, null)).status, 401);
  }
  assert.deepEqual(svc.reached, []);
  assert.equal(tokenMatches(`Bearer ${TOKEN}${'x'.repeat(1024)}`, `${TOKEN}${'x'.repeat(1024)}`), false, 'an oversized header is never hashed');
  for (const [path, init] of apis(crashed.ticket)) {
    const answer = await svc.admin(path, init);
    assert.equal(answer.status, 200, path);
    assert.ok(!(await answer.text()).includes(TOKEN));
  }
  assert.deepEqual([...new Set(svc.reached.map(([who]) => who))], ['lobby', 'reports']);
});

test('without the secret, or with one under 16 characters, every API answers 503 and reads nothing', async () => {
  for (const env of [{}, { CFB_DASHBOARD_TOKEN: '' }, { CFB_DASHBOARD_TOKEN: 'fifteen-chars15' }]) {
    const svc = online(env);
    for (const [path, init] of apis('CFB-AAAAAA')) {
      for (const authorization of [null, `Bearer ${env.CFB_DASHBOARD_TOKEN ?? ''}`]) {
        const answer = await svc.admin(path, init, authorization);
        assert.equal(answer.status, 503, path);
        assert.equal((await answer.json()).error, 'not_configured');
      }
    }
    assert.deepEqual(svc.reached, []);
    assert.equal((await svc.fetch('/admin')).status, 200, 'the page itself needs no token');
  }
});

test('wrong methods are refused before the token is read, for both services', async () => {
  const svc = online();
  for (const [path, method, allow] of [['/admin/api/summary', 'POST', 'GET'], ['/admin/api/history', 'DELETE', 'GET'],
    ['/admin/api/incidents', 'POST', 'GET'], ['/admin/api/incidents/CFB-AAAAAA', 'PUT', 'GET, DELETE'],
    ['/admin/api/incidents/CFB-AAAAAA/status', 'GET', 'POST'], ['/admin', 'POST', 'GET']]) {
    const answer = await svc.admin(path, { method, body: method === 'GET' ? undefined : '{}' }, null);
    assert.equal(answer.status, 405, `${method} ${path}`);
    assert.equal(answer.headers.get('Allow'), allow);
  }
  assert.deepEqual(svc.reached, []);
});

test('the right token reaches each service only through its own API, and a failing object answers 502 without detail', async () => {
  const logs = [];
  const source = { summary: async () => { throw new Error('lobby answered 500'); }, incidents: async () => { throw new Error('report store answered 500'); } };
  const env = { CFB_DASHBOARD_TOKEN: TOKEN };
  const get = (path) => new Request(`${BASE}${path}`, { headers: { Authorization: `Bearer ${TOKEN}` } });
  for (const path of ['/admin/api/summary', '/admin/api/incidents']) {
    const answer = await handleAdmin(get(path), env, source, (text) => logs.push(text));
    assert.equal(answer.status, 502);
    assert.deepEqual(await answer.json(), { error: 'unavailable' });
  }
  assert.deepEqual(logs, ['admin: metrics unavailable: lobby answered 500', 'admin: report store unavailable: report store answered 500']);
  assert.equal((await handleAdmin(get('/admin/api/incidents/not-a-ticket'), env, source)).status, 400);
  assert.equal((await handleAdmin(get('/admin/api/history?days=366'), env, source)).status, 400);
});
