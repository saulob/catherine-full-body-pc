// Optional multiplayer diagnostics of a report: a strict whitelist of enums and bounded counters, stored apart from the
// fields the player previewed, shown to the dashboard and filtered by mode. Old clients send none and work as before.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { ONLINE_ENUMS, ONLINE_FIELDS, ONLINE_LIMITS } from '../../src/reports/incidents.js';
import { call, makeDesk, report } from './harness.js';

const FULL = {
  service: 'connected', mode: 'versus_ranked', lobby_state: 'in_match', role: 'host', protocol: 3, connect_failure: 'none',
  disconnect_reason: 'desync', rtt_ms: 84, jitter_ms: 12, packets_sent: 12000, packets_received: 11950, packets_lost: 50,
  retransmits: 31, sync_failure: 'checksum',
};
const claim = (filed) => ({ ticket: filed.ticket, receipt: filed.receipt });

function refusal(desk, online) {
  return call(desk, report({ online }));
}

test('online: a full set of diagnostics is stored, read back by its owner and shown to the dashboard', () => {
  const { desk } = makeDesk();
  const filed = call(desk, report({ online: FULL }));
  assert.equal(filed.code, 'ok');
  assert.deepEqual(call(desk, { op: 'incident.read', ...claim(filed) }).report.online, FULL);
  assert.deepEqual(desk.incidentForAdmin(filed.ticket).online, FULL);
  const [row] = desk.incidentList().incidents;
  assert.equal(row.online_mode, 'versus_ranked');
  assert.ok(!('online' in row));
});

test('online: every field is optional, and the key order of the request does not matter', () => {
  const { desk } = makeDesk({ limits: false });
  const partial = call(desk, report({ online: { mode: 'coop', service: 'connecting' } }));
  assert.deepEqual(desk.incidentForAdmin(partial.ticket).online, { service: 'connecting', mode: 'coop' });
  const reversed = Object.fromEntries(Object.entries(FULL).reverse());
  const sent = report({ online: reversed });
  const first = call(desk, sent);
  assert.equal(call(desk, { ...sent, online: FULL }).ticket, first.ticket);
  const empty = call(desk, report({ online: {} }));
  assert.equal(empty.code, 'ok');
  assert.equal(desk.incidentList().incidents.find((r) => r.ticket === empty.ticket).online_mode, 'none');
});

test('online: an unknown field or value is refused naming the field, and nothing is stored', () => {
  const { desk } = makeDesk({ limits: false });
  const named = (online, detail) => {
    const answer = refusal(desk, online);
    assert.equal(answer.code, 'bad_request', JSON.stringify(online));
    assert.equal(answer.detail, detail, JSON.stringify(online));
  };
  for (const raw of ['ip', 'address', 'room_code', 'lobby_code', 'password', 'token', 'packets', 'payload', 'peer']) {
    named({ ...FULL, [raw]: 'x' }, `online.${raw}`);
  }
  for (const [field, values] of Object.entries(ONLINE_ENUMS)) {
    for (const wrong of ['', 'CONNECTED', `${values[0]} `, 1, null, true, [values[0]], { value: values[0] }]) named({ [field]: wrong }, `online.${field}`);
  }
  for (const [field, most] of Object.entries(ONLINE_LIMITS)) {
    for (const wrong of [-1, most + 1, 1.5, '3', null, Number.NaN, 1e20]) named({ [field]: wrong }, `online.${field}`);
    assert.equal(refusal(desk, { [field]: most }).code, 'ok');
    assert.equal(refusal(desk, { [field]: 0 }).code, 'ok');
  }
  for (const wrong of [null, 'connected', 3, [], [FULL]]) named(wrong, 'online');
  assert.equal(desk.incidentList().incidents.length, 2 * Object.keys(ONLINE_LIMITS).length);
  assert.deepEqual(Object.keys(ONLINE_ENUMS).concat(Object.keys(ONLINE_LIMITS)).sort(), [...ONLINE_FIELDS].sort());
});

test('online: an IP address, a room code or a packet cannot reach storage through any whitelisted field', () => {
  const { desk } = makeDesk({ limits: false });
  for (const smuggled of ['203.0.113.7', 'ROOM-1234', 'deadbeef00ff', '{"raw":1}']) {
    for (const field of ONLINE_FIELDS) assert.equal(refusal(desk, { [field]: smuggled }).code, 'bad_request', field);
  }
  call(desk, report({ online: FULL }));
  const stored = desk.host.sql.get('SELECT online FROM incidents').online;
  assert.deepEqual(Object.keys(JSON.parse(stored)), ONLINE_FIELDS.filter((f) => f in FULL));
});

test('online: a repeated request must carry the same diagnostics; without them it is another request', () => {
  const { desk } = makeDesk();
  const sent = report({ online: FULL });
  const first = call(desk, sent);
  assert.equal(call(desk, sent).replayed, true);
  assert.equal(call(desk, { ...sent, online: { ...FULL, rtt_ms: 85 } }).code, 'bad_request');
  const { online: _dropped, ...without } = sent;
  assert.equal(call(desk, without).code, 'bad_request');
  assert.equal(desk.incidentList().incidents.length, 1);
  assert.equal(first.code, 'ok');
});

test('online: reports without diagnostics keep working and are told apart in the list and statistics', () => {
  const { desk } = makeDesk({ limits: false });
  const plain = call(desk, report());
  call(desk, report({ online: FULL }));
  call(desk, report({ online: { service: 'off', mode: 'none' } }));
  call(desk, report({ online: { service: 'connected', mode: 'coop' } }));
  assert.equal(call(desk, { op: 'incident.read', ...claim(plain) }).report.online, undefined);
  assert.equal(desk.incidentForAdmin(plain.ticket).online, null);
  const { incidents, stats } = desk.incidentList();
  assert.deepEqual(incidents.map((r) => r.online_mode).sort(), ['', 'coop', 'none', 'versus_ranked']);
  assert.equal(stats.online, 3);
  assert.equal(stats.online_sessions, 2);
  assert.equal(stats.by_online_mode.versus_ranked, 1);
  assert.equal(stats.by_online_mode.coop, 1);
  assert.equal(stats.by_online_mode.none, 1);
});
