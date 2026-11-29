// Deployed data under this code: reports, receipts, pending requests, statuses, answers, dumps and tombstones written by
// the code of the first release (test/legacy/v1, copied unchanged from commit 7b22c68), then read by this one over the same
// SQLite storage, opened again and again.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { ReportDesk } from '../../src/reports/desk.js';
import { INCIDENT, incidentDigest, readIncident } from '../../src/reports/incidents.js';
import { ReportDesk as LegacyDesk } from './legacy/v1/desk.js';
import { incidentDigest as legacyDigest, readIncident as legacyRead } from './legacy/v1/incidents.js';
import { call, deskHost, frame, minidump, report, upload, withDump } from './harness.js';
import { sqliteState } from '../../local/host.js';

const claim = (filed) => ({ ticket: filed.ticket, receipt: filed.receipt });
const columns = (desk, table) => desk.host.sql.all(`PRAGMA table_info(${table})`).map((c) => `${c.name} ${c.type} ${c.dflt_value}`);

// A storage the first release wrote: every kind of row it can hold.
function legacyStorage() {
  const state = sqliteState();
  const clock = { now: 1_700_000_000_000 };
  const host = deskHost(state, clock);
  const old = new LegacyDesk(host, { limits: false });
  const plainSent = report({ description: 'Old report, no dump' });
  const plain = call(old, plainSent);
  const dump = minidump(INCIDENT.dumpChunkBytes + 100, 7);
  const dumpedSent = withDump({ description: 'Old report with a finished dump' }, dump);
  const dumped = call(old, dumpedSent);
  upload(old, dumped, dump);
  assert.equal(call(old, { op: 'incident.dump_end', ...claim(dumped) }).code, 'ok');
  const partialDump = minidump(2 * INCIDENT.dumpChunkBytes, 9);
  const partialSent = withDump({ description: 'Old report, upload interrupted' }, partialDump);
  const partial = call(old, partialSent);
  upload(old, partial, partialDump.subarray(0, INCIDENT.dumpChunkBytes));
  clock.now += 1000;
  const testedSent = report({ description: 'Old report awaiting a test', log_text: 'Startup: guest entry\nCRASH REPORT\n====\nAccess violation reading 0x0\n' });
  const tested = call(old, testedSent);
  const request = old.setIncidentStatus(tested.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.0' });
  assert.equal(call(old, { op: 'incident.feedback', ...claim(tested), revision: request.status_updated_at, result: 'not_fixed',
    launcher_version: '0.2.0', game_build: 'CUSA14836 1.00 USA' }).code, 'ok');
  const fixedSent = report({ description: 'Old fixed report' });
  const fixed = call(old, fixedSent);
  old.setIncidentStatus(fixed.ticket, { status: 'fixed', fixed_version: '0.2.0', player_message: 'Thanks' });
  const deletedSent = report({ description: 'Old deleted report' });
  const deleted = call(old, deletedSent);
  old.deleteIncident(deleted.ticket);
  for (const filed of [plain, dumped, partial, tested, fixed, deleted]) assert.equal(filed.code, 'ok');
  return { state, clock, host, old, plain, plainSent, dumped, dumpedSent, dump, partial, partialSent, partialDump, tested, testedSent,
    request, fixed, fixedSent, deleted, deletedSent };
}

test('compat: a request without diagnostics has the digest the first release gave it', () => {
  for (const sent of [report(), withDump({}, minidump(100))]) {
    const now = readIncident(sent);
    const then = legacyRead(sent);
    assert.equal(incidentDigest(now.incident, now.dump, now.online), legacyDigest(then.incident, then.dump));
  }
});

test('compat: receipts of reports filed by the first release read their status and report', () => {
  const s = legacyStorage();
  const oldReads = [s.dumped, s.plain].map((filed) => call(s.old, { op: 'incident.read', ...claim(filed) }));
  const desk = new ReportDesk(s.host, { limits: false });
  const states = call(desk, { op: 'incident.status', reports: [s.plain, s.dumped, s.partial, s.tested, s.fixed, s.deleted].map(claim) }).reports;
  assert.deepEqual(states.map((r) => r.ticket), [s.plain, s.dumped, s.partial, s.tested, s.fixed].map((f) => f.ticket));
  const byTicket = Object.fromEntries(states.map((r) => [r.ticket, r]));
  assert.equal(byTicket[s.plain.ticket].status, 'new');
  assert.equal(byTicket[s.tested.ticket].status, 'awaiting_player_test');
  assert.equal(byTicket[s.tested.ticket].test_feedback, 'not_fixed');
  assert.equal(byTicket[s.tested.ticket].player_message, 'Try 0.2.0');
  assert.equal(byTicket[s.fixed.ticket].fixed_version, '0.2.0');
  assert.ok(oldReads.every((read) => read.service === 'cfb-reports'));
  assert.deepEqual([s.dumped, s.plain].map((filed) => call(desk, { op: 'incident.read', ...claim(filed) })),
    oldReads.map((read) => ({ ...read, service: 'cfb-online' })));
  assert.equal(call(desk, { op: 'incident.read', ticket: s.plain.ticket, receipt: s.dumped.receipt }).code, 'not_found');
});

test('compat: a pending request of the first release replays its report, and a deleted one stays deleted', () => {
  const s = legacyStorage();
  const desk = new ReportDesk(s.host);
  for (const [sent, filed] of [[s.plainSent, s.plain], [s.dumpedSent, s.dumped], [s.testedSent, s.tested]]) {
    const again = call(desk, sent);
    assert.equal(again.code, 'ok');
    assert.equal(again.replayed, true);
    assert.equal(again.ticket, filed.ticket);
    assert.equal(again.receipt, filed.receipt);
  }
  assert.equal(call(desk, s.dumpedSent).dump, 'stored');
  assert.equal(call(desk, s.deletedSent).code, 'report_deleted');
  assert.equal(call(desk, { ...s.plainSent, online: { service: 'connected' } }).code, 'bad_request');
  assert.equal(desk.incidents.list().incidents.length, 5);
});

test('compat: an upload the first release started resumes and finishes under this code', () => {
  const s = legacyStorage();
  const desk = new ReportDesk(s.host);
  const begun = call(desk, { op: 'incident.dump', ...claim(s.partial) });
  assert.equal(begun.stored, INCIDENT.dumpChunkBytes);
  assert.ok(upload(desk, s.partial, s.partialDump, begun.stored).every((a) => a.code === 'ok'));
  assert.equal(call(desk, { op: 'incident.dump_end', ...claim(s.partial) }).code, 'ok');
  assert.deepEqual(desk.incidentDump(s.partial.ticket).bytes, s.partialDump);
  assert.deepEqual(desk.incidentDump(s.dumped.ticket).bytes, s.dump);
});

test('compat: the schema change is additive and idempotent on a database of the first release', () => {
  const s = legacyStorage();
  const before = Object.fromEntries(['incidents', 'incident_tracking', 'incident_requests', 'incident_dumps', 'incident_quota']
    .map((table) => [table, s.host.sql.all(`SELECT * FROM ${table} ORDER BY rowid`)]));
  const first = new ReportDesk(s.host);
  const added = columns(first, 'incidents');
  assert.ok(added.includes(`online TEXT ''`));
  assert.ok(added.includes(`session_end TEXT ''`));
  const rows = s.host.sql.all('SELECT * FROM incidents ORDER BY rowid');
  assert.equal(rows.length, before.incidents.length);
  for (const [i, row] of rows.entries()) {
    const { online, session_end: end, ...rest } = row;
    assert.deepEqual(rest, before.incidents[i]);
    assert.equal(online, '');
    assert.notEqual(end, '');
  }
  assert.equal(rows.find((r) => r.ticket === s.tested.ticket).session_end, 'native_exception');
  assert.equal(rows.find((r) => r.ticket === s.plain.ticket).session_end, 'none');
  for (const table of ['incident_tracking', 'incident_requests', 'incident_dumps', 'incident_quota']) {
    assert.deepEqual(s.host.sql.all(`SELECT * FROM ${table} ORDER BY rowid`), before[table], table);
  }
  const shape = Object.fromEntries(['incidents', 'incident_tracking', 'incident_requests', 'rate_buckets', 'desk_meta']
    .map((table) => [table, columns(first, table)]));
  const salt = first.meta('salt');
  for (let i = 0; i < 3; i++) {
    const again = new ReportDesk(s.host);
    for (const table of Object.keys(shape)) assert.deepEqual(columns(again, table), shape[table], table);
    assert.equal(again.meta('salt'), salt);
    assert.deepEqual(s.host.sql.all('SELECT * FROM incidents ORDER BY rowid'), rows);
  }
  // The first release still opens the storage this code wrote, so a rollback loses nothing either.
  const back = new LegacyDesk(s.host, { limits: false });
  assert.equal(call(back, { op: 'incident.read', ...claim(s.plain) }).code, 'ok');
});

test('compat: the dashboard reads rows of the first release, with no diagnostics and a session end from their log', () => {
  const s = legacyStorage();
  const desk = new ReportDesk(s.host);
  const list = desk.incidentList();
  assert.equal(list.incidents.length, 5);
  for (const row of list.incidents) assert.equal(row.online_mode, '');
  assert.equal(list.stats.online, 0);
  assert.equal(list.stats.by_session_end.native_exception, 1);
  assert.equal(list.stats.dumps.stored, 1);
  const tested = desk.incidentForAdmin(s.tested.ticket);
  assert.equal(tested.online, null);
  assert.equal(tested.session_end, 'native_exception');
  assert.equal(tested.session_end_line, 'Access violation reading 0x0');
  assert.equal(tested.player_feedback, 'not_fixed');
  assert.equal(tested.player_feedback_last.result, 'not_fixed');
  assert.equal(tested.player_feedback_last.current, true);
});

test('compat: an object restarted mid-upload by a first-release frame keeps the same chunk rules', () => {
  const s = legacyStorage();
  const desk = new ReportDesk(s.host);
  const wrong = desk.chunk(frame(s.partial.ticket, s.partial.receipt, INCIDENT.dumpChunkBytes, new Uint8Array(10)), '203.0.113.7');
  assert.equal(wrong.code, 'bad_chunk');
  const stranger = desk.chunk(frame(s.partial.ticket, s.plain.receipt, INCIDENT.dumpChunkBytes, s.partialDump.subarray(INCIDENT.dumpChunkBytes)), '203.0.113.7');
  assert.equal(stranger.code, 'not_found');
});
