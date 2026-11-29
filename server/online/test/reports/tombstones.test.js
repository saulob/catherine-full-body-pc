// A deleted or expired report is never made again by a repeated request, and stored limits survive storage pressure.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { PROTECTION } from '../../src/reports/abuse.js';
import { INCIDENT } from '../../src/reports/incidents.js';
import { call, makeDesk, report } from './harness.js';

const dumpAll = (desk) => JSON.stringify(desk.host.sql.all("SELECT name FROM sqlite_master WHERE type = 'table'")
  .map(({ name }) => desk.host.sql.all(`SELECT * FROM ${name}`)));
const reports = (desk) => desk.incidents.list().incidents.length;

test('a report deleted after its answer was lost is never made again, and its receipt never comes back', () => {
  const made = makeDesk();
  const sent = report({ description: 'Accepted, answer lost, then deleted' });
  const filed = call(made.desk, sent, '203.0.113.150');
  assert.equal(made.desk.deleteIncident(filed.ticket), true);
  const quota = made.desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n;
  for (const desk of [made.desk, made.reopen()]) {
    const again = call(desk, sent, '203.0.113.150');
    assert.equal(again.code, 'report_deleted');
    assert.equal(again.ticket, undefined);
    assert.equal(again.receipt, undefined);
    assert.ok(!JSON.stringify(again).includes(filed.receipt));
  }
  assert.equal(reports(made.desk), 0);
  assert.equal(made.desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n, quota);
  const tombstone = made.desk.host.sql.get('SELECT * FROM incident_requests');
  assert.deepEqual([tombstone.gone, tombstone.ticket, tombstone.sealed_receipt], [1, '', '']);
  const stored = dumpAll(made.desk);
  for (const secret of [filed.receipt, filed.ticket, sent.request_id, 'Accepted, answer lost']) assert.ok(!stored.includes(secret), secret);
  assert.equal(call(made.desk, { ...sent, description: 'Other contents under the same id' }).code, 'bad_request');
  const fresh = call(made.desk, report({ description: 'A new report the player chose to send' }), '203.0.113.151');
  assert.equal(fresh.code, 'ok');
});

test('the tombstone lasts the request\'s 24 hours and no longer', () => {
  const made = makeDesk({ limits: false });
  const sent = report();
  const filed = call(made.desk, sent);
  made.desk.deleteIncident(filed.ticket);
  made.advance(INCIDENT.requestKeptMs - 1000);
  assert.equal(call(made.desk, sent).code, 'report_deleted');
  made.advance(2000);
  call(made.desk, report());
  assert.equal(made.desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_requests WHERE gone = 1').n, 0);
});

test('a report whose content expired through retention is not made again either', () => {
  const made = makeDesk({ limits: false });
  const sent = report({ description: 'The oldest report, about to expire' });
  const first = call(made.desk, sent);
  for (let i = 0; i < INCIDENT.kept; i++) {
    made.advance(1);
    call(made.desk, report());
  }
  assert.equal(made.desk.incidents.get(first.ticket), null);
  const again = call(made.desk, sent);
  assert.equal(again.code, 'report_deleted');
  assert.ok(!JSON.stringify(again).includes(first.receipt));
  assert.equal(made.desk.incidents.list().incidents.filter((r) => r.preview.startsWith('The oldest report')).length, 0);
});

test('deletion and recovery interleaved on two objects over one storage never bring a report back', () => {
  const made = makeDesk({ limits: false });
  const [a, b] = [made.reopen(), made.reopen()];
  const sent = report({ description: 'Raced between deletion and recovery' });
  const filed = call(a, sent);
  assert.equal(call(b, sent).ticket, filed.ticket);
  a.deleteIncident(filed.ticket);
  assert.equal(call(b, sent).code, 'report_deleted');
  assert.equal(call(a, sent).code, 'report_deleted');
  assert.equal(b.deleteIncident(filed.ticket), false);
  assert.equal(reports(a), 0);
});

test('repeats of a request have their own limit: they never become an unlimited way in', () => {
  const made = makeDesk();
  const sent = report();
  call(made.desk, sent, '203.0.113.160');
  for (let i = 0; i < PROTECTION.incidentRepeatAddress.burst; i++) assert.equal(call(made.reopen(), sent, '203.0.113.160').code, 'ok');
  assert.equal(call(made.reopen(), sent, '203.0.113.160').code, 'limit');
  assert.equal(call(made.reopen(), sent, '203.0.113.161').code, 'ok');
});

test('a full bucket table refuses new addresses and never drops an active bucket, across restarts', () => {
  const rows = 12;
  const made = makeDesk({ limitRows: rows });
  const filed = call(made.desk, report(), '203.0.113.170');
  const read = (desk, address) => call(desk, { op: 'incident.read', ticket: filed.ticket, receipt: filed.receipt }, address).code;
  for (let i = 0; i < PROTECTION.incidentReadAddress.burst; i++) assert.equal(read(made.desk, '198.51.100.1'), 'ok');
  assert.equal(read(made.desk, '198.51.100.1'), 'limit');
  let address = 2;
  while (read(made.reopen(), `198.51.100.${address}`) === 'ok') address += 1;
  assert.equal(made.desk.durable.count(), rows);
  for (let i = 0; i < 30; i++) assert.equal(read(made.reopen(), `192.0.2.${i}`), 'limit');
  assert.equal(made.desk.durable.count(), rows);
  assert.equal(read(made.reopen(), '198.51.100.1'), 'limit');
  assert.equal(call(made.reopen(), report(), '192.0.2.200').code, 'limit');

  // A refilled bucket is the same as none: it goes, and only then is there room. The spent one stays.
  made.advance(1000);
  assert.equal(read(made.reopen(), '192.0.2.50'), 'limit');
  made.advance(31 * 1000);
  assert.equal(read(made.reopen(), '192.0.2.50'), 'ok');
  const spent = made.desk.durable.key('incidentReadAddress', '198.51.100.1');
  assert.ok(made.desk.host.sql.get('SELECT tokens FROM rate_buckets WHERE key = ?', spent).tokens < 2);
});

test('a bucket goes only once its own window has refilled it', () => {
  const made = makeDesk();
  const address = '203.0.113.180';
  for (let i = 0; i < PROTECTION.incidentAddress.burst; i++) call(made.desk, { op: 'incident.file', proto: 1 }, address);
  assert.equal(call(made.reopen(), report(), address).code, 'limit');
  const refill = (PROTECTION.incidentAddress.burst / PROTECTION.incidentAddress.perSecond) * 1000;
  made.advance(refill - 60 * 1000);
  made.desk.durable.prune(made.desk.host.now());
  const key = made.desk.durable.key('incidentAddress', address);
  assert.ok(made.desk.host.sql.get('SELECT 1 AS x FROM rate_buckets WHERE key = ?', key));
  made.advance(61 * 1000);
  made.desk.durable.prune(made.desk.host.now());
  assert.equal(made.desk.host.sql.get('SELECT 1 AS x FROM rate_buckets WHERE key = ?', key), undefined);
});

test('the daily quota holds through restarts and bucket expiry', () => {
  const made = makeDesk();
  const address = '203.0.113.190';
  for (let hour = 0; hour < 5; hour++) {
    const desk = made.reopen();
    assert.equal(call(desk, report(), address).code, 'ok');
    assert.equal(call(desk, report(), address).code, 'ok');
    made.advance(3600 * 1000 + 1);
  }
  made.desk.durable.prune(made.desk.host.now());
  assert.equal(made.desk.durable.count(), 0);
  assert.equal(call(made.reopen(), report(), address).code, 'incident_daily_limit');
  made.advance(19 * 3600 * 1000);
  assert.equal(call(made.reopen(), report(), address).code, 'ok');
});
