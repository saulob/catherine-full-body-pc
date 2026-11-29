// What this release adds to the report workflow: Not a bug, a status time that always moves forward, the last answer of
// an earlier test request, the session end read from the log, statistics, and unfinished uploads that end after a day.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { CRASH_ENDS, INCIDENT, INCIDENT_STATUSES, SESSION_ENDS, readStatusChange, sessionEndOf } from '../../src/reports/incidents.js';
import { call, frame, makeDesk, minidump, report, upload, withDump } from './harness.js';

const claim = (filed) => ({ ticket: filed.ticket, receipt: filed.receipt });
const DAY = 24 * 3600 * 1000;

test('workflow: the eight statuses, Not a bug included, reach the owner; an unknown status still does not', () => {
  assert.deepEqual(INCIDENT_STATUSES, ['new', 'investigating', 'awaiting_player_test', 'fixed', 'cannot_reproduce', 'duplicate', 'not_a_bug', 'closed']);
  const { desk } = makeDesk();
  const filed = call(desk, report());
  const saved = desk.setIncidentStatus(filed.ticket, readStatusChange({ status: 'not_a_bug', player_message: 'Expected behavior' }).change);
  assert.equal(saved.status, 'not_a_bug');
  const [state] = call(desk, { op: 'incident.status', reports: [claim(filed)] }).reports;
  assert.equal(state.status, 'not_a_bug');
  assert.equal(state.player_message, 'Expected behavior');
  assert.equal(state.test_feedback, undefined);
  assert.equal(readStatusChange({ status: 'wontfix' }).detail, 'status');
});

test('workflow: every change moves the status time forward, even several in one millisecond; the message stays apart', () => {
  const { desk } = makeDesk();
  const filed = call(desk, report());
  const times = [];
  for (const [status, message] of [['investigating', ''], ['investigating', 'Looking'], ['fixed', 'Looking'], ['closed', '']]) {
    times.push(desk.setIncidentStatus(filed.ticket, { status, fixed_version: status === 'fixed' ? '0.2.0' : '', player_message: message }).status_updated_at);
  }
  for (let i = 1; i < times.length; i++) assert.ok(times[i] > times[i - 1], times.join());
  const same = desk.incidents.status(filed.ticket);
  assert.deepEqual(desk.setIncidentStatus(filed.ticket, { status: 'closed', fixed_version: '', player_message: '' }), same);
  assert.equal(desk.incidents.get(filed.ticket).ms, desk.host.now());
});

test('workflow: a new test request reads pending to the player while the dashboard keeps the earlier answer', () => {
  const { desk } = makeDesk();
  const filed = call(desk, report());
  const first = desk.setIncidentStatus(filed.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.0' });
  assert.equal(desk.incidents.status(filed.ticket).player_feedback_last, undefined);
  assert.equal(call(desk, { op: 'incident.feedback', ...claim(filed), revision: first.status_updated_at, result: 'fixed' }).code, 'ok');
  assert.equal(desk.incidents.status(filed.ticket).player_feedback_last.current, true);
  const second = desk.setIncidentStatus(filed.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.1' });
  assert.equal(second.player_feedback, 'pending');
  assert.deepEqual({ ...second.player_feedback_last, at: 0 }, { result: 'fixed', revision: first.status_updated_at, current: false, at: 0,
    launcher_version: '', game_build: '' });
  const [state] = call(desk, { op: 'incident.status', reports: [claim(filed)] }).reports;
  assert.equal(state.test_feedback, 'pending');
  assert.equal(call(desk, { op: 'incident.feedback', ...claim(filed), revision: first.status_updated_at, result: 'not_fixed' }).code, 'stale_request');
  const answered = call(desk, { op: 'incident.feedback', ...claim(filed), revision: second.status_updated_at, result: 'not_fixed' });
  assert.equal(answered.test_feedback, 'not_fixed');
  assert.equal(call(desk, { op: 'incident.feedback', ...claim(filed), revision: second.status_updated_at, result: 'fixed' }).code, 'already_answered');
  desk.setIncidentStatus(filed.ticket, { status: 'investigating', fixed_version: '', player_message: '' });
  const after = desk.incidents.status(filed.ticket);
  assert.equal(after.player_feedback, '');
  assert.equal(after.player_feedback_last.result, 'not_fixed');
  assert.equal(after.player_feedback_last.current, false);
});

test('workflow: the session end is read from the lines the port writes, a device loss first', () => {
  const end = (text) => sessionEndOf(text);
  assert.deepEqual(end('Launcher: opening\nSession: ended normally\n'), { session_end: 'none', session_end_line: '' });
  assert.deepEqual(end(''), { session_end: 'none', session_end_line: '' });
  assert.equal(end('x\nGPU device lost: first detected in vkQueueSubmit (submit), result -4\nSTOP: GPU device lost: ...\nCRASH REPORT\n').session_end, 'device_lost');
  assert.equal(end('Assertion Failed\nSTOP: GPU library assertion failed (exit code 23)\n').session_end, 'gpu_assertion');
  const crash = end('====\nCRASH REPORT\n====\nAccess violation writing 0x10\nException code: 0xC0000005\n');
  assert.deepEqual(crash, { session_end: 'native_exception', session_end_line: 'Access violation writing 0x10' });
  assert.equal(end('CRASH REPORT\n====\nSTATUS_NO_MEMORY in allocator\n').session_end, 'out_of_memory');
  assert.equal(end('ERROR: the game executable could not be loaded\n').session_end, 'fatal_stop');
  assert.equal(end('STOP: VK_ERROR_OUT_OF_DEVICE_MEMORY while creating an image\n').session_end, 'out_of_memory');
  assert.equal(end('Hang diagnostic written: hang_001.txt\n').session_end, 'hang');
  assert.equal(end(`STOP: ${'x'.repeat(1000)}`).session_end_line.length, 300);
  assert.ok(CRASH_ENDS.every((kind) => SESSION_ENDS.includes(kind)) && !CRASH_ENDS.includes('hang'));
});

test('workflow: statistics count the kept reports by status, feedback, crash, dump, day and launcher version', () => {
  const { desk, advance } = makeDesk({ limits: false });
  const old = call(desk, report({ launcher_version: '0.1.0' }));
  advance(8 * DAY);
  const dump = minidump(100);
  const crashed = call(desk, withDump({ launcher_version: '0.2.0', log_text: 'CRASH REPORT\n==\nAccess violation\n' }, dump));
  upload(desk, crashed, dump);
  call(desk, { op: 'incident.dump_end', ...claim(crashed) });
  advance(2 * DAY);
  const tested = call(desk, report({ launcher_version: '0.2.0', log_text: 'Hang diagnostic written: hang_002.txt\n' }));
  const request = desk.setIncidentStatus(tested.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try' });
  call(desk, { op: 'incident.feedback', ...claim(tested), revision: request.status_updated_at, result: 'not_fixed' });
  desk.setIncidentStatus(old.ticket, { status: 'not_a_bug', fixed_version: '', player_message: '' });
  const { stats } = desk.incidentList();
  assert.equal(stats.reports, 3);
  assert.equal(stats.statuses_tracked, 3);
  assert.equal(stats.last_day, 1);
  assert.equal(stats.last_week, 2);
  assert.deepEqual(stats.by_status, { new: 1, investigating: 0, awaiting_player_test: 1, fixed: 0, cannot_reproduce: 0, duplicate: 0, not_a_bug: 1, closed: 0 });
  assert.deepEqual(stats.by_feedback, { pending: 0, fixed: 0, not_fixed: 1 });
  assert.equal(stats.crashes, 1);
  assert.equal(stats.by_session_end.native_exception, 1);
  assert.equal(stats.by_session_end.hang, 1);
  assert.deepEqual(stats.dumps, { stored: 1, uploading: 0 });
  assert.deepEqual(stats.by_launcher_version, { '0.2.0': 2, '0.1.0': 1 });
  desk.deleteIncident(crashed.ticket);
  assert.equal(desk.incidentList().stats.crashes, 0);
});

test('workflow: an upload left unfinished past its day takes no more chunks, before any trim runs', () => {
  const { desk, advance } = makeDesk({ limits: false });
  const dump = minidump(2 * INCIDENT.dumpChunkBytes);
  const filed = call(desk, withDump({}, dump));
  assert.equal(upload(desk, filed, dump.subarray(0, INCIDENT.dumpChunkBytes))[0].code, 'ok');
  advance(INCIDENT.dumpPendingMs);
  const late = desk.chunk(frame(filed.ticket, filed.receipt, INCIDENT.dumpChunkBytes, dump.subarray(INCIDENT.dumpChunkBytes)), '203.0.113.7');
  assert.equal(late.code, 'no_dump');
  assert.equal(desk.incidents.dumpStored(filed.ticket), INCIDENT.dumpChunkBytes);
  assert.equal(call(desk, { op: 'incident.dump_end', ...claim(filed) }).code, 'no_dump');
});
