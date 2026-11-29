// The report desk's protocol and storage: reports, receipts, repeated requests, statuses, player feedback, crash dumps,
// retention and limits. Synthetic reports and minidumps on node:sqlite in memory.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { PROTECTION } from '../../src/reports/abuse.js';
import { INCIDENT, INCIDENT_STATUSES, readStatusChange } from '../../src/reports/incidents.js';
import { PROTOCOL, ReportDesk } from '../../src/reports/desk.js';
import { call, digestOf, frame, makeDesk, minidump, report, upload, withDump } from './harness.js';

const HOUR = 3600 * 1000;
const DAY = 24 * HOUR;
let addresses = 0;
const nextAddress = () => `198.51.100.${(++addresses % 250) + 1}`;

function file(desk, fields = {}, address = nextAddress()) {
  const answer = call(desk, report(fields), address);
  assert.equal(answer.code, 'ok', JSON.stringify(answer));
  return answer;
}

const claim = (filed) => ({ ticket: filed.ticket, receipt: filed.receipt });

test('a valid report is stored exactly as sent and answered with a Report ID and a private receipt', () => {
  const { desk } = makeDesk();
  const sent = report({ description: 'Crash after the\tfirst nightmare\nevery time' });
  const answer = call(desk, sent);
  assert.equal(answer.code, 'ok');
  assert.equal(answer.proto, PROTOCOL);
  assert.equal(answer.service, 'cfb-online');
  assert.match(answer.ticket, /^CFB-[A-HJ-NP-Z2-9]{6}$/);
  assert.match(answer.receipt, /^[0-9a-f]{64}$/);
  assert.equal(answer.dump, undefined);
  const stored = desk.incidents.get(answer.ticket);
  for (const field of ['description', 'launcher_version', 'game_build', 'game_version', 'title_id', 'operating_system', 'log_file',
    'log_clipped', 'log_text']) {
    assert.equal(stored[field], sent[field], field);
  }
  const tracking = desk.host.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', answer.ticket);
  assert.notEqual(tracking.receipt_hash, answer.receipt);
  assert.ok(!JSON.stringify(desk.host.sql.all('SELECT * FROM incident_tracking')).includes(answer.receipt));
  assert.ok(!JSON.stringify(desk.host.sql.all('SELECT * FROM incident_requests')).includes(answer.receipt));
});

test('no address is stored with a report; the quota keeps only salted hashes', () => {
  const { desk } = makeDesk();
  const address = '203.0.113.99';
  file(desk, {}, address);
  for (const table of ['incidents', 'incident_tracking', 'incident_requests', 'incident_quota', 'incident_dumps']) {
    assert.ok(!JSON.stringify(desk.host.sql.all(`SELECT * FROM ${table}`)).includes('203.0.113'), table);
  }
});

test('malformed and oversized reports are refused, fields are never rewritten', () => {
  const { desk } = makeDesk({ limits: false });
  const refused = (fields, code = 'bad_request') => assert.equal(call(desk, report(fields)).code, code, JSON.stringify(fields));
  refused({ description: '   ' });
  refused({ description: 'x'.repeat(INCIDENT.descriptionChars + 1) }, 'too_large');
  refused({ description: 'carriage\r\nreturn' });
  refused({ log_text: 'a\u0001b' });
  refused({ log_text: 'x'.repeat(INCIDENT.logBytes + 1) }, 'too_large');
  refused({ log_text: ' \n ' });
  refused({ log_file: '../catherine_full_body_012.log' });
  refused({ log_file: 'catherine_full_body_12.log' });
  refused({ title_id: 'cusa14836' });
  refused({ launcher_version: '' });
  refused({ log_clipped: 'maybe' });
  refused({ game_build: ' padded' });
  refused({ request_id: 'short' });
  refused({ extra: 'field' });
  refused({ dump_file: 'catherine_full_body_012.dmp' });
  refused({ dump_file: 'catherine_full_body_013.dmp', dump_bytes: 100, dump_sha256: 'a'.repeat(64) });
  refused({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: INCIDENT.dumpBytes + 1, dump_sha256: 'a'.repeat(64) }, 'too_large');
  refused({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: 8, dump_sha256: 'a'.repeat(64) });
  refused({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: 100, dump_sha256: 'A'.repeat(64) });
  assert.equal(desk.call('{not json', '203.0.113.1').code, 'bad_request');
  assert.equal(desk.call('[]', '203.0.113.1').code, 'bad_request');
  assert.equal(desk.call('x'.repeat(INCIDENT.requestChars + 1), '203.0.113.1').code, 'too_large');
  assert.equal(call(desk, { op: 'incident.delete', ticket: 'CFB-AAAAAA' }).code, 'unsupported_operation');
  assert.equal(call(desk, { ...report(), proto: 2 }).code, 'unsupported_protocol');
  assert.equal(desk.incidents.list().incidents.length, 0);
  assert.equal(call(desk, report({ dump_file: 'catherine_full_body_012_3.dmp', dump_bytes: 100, dump_sha256: 'a'.repeat(64) })).code, 'ok');
});

test('the same request sent again after a lost answer returns the same report and receipt, never a second report', () => {
  const { desk } = makeDesk();
  const sent = report();
  const first = call(desk, sent);
  const again = call(desk, sent);
  assert.equal(again.code, 'ok');
  assert.equal(again.ticket, first.ticket);
  assert.equal(again.receipt, first.receipt);
  assert.equal(again.replayed, true);
  assert.equal(desk.incidents.list().incidents.length, 1);
  assert.equal(desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n, 1);
  const changed = call(desk, { ...sent, description: 'Another problem entirely' });
  assert.equal(changed.code, 'bad_request');
  assert.equal(desk.incidents.list().incidents.length, 1);
});

test('a repeated request does not reveal the receipt without the request id, and expires after a day', () => {
  const { desk, advance } = makeDesk();
  const sent = report();
  const first = call(desk, sent);
  const row = desk.host.sql.get('SELECT * FROM incident_requests');
  assert.notEqual(row.sealed_receipt, first.receipt);
  advance(DAY + 1);
  const later = call(desk, sent, '198.51.100.200');
  assert.equal(later.code, 'ok');
  assert.notEqual(later.ticket, first.ticket);
});

test('receipts: the right one reads a report, a wrong, missing or other report\'s receipt is the same as no report', () => {
  const { desk } = makeDesk();
  const a = file(desk);
  const b = file(desk);
  assert.equal(call(desk, { op: 'incident.read', ...claim(a) }).report.description, report().description);
  assert.equal(call(desk, { op: 'incident.read', ticket: a.ticket, receipt: b.receipt }).code, 'not_found');
  assert.equal(call(desk, { op: 'incident.read', ticket: a.ticket, receipt: '0'.repeat(64) }).code, 'not_found');
  assert.equal(call(desk, { op: 'incident.read', ticket: a.ticket }).code, 'bad_request');
  assert.equal(call(desk, { op: 'incident.read', ticket: 'CFB-ZZZZZZ', receipt: a.receipt }).code, 'not_found');
  const statuses = call(desk, { op: 'incident.status', reports: [{ ticket: a.ticket, receipt: b.receipt }, { ticket: b.ticket, receipt: b.receipt }] });
  assert.deepEqual(statuses.reports.map((r) => r.ticket), [b.ticket]);
  assert.equal(call(desk, { op: 'incident.status', reports: [{ ticket: a.ticket }] }).code, 'bad_request');
  assert.equal(call(desk, { op: 'incident.status', reports: Array(INCIDENT.statusBatch + 1).fill(claim(a)) }).code, 'bad_request');
  const read = call(desk, { op: 'incident.read', ...claim(a) });
  assert.ok(!JSON.stringify(read).includes(a.receipt));
  assert.equal(read.report.receipt_hash, undefined);
});

test('every status, its message and fixed version reach the owner; only Fixed carries a version', () => {
  const { desk, advance } = makeDesk();
  const filed = file(desk);
  for (const status of INCIDENT_STATUSES) {
    advance(1000);
    const change = readStatusChange({ status, fixed_version: status === 'fixed' ? '0.2.0' : '', player_message: `About ${status}` });
    assert.ok(change.change, status);
    const saved = desk.setIncidentStatus(filed.ticket, change.change);
    assert.equal(saved.status, status);
    const [state] = call(desk, { op: 'incident.status', reports: [claim(filed)] }, '192.0.2.1').reports;
    assert.equal(state.status, status);
    assert.equal(state.player_message, `About ${status}`);
    assert.equal(state.fixed_version, status === 'fixed' ? '0.2.0' : undefined);
    desk.guards.incidentStatusAddress.buckets.clear();
  }
  assert.equal(readStatusChange({ status: 'investigating', fixed_version: '0.2.0' }).detail, 'fixed_version');
  assert.equal(readStatusChange({ status: 'fixed', fixed_version: 'not a version!' }).detail, 'fixed_version');
  assert.equal(readStatusChange({ status: 'gone' }).detail, 'status');
  assert.equal(readStatusChange({ status: 'new', player_message: 'x'.repeat(501) }).detail, 'player_message');
  assert.equal(readStatusChange({ status: 'new', extra: 1 }).detail, 'extra');
  const before = desk.incidents.status(filed.ticket);
  advance(1000);
  assert.deepEqual(desk.setIncidentStatus(filed.ticket, { status: before.status, fixed_version: before.fixed_version, player_message: before.player_message }), before);
  assert.equal(desk.setIncidentStatus('CFB-ZZZZZZ', { status: 'new', fixed_version: '', player_message: '' }), null);
});

test('a status change keeps the developer message apart; a change without a new message keeps the old one', () => {
  const { desk, advance } = makeDesk();
  const filed = file(desk);
  desk.setIncidentStatus(filed.ticket, { status: 'investigating', fixed_version: '', player_message: 'Looking into it' });
  advance(5000);
  desk.setIncidentStatus(filed.ticket, { status: 'fixed', fixed_version: '0.2.0', player_message: 'Looking into it' });
  const [state] = call(desk, { op: 'incident.status', reports: [claim(filed)] }).reports;
  assert.equal(state.status, 'fixed');
  assert.equal(state.player_message, 'Looking into it');
  assert.equal(state.status_updated_at, desk.host.now());
});

function awaitingTest(desk, filed, message = 'Please try 0.2.0') {
  return desk.setIncidentStatus(filed.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: message });
}

const feedback = (filed, revision, result, extra = {}) => ({ op: 'incident.feedback', ...claim(filed), revision, result,
  launcher_version: '0.2.0', game_build: 'CUSA14836 1.00 USA', ...extra });

test('player feedback: the first answer to a test request is final and never changes the status', () => {
  const { desk, advance } = makeDesk();
  const filed = file(desk);
  const request = awaitingTest(desk, filed);
  assert.equal(request.player_feedback, 'pending');
  assert.equal(request.feedback_request_revision, request.status_updated_at);
  advance(1000);
  const yes = call(desk, feedback(filed, request.status_updated_at, 'fixed'));
  assert.equal(yes.code, 'ok');
  assert.equal(yes.test_feedback, 'fixed');
  const again = call(desk, feedback(filed, request.status_updated_at, 'fixed'));
  assert.equal(again.code, 'ok');
  assert.equal(again.test_feedback, 'fixed');
  const other = call(desk, feedback(filed, request.status_updated_at, 'not_fixed'));
  assert.equal(other.code, 'already_answered');
  assert.equal(other.test_feedback, 'fixed');
  const status = desk.incidents.status(filed.ticket);
  assert.equal(status.status, 'awaiting_player_test');
  assert.equal(status.player_feedback, 'fixed');
  assert.equal(status.player_feedback_launcher_version, '0.2.0');
  assert.equal(status.player_feedback_game_build, 'CUSA14836 1.00 USA');
  assert.equal(status.player_feedback_at, desk.host.now());
});

test('player feedback: a new request returns to pending, an answer to the old one is stale, a deleted report is not found', () => {
  const { desk, advance } = makeDesk();
  const filed = file(desk);
  const first = awaitingTest(desk, filed);
  assert.equal(call(desk, feedback(filed, first.status_updated_at, 'not_fixed')).code, 'ok');
  const second = awaitingTest(desk, filed, 'Please try 0.2.1');
  assert.ok(second.status_updated_at > first.status_updated_at);
  assert.equal(second.player_feedback, 'pending');
  assert.equal(call(desk, feedback(filed, first.status_updated_at, 'fixed')).code, 'stale_request');
  assert.equal(desk.incidents.status(filed.ticket).player_feedback, 'pending');
  const [state] = call(desk, { op: 'incident.status', reports: [claim(filed)] }).reports;
  assert.equal(state.test_feedback, 'pending');
  advance(1000);
  desk.setIncidentStatus(filed.ticket, { status: 'investigating', fixed_version: '', player_message: '' });
  assert.equal(call(desk, feedback(filed, second.status_updated_at, 'fixed')).code, 'stale_request');
  const third = awaitingTest(desk, filed);
  assert.equal(call(desk, feedback(filed, third.status_updated_at, 'fixed', { receipt: 'f'.repeat(64) })).code, 'not_found');
  desk.deleteIncident(filed.ticket);
  assert.equal(call(desk, feedback(filed, third.status_updated_at, 'fixed')).code, 'not_found');
});

test('player feedback: concurrent conflicting answers leave exactly one accepted', () => {
  const { desk } = makeDesk();
  const filed = file(desk);
  const request = awaitingTest(desk, filed);
  const answers = ['fixed', 'not_fixed', 'not_fixed', 'fixed'].map((result) => call(desk, feedback(filed, request.status_updated_at, result)));
  const accepted = answers.filter((a) => a.code === 'ok');
  assert.ok(accepted.every((a) => a.test_feedback === 'fixed'));
  assert.ok(answers.filter((a) => a.code === 'already_answered').length === 2);
  assert.equal(desk.incidents.status(filed.ticket).player_feedback, 'fixed');
});

test('player feedback: malformed answers are refused', () => {
  const { desk } = makeDesk();
  const filed = file(desk);
  const request = awaitingTest(desk, filed);
  const refused = (msg) => assert.equal(call(desk, msg).code, 'bad_request');
  refused(feedback(filed, request.status_updated_at, 'maybe'));
  refused(feedback(filed, 0, 'fixed'));
  refused(feedback(filed, request.status_updated_at, 'fixed', { launcher_version: 'bad version!' }));
  refused(feedback(filed, request.status_updated_at, 'fixed', { status: 'fixed' }));
  refused({ op: 'incident.feedback', ticket: filed.ticket, revision: request.status_updated_at, result: 'fixed' });
  assert.equal(desk.incidents.status(filed.ticket).player_feedback, 'pending');
});

test('older records without feedback or dump columns read their defaults', () => {
  const { desk } = makeDesk();
  const filed = file(desk);
  desk.host.sql.run('DROP TABLE incident_tracking');
  desk.host.sql.run(`CREATE TABLE incident_tracking (ticket TEXT PRIMARY KEY, receipt_hash TEXT NOT NULL,
    submitted_ms INTEGER NOT NULL, status TEXT NOT NULL, status_ms INTEGER NOT NULL, fixed_version TEXT NOT NULL,
    player_message TEXT NOT NULL)`);
  desk.host.sql.run(`INSERT INTO incident_tracking VALUES (?, ?, ?, 'awaiting_player_test', ?, '', 'Try this')`, filed.ticket,
    desk.incidents.receiptHash(filed.receipt), desk.host.now(), desk.host.now());
  const desk2 = new ReportDesk(desk.host);
  const [state] = call(desk2, { op: 'incident.status', reports: [claim(filed)] }).reports;
  assert.equal(state.test_feedback, 'pending');
  assert.equal(desk2.incidents.dumpSummary(filed.ticket).dump_status, 'none');
  assert.equal(desk2.incidentForAdmin(filed.ticket).player_feedback, 'pending');
});

test('crash dump: chunks of 64 KiB after acceptance, resumed from the stored offset, completed at the exact size and SHA-256', () => {
  const { desk } = makeDesk();
  const dump = minidump(3 * INCIDENT.dumpChunkBytes + 1234);
  const filed = call(desk, withDump({}, dump));
  assert.equal(filed.dump, 'expected');
  assert.equal(filed.dump_chunk_bytes, INCIDENT.dumpChunkBytes);
  const begun = call(desk, { op: 'incident.dump', ...claim(filed) });
  assert.deepEqual([begun.stored, begun.bytes, begun.complete], [0, dump.length, false]);
  const first = desk.chunk(frame(filed.ticket, filed.receipt, 0, dump.subarray(0, INCIDENT.dumpChunkBytes)), '203.0.113.7');
  assert.equal(first.stored, INCIDENT.dumpChunkBytes);
  assert.equal(call(desk, { op: 'incident.dump_end', ...claim(filed) }).code, 'dump_incomplete');
  assert.equal(call(desk, { op: 'incident.dump', ...claim(filed) }).stored, INCIDENT.dumpChunkBytes);
  const rest = upload(desk, filed, dump, INCIDENT.dumpChunkBytes);
  assert.ok(rest.every((a) => a.code === 'ok'));
  assert.equal(rest.at(-1).stored, dump.length);
  assert.equal(desk.incidentForAdmin(filed.ticket).dump_status, 'uploading');
  assert.equal(desk.incidentDump(filed.ticket), null);
  const end = call(desk, { op: 'incident.dump_end', ...claim(filed) });
  assert.equal(end.code, 'ok');
  assert.equal(end.complete, true);
  assert.deepEqual(desk.incidentDump(filed.ticket).bytes, dump);
  assert.equal(desk.incidentDump(filed.ticket).file, 'catherine_full_body_012.dmp');
  assert.equal(desk.incidentForAdmin(filed.ticket).dump_status, 'stored');
  assert.equal(call(desk, { op: 'incident.dump', ...claim(filed) }).complete, true);
});

test('crash dump: duplicate chunks are accepted only with the same bytes; gaps, odd offsets and sizes are refused', () => {
  const { desk } = makeDesk();
  const dump = minidump(2 * INCIDENT.dumpChunkBytes + 10);
  const filed = call(desk, withDump({}, dump));
  const chunk = (at, data) => desk.chunk(frame(filed.ticket, filed.receipt, at, data), '203.0.113.7');
  const C = INCIDENT.dumpChunkBytes;
  assert.equal(chunk(C, dump.subarray(C, 2 * C)).code, 'bad_offset');
  assert.equal(chunk(0, dump.subarray(0, C - 1)).code, 'bad_chunk');
  assert.equal(chunk(1, dump.subarray(1, C + 1)).code, 'bad_offset');
  assert.equal(chunk(0, dump.subarray(0, C)).code, 'ok');
  assert.equal(chunk(0, dump.subarray(0, C)).stored, C);
  const changed = dump.slice(0, C);
  changed[100] ^= 0xff;
  assert.equal(chunk(0, changed).code, 'conflict');
  assert.equal(chunk(3 * C, new Uint8Array(10)).code, 'bad_offset');
  assert.equal(chunk(C, dump.subarray(C, 2 * C)).code, 'ok');
  assert.equal(chunk(2 * C, dump.subarray(2 * C)).code, 'ok');
  assert.equal(call(desk, { op: 'incident.dump_end', ...claim(filed) }).code, 'ok');
  assert.equal(chunk(0, dump.subarray(0, C)).complete, true);
  assert.equal(chunk(0, changed).code, 'conflict');
  assert.deepEqual(desk.incidentDump(filed.ticket).bytes, dump);
});

test('crash dump: wrong receipt, malformed frames, no announced dump and a dump that is not a minidump are refused', () => {
  const { desk } = makeDesk();
  const dump = minidump(1000);
  const filed = call(desk, withDump({}, dump));
  const plain = file(desk);
  const other = file(desk);
  assert.equal(desk.chunk(frame(filed.ticket, other.receipt, 0, dump), '203.0.113.7').code, 'not_found');
  assert.equal(call(desk, { op: 'incident.dump', ticket: filed.ticket, receipt: other.receipt }).code, 'not_found');
  assert.equal(call(desk, { op: 'incident.dump_end', ticket: filed.ticket, receipt: other.receipt }).code, 'not_found');
  assert.equal(desk.chunk(frame(plain.ticket, plain.receipt, 0, dump), '203.0.113.7').code, 'no_dump');
  assert.equal(desk.chunk(frame(filed.ticket, filed.receipt, 0, dump, [0x44, 0x49, 1, 1]), '203.0.113.7').code, 'bad_request');
  assert.equal(desk.chunk(frame(filed.ticket, filed.receipt, 0, dump, [0x58, 0x49, 2, 1]), '203.0.113.7').code, 'bad_request');
  assert.equal(desk.chunk(new Uint8Array(20), '203.0.113.7').code, 'bad_request');
  assert.equal(desk.chunk(frame(filed.ticket, filed.receipt, 0, new Uint8Array(INCIDENT.dumpChunkBytes + 1)), '203.0.113.7').code, 'bad_request');
  const notDump = new Uint8Array(1000);
  assert.equal(desk.chunk(frame(filed.ticket, filed.receipt, 0, notDump), '203.0.113.7').code, 'not_minidump');
  assert.equal(desk.incidents.dumpStored(filed.ticket), 0);
});

test('crash dump: bytes that do not hash to the announced SHA-256 are dropped, never completed', () => {
  const { desk } = makeDesk();
  const dump = minidump(70000);
  const filed = call(desk, report({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: dump.length, dump_sha256: digestOf(minidump(70000, 7)) }));
  assert.ok(upload(desk, filed, dump).every((a) => a.code === 'ok'));
  const end = call(desk, { op: 'incident.dump_end', ...claim(filed) });
  assert.equal(end.code, 'dump_mismatch');
  assert.equal(end.stored, 0);
  assert.equal(desk.incidentDump(filed.ticket), null);
  assert.equal(desk.incidents.dumpStored(filed.ticket), 0);
});

test('crash dump: a replayed report request does not restart a stored dump', () => {
  const { desk } = makeDesk();
  const dump = minidump(5000);
  const sent = withDump({}, dump);
  const filed = call(desk, sent);
  upload(desk, filed, dump);
  call(desk, { op: 'incident.dump_end', ...claim(filed) });
  const again = call(desk, sent);
  assert.equal(again.ticket, filed.ticket);
  assert.equal(again.dump, 'stored');
});

test('retention: unfinished uploads go after a day, only the newest 100 finished dumps stay, a dump goes with its report', () => {
  const { desk, advance } = makeDesk({ limits: false });
  const small = minidump(64);
  const pending = call(desk, withDump({}, small));
  desk.chunk(frame(pending.ticket, pending.receipt, 0, small.subarray(0, 64)), '203.0.113.7');
  advance(INCIDENT.dumpPendingMs + 1);
  assert.equal(call(desk, { op: 'incident.dump', ...claim(pending) }).code, 'no_dump');
  assert.equal(desk.incidents.dumpStored(pending.ticket), 0);
  const finished = [];
  for (let i = 0; i < INCIDENT.dumpsKept + 3; i++) {
    advance(10);
    const dump = minidump(64, i + 2);
    const filed = call(desk, withDump({}, dump));
    upload(desk, filed, dump);
    assert.equal(call(desk, { op: 'incident.dump_end', ...claim(filed) }).code, 'ok');
    finished.push(filed);
  }
  const stored = desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_dumps WHERE complete = 1').n;
  assert.equal(stored, INCIDENT.dumpsKept);
  assert.equal(desk.incidentDump(finished[0].ticket), null);
  assert.ok(desk.incidentDump(finished.at(-1).ticket));
  const last = finished.at(-1);
  desk.deleteIncident(last.ticket);
  assert.equal(desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_dump_chunks WHERE ticket = ?', last.ticket).n, 0);
});

test('retention: the newest 500 reports and 5000 statuses are kept; a status outlives its report', () => {
  const { desk, advance } = makeDesk({ limits: false });
  const first = call(desk, report());
  desk.setIncidentStatus(first.ticket, { status: 'fixed', fixed_version: '0.2.0', player_message: 'Thanks' });
  for (let i = 0; i < INCIDENT.kept; i++) {
    advance(1);
    call(desk, report());
  }
  assert.equal(desk.incidents.list().incidents.length, INCIDENT.kept);
  assert.equal(desk.incidents.get(first.ticket), null);
  assert.equal(call(desk, { op: 'incident.read', ...claim(first) }).code, 'not_found');
  const [state] = call(desk, { op: 'incident.status', reports: [claim(first)] }).reports;
  assert.equal(state.status, 'fixed');
  assert.equal(state.fixed_version, '0.2.0');
  assert.equal(INCIDENT.statusKept, 5000);
});

test('limits: two reports an hour and ten a day from one address, three hundred a day in all; a deletion gives none back', () => {
  const { desk, advance } = makeDesk();
  const address = '203.0.113.50';
  const a = call(desk, report(), address);
  call(desk, report(), address);
  assert.equal(call(desk, report(), address).code, 'incident_hourly_limit');
  desk.deleteIncident(a.ticket);
  assert.equal(call(desk, report(), address).code, 'incident_hourly_limit');
  assert.equal(call(desk, report(), '2001:db8:1:2:3:4:5:6').code, 'ok');
  assert.equal(call(desk, report(), '2001:db8:1:2:aa:bb:cc:dd').code, 'ok');
  assert.equal(call(desk, report(), '2001:db8:1:2:ee::1').code, 'incident_hourly_limit');
  for (let hour = 0; hour < 4; hour++) {
    advance(HOUR + 1);
    desk.guards.incidentAddress.buckets.clear();
    call(desk, report(), address);
    call(desk, report(), address);
  }
  advance(HOUR + 1);
  desk.guards.incidentAddress.buckets.clear();
  assert.equal(call(desk, report(), address).code, 'incident_daily_limit');
  advance(DAY);
  desk.guards.incidentAddress.buckets.clear();
  assert.equal(call(desk, report(), address).code, 'ok');
  assert.equal(INCIDENT.perDay, 300);
});

test('limits: refused attempts are counted in memory, apart for reports, lookups, feedback and dump uploads', () => {
  const { desk } = makeDesk();
  const address = '203.0.113.60';
  const filed = call(desk, report(), address);
  for (let i = 0; i < PROTECTION.incidentStatusAddress.burst; i++) {
    assert.equal(call(desk, { op: 'incident.status', reports: [claim(filed)] }, address).code, 'ok');
  }
  assert.equal(call(desk, { op: 'incident.status', reports: [claim(filed)] }, address).code, 'limit');
  assert.equal(call(desk, { op: 'incident.read', ...claim(filed) }, address).code, 'ok');
  assert.equal(call(desk, { op: 'incident.feedback', ...claim(filed), revision: 1, result: 'fixed' }, address).code, 'stale_request');
  const quota = desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n;
  for (let i = 0; i < PROTECTION.incidentDumpAddress.burst + 1; i++) call(desk, { op: 'incident.dump', ...claim(filed) }, address);
  assert.equal(call(desk, { op: 'incident.dump', ...claim(filed) }, address).code, 'limit');
  assert.equal(desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n, quota);
  const fresh = makeDesk();
  for (let i = 0; i < PROTECTION.incidentAddress.burst; i++) fresh.desk.call(JSON.stringify({ op: 'incident.file' }), address);
  assert.equal(call(fresh.desk, report(), address).code, 'limit');
});

test('dump uploads use their own budget and never the report quota', () => {
  const { desk } = makeDesk();
  const dump = minidump(8 * INCIDENT.dumpChunkBytes);
  const address = '203.0.113.70';
  const filed = call(desk, withDump({}, dump), address);
  assert.ok(upload(desk, filed, dump, 0, address).every((a) => a.code === 'ok'));
  assert.equal(call(desk, { op: 'incident.dump_end', ...claim(filed) }, address).code, 'ok');
  assert.equal(call(desk, report(), address).code, 'ok');
  assert.equal(call(desk, report(), address).code, 'incident_hourly_limit');
});

test('deletion removes the report, log, status, message, receipt hash, feedback, request and both kinds of dump', () => {
  const { desk } = makeDesk({ limits: false });
  const stored = minidump(100);
  const done = call(desk, withDump({}, stored));
  upload(desk, done, stored);
  call(desk, { op: 'incident.dump_end', ...claim(done) });
  const partial = minidump(2 * INCIDENT.dumpChunkBytes);
  const pending = call(desk, withDump({}, partial));
  upload(desk, pending, partial.subarray(0, INCIDENT.dumpChunkBytes));
  for (const filed of [done, pending]) {
    const request = awaitingTest(desk, filed);
    call(desk, feedback(filed, request.status_updated_at, 'fixed'));
    assert.equal(desk.deleteIncident(filed.ticket), true);
    for (const table of ['incidents', 'incident_tracking', 'incident_requests', 'incident_dumps', 'incident_dump_chunks']) {
      assert.equal(desk.host.sql.get(`SELECT COUNT(*) AS n FROM ${table} WHERE ticket = ?`, filed.ticket).n, 0, table);
    }
    assert.equal(call(desk, { op: 'incident.status', reports: [claim(filed)] }).reports.length, 0);
    assert.equal(call(desk, { op: 'incident.read', ...claim(filed) }).code, 'not_found');
    assert.equal(desk.deleteIncident(filed.ticket), false);
  }
  assert.equal(desk.host.sql.get('SELECT COUNT(*) AS n FROM incident_quota').n, 2);
});

test('the admin view never holds a receipt or its hash', () => {
  const { desk } = makeDesk();
  const filed = file(desk);
  const view = JSON.stringify([desk.incidentForAdmin(filed.ticket), desk.incidentList()]);
  assert.ok(!view.includes(filed.receipt));
  assert.ok(!view.includes(desk.incidents.receiptHash(filed.receipt)));
  assert.ok(!view.includes('receipt'));
});

test('state survives a new object over the same storage; the salt is kept', () => {
  const made = makeDesk();
  const filed = file(made.desk);
  const desk = made.reopen();
  assert.equal(call(desk, { op: 'incident.read', ...claim(filed) }).code, 'ok');
});

test('an internal error answers internal without detail', () => {
  const { desk, logs } = makeDesk();
  desk['incident.status'] = () => {
    throw new Error('boom');
  };
  assert.deepEqual(call(desk, { op: 'incident.status', reports: [] }), { code: 'internal', proto: PROTOCOL, service: 'cfb-online' });
  assert.equal(logs.length, 1);
});
