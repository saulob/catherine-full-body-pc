// Storage of both Durable Object classes: each initializes its own tables on fresh storage, starting again over the same
// storage changes no table and loses no row, and the two never share a table, so the development server may keep both in
// one SQLite file.
import assert from 'node:assert/strict';
import { join } from 'node:path';
import { test } from 'node:test';

import { objectBinding, sqliteState } from '../local/host.js';
import { startOnlineServer } from '../local/server.js';
import { DurableObjectState } from './support/hibernation.js';
import { testStorage } from './support/test_storage.js';
import { Client } from './lobby/harness.js';
import { report } from './reports/harness.js';

const worker = await import('../src/worker.js');

const tables = (all) => all(`SELECT name FROM sqlite_master WHERE type = 'table' ORDER BY name`).map((r) => r.name);
const schema = (all) => Object.fromEntries(tables(all).map((t) => [t, all(`PRAGMA table_info(${t})`).map((c) => `${c.name} ${c.type} ${c.dflt_value}`)]));
const indexes = (all) => all(`SELECT name, sql FROM sqlite_master WHERE type = 'index' ORDER BY name`);

const hello = (account) => JSON.stringify({ op: 'hello', seq: 1, proto: 1, game: 'CatherineFullBody', build: 'CUSA15036-1.01', account,
  secret: 'cd'.repeat(32), name: 'Keeper' });

test('the lobby object creates its tables on fresh storage and starts again over them without a change', async () => {
  const state = new DurableObjectState();
  const all = (query) => state.store.all(query);
  assert.deepEqual(tables(all), []);
  const first = await state.wake();
  const created = schema(all);
  for (const table of ['accounts', 'friends', 'rooms', 'members', 'matches', 'ratings', 'metrics_daily', 'meta']) assert.ok(table in created, table);
  const ws = await state.connect(first);
  state.deliver(first, ws, hello('7001'));
  assert.equal(JSON.parse(ws.sent.find((m) => m.startsWith('{"re":1'))).code, 'ok');
  const before = { schema: schema(all), indexes: indexes(all), accounts: all('SELECT * FROM accounts'), meta: all('SELECT * FROM meta') };
  for (let i = 0; i < 3; i++) {
    const changes = state.changes();
    await state.wake();
    assert.equal(state.changes(), changes, 'starting again writes nothing');
    assert.deepEqual({ schema: schema(all), indexes: indexes(all), accounts: all('SELECT * FROM accounts'), meta: all('SELECT * FROM meta') }, before);
  }
});

test('the report object creates its tables on fresh storage and starts again over them without a change', async () => {
  const state = sqliteState();
  const all = (query) => state.storage.sql.exec(query).toArray();
  assert.deepEqual(tables(all), []);
  const env = {};
  const { object: first } = objectBinding(worker.CfbReportsObject, env, state);
  const created = schema(all);
  for (const table of ['incidents', 'incident_tracking', 'incident_requests', 'incident_quota', 'incident_dumps', 'incident_dump_chunks',
    'rate_buckets', 'desk_meta']) {
    assert.ok(table in created, table);
  }
  assert.ok(created.incidents.some((c) => c.startsWith('online ')) && created.incidents.some((c) => c.startsWith('session_end ')));
  const filed = first.desk.call(JSON.stringify(report()), '203.0.113.60');
  assert.equal(filed.code, 'ok');
  const before = { schema: schema(all), indexes: indexes(all), incidents: all('SELECT * FROM incidents'), meta: all('SELECT * FROM desk_meta') };
  for (let i = 0; i < 3; i++) {
    const { object } = objectBinding(worker.CfbReportsObject, env, state);
    assert.deepEqual({ schema: schema(all), indexes: indexes(all), incidents: all('SELECT * FROM incidents'), meta: all('SELECT * FROM desk_meta') },
      before);
    const read = object.desk.call(JSON.stringify({ op: 'incident.read', proto: 1, ticket: filed.ticket, receipt: filed.receipt }), '203.0.113.60');
    assert.equal(read.code, 'ok', 'a receipt keeps working across restarts');
  }
});

test('the two classes share no table, and one --db file keeps accounts and reports across restarts of the development server', async () => {
  const lobbyState = new DurableObjectState();
  await lobbyState.wake();
  const reportState = sqliteState();
  objectBinding(worker.CfbReportsObject, {}, reportState);
  const lobbyTables = tables((q) => lobbyState.store.all(q));
  const reportTables = tables((q) => reportState.storage.sql.exec(q).toArray());
  assert.deepEqual(lobbyTables.filter((t) => reportTables.includes(t)), []);

  const storage = testStorage('cfb-online-storage-');
  const db = join(storage.dir, 'online.sqlite');
  const token = 'cfb-storage-test-token-0123456789';
  try {
    let server = await startOnlineServer({ port: 0, db, adminToken: token });
    const player = new Client(server.lobby, server.host, '203.0.113.61');
    assert.equal(player.hello().code, 'ok');
    const filed = await (await fetch(`${server.url}/v1/incident`, { method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(report()) })).json();
    assert.equal(filed.code, 'ok');
    await server.close();
    for (let i = 0; i < 2; i++) {
      server = await startOnlineServer({ port: 0, db, adminToken: token });
      assert.ok(server.lobby.accountRow(player.account), 'the account is kept');
      const list = await (await fetch(`${server.url}/admin/api/incidents`, { headers: { Authorization: `Bearer ${token}` } })).json();
      assert.deepEqual(list.incidents.map((r) => r.ticket), [filed.ticket]);
      await server.close();
    }
  } finally {
    storage.cleanup(['online.sqlite', 'online.sqlite-wal', 'online.sqlite-shm']);
  }
});
