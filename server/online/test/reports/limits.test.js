// Limits that hold across evictions of the Durable Object, and what a repeated report request may and may not reveal.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { PROTECTION } from '../../src/reports/abuse.js';
import { INCIDENT } from '../../src/reports/incidents.js';
import { call, makeDesk, report } from './harness.js';

const claim = (filed) => ({ ticket: filed.ticket, receipt: filed.receipt });
const dumpAll = (desk) => JSON.stringify(desk.host.sql.all("SELECT name FROM sqlite_master WHERE type = 'table'")
  .map(({ name }) => desk.host.sql.all(`SELECT * FROM ${name}`)));

test('every limit holds after the object is evicted and rebuilt over the same storage', () => {
  const made = makeDesk();
  const address = '203.0.113.80';
  const filed = call(made.desk, report(), address);
  const lookups = [
    ['incident.status', { reports: [claim(filed)] }, PROTECTION.incidentStatusAddress.burst],
    ['incident.read', claim(filed), PROTECTION.incidentReadAddress.burst],
    ['incident.feedback', { ...claim(filed), revision: 1, result: 'fixed' }, PROTECTION.incidentFeedbackAddress.burst],
    ['incident.dump', claim(filed), PROTECTION.incidentDumpAddress.burst],
  ];
  for (const [op, body, burst] of lookups) {
    let desk = made.reopen();
    for (let i = 0; i < burst; i++) {
      if (i % 3 === 0) desk = made.reopen();
      assert.notEqual(call(desk, { op, ...body }, address).code, 'limit', `${op} ${i}`);
    }
    assert.equal(call(made.reopen(), { op, ...body }, address).code, 'limit', op);
    assert.notEqual(call(made.reopen(), { op, ...body }, '198.51.100.81').code, 'limit', op);
  }
  let desk = made.reopen();
  for (let i = 0; i < PROTECTION.incidentAddress.burst; i++) {
    desk = made.reopen();
    call(desk, { op: 'incident.file', proto: 1 }, '203.0.113.90');
  }
  assert.equal(call(made.reopen(), report(), '203.0.113.90').code, 'limit');
});

test('stored limits refill with time and their rows expire; the table stays bounded', () => {
  const made = makeDesk({ limitRows: 40 });
  const filed = call(made.desk, report(), '203.0.113.95');
  for (let i = 0; i < PROTECTION.incidentReadAddress.burst; i++) call(made.reopen(), { op: 'incident.read', ...claim(filed) }, '203.0.113.95');
  assert.equal(call(made.reopen(), { op: 'incident.read', ...claim(filed) }, '203.0.113.95').code, 'limit');
  made.advance(1000 / PROTECTION.incidentReadAddress.perSecond);
  assert.equal(call(made.reopen(), { op: 'incident.read', ...claim(filed) }, '203.0.113.95').code, 'ok');
  for (let i = 0; i < 120; i++) {
    made.advance(PROTECTION.pruneEveryMs);
    call(made.desk, { op: 'incident.status', reports: [] }, `198.18.${i >> 8}.${i & 255}`);
  }
  assert.ok(made.desk.durable.count() <= 41, String(made.desk.durable.count()));
  made.advance(PROTECTION.storedIdleMs + 1);
  call(made.desk, { op: 'incident.status', reports: [] }, '192.0.2.200');
  assert.equal(made.desk.durable.count(), 2);
});

test('limits are taken atomically: two objects over one storage never pass more than the burst', () => {
  const made = makeDesk();
  const filed = call(made.desk, report(), '203.0.113.96');
  const objects = [made.reopen(), made.reopen(), made.reopen()];
  let passed = 0;
  for (let i = 0; i < 3 * PROTECTION.incidentStatusAddress.burst; i++) {
    if (call(objects[i % 3], { op: 'incident.status', reports: [claim(filed)] }, '203.0.113.97').code === 'ok') passed += 1;
  }
  assert.equal(passed, PROTECTION.incidentStatusAddress.burst);
  const desk = made.reopen();
  const blocked = desk.durable.take([['incidentAll', 'all'], ['incidentStatusAddress', '203.0.113.97']], desk.host.now());
  assert.equal(blocked, false);
  const after = desk.durable.take([['incidentAll', 'all'], ['incidentStatusAddress', '203.0.113.98']], desk.host.now());
  assert.equal(after, true);
});

test('no address and no secret is stored in the limits, quotas or requests', () => {
  const { desk } = makeDesk();
  const sent = report();
  const filed = call(desk, sent, '203.0.113.123');
  call(desk, { op: 'incident.status', reports: [claim(filed)] }, '2001:db8:aa:bb::1');
  const stored = dumpAll(desk);
  for (const secret of ['203.0.113', '2001:db8', filed.receipt, sent.request_id]) assert.ok(!stored.includes(secret), secret);
});

test('a lost answer is recovered even when the limits are spent, and the quota is not charged twice', () => {
  const made = makeDesk();
  const address = '203.0.113.100';
  const sent = report();
  const first = call(made.desk, sent, address);
  call(made.desk, report(), address);
  assert.equal(call(made.desk, report(), address).code, 'incident_hourly_limit');
  for (let i = 0; i < PROTECTION.incidentAddress.burst; i++) call(made.desk, report(), address);
  const again = call(made.reopen(), sent, address);
  assert.equal(again.code, 'ok');
  assert.equal(again.ticket, first.ticket);
  assert.equal(again.receipt, first.receipt);
  assert.equal(made.desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n, 2);
});

test('a request id only gives back its own report: other fields, other ids and other operations get nothing', () => {
  const made = makeDesk({ limits: false });
  const sent = report();
  const filed = call(made.desk, sent);
  const other = call(made.desk, { ...sent, request_id: 'f'.repeat(32) });
  assert.notEqual(other.ticket, filed.ticket);
  assert.notEqual(other.receipt, filed.receipt);
  assert.equal(call(made.desk, { ...sent, description: 'Changed after the fact' }).code, 'bad_request');
  assert.equal(call(made.desk, { ...sent, log_text: 'other log\n' }).code, 'bad_request');
  assert.equal(call(made.desk, { ...sent, dump_file: 'catherine_full_body_012.dmp', dump_bytes: 100, dump_sha256: 'a'.repeat(64) }).code,
    'bad_request');
  for (const op of ['incident.read', 'incident.dump', 'incident.dump_end']) {
    assert.equal(call(made.desk, { op, ticket: filed.ticket, receipt: sent.request_id }).code, 'bad_request', op);
    assert.equal(call(made.desk, { op, ticket: filed.ticket, request_id: sent.request_id }).code, 'bad_request', op);
  }
  assert.equal(call(made.desk, { op: 'incident.status', reports: [{ ticket: filed.ticket, receipt: sent.request_id.repeat(2) }] }).reports.length, 0);
  assert.ok(!JSON.stringify([made.desk.incidentList(), made.desk.incidentForAdmin(filed.ticket)]).includes(sent.request_id));
  made.advance(INCIDENT.requestKeptMs + 1);
  const late = call(made.desk, sent);
  assert.equal(late.code, 'ok');
  assert.notEqual(late.ticket, filed.ticket);
  assert.equal(late.replayed, undefined);
});

test('the internal error path logs no request content', () => {
  const { desk, logs } = makeDesk();
  const sent = report();
  desk.incidents.file = () => {
    throw new Error('disk full');
  };
  assert.equal(call(desk, sent).code, 'internal');
  assert.ok(logs.length === 1 && !logs[0].includes(sent.request_id) && !logs[0].includes(sent.log_text.trim()));
});
