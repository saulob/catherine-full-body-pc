// The game's Search path, as seen in a real session: the host "Make"s a public two-seat room (0x4d = 2) and waits; the
// guest picks that friend, reads its room id from the friend list (GetUserInfoListA), its data (room.external) and joins
// by id. The host may also invite a friend from inside that public room, which reserves the remote seat.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { LIMITS } from '../../src/lobby/lobby.js';
import { ROOM, makeLobby } from './harness.js';

const BUILD = { build: 'CUSA14836-1.00', compat: 'cfb-western-1', online_protocol: 1, dlc: true, client: 'game', relay: true };
const MAKE = { ...ROOM, ints: [[0x4c, 3], [0x4d, 2]] };

let nextIp = 10;
function player(env, fields = {}, ip = null) {
  const client = env.connect(ip ?? `198.51.120.${nextIp++}`);
  const reply = client.hello({ ...BUILD, ...fields });
  assert.equal(reply.code, 'ok');
  assert.equal(client.call('presence.game', { state: 'online_menu' }).code, 'ok');
  client.friendCode = reply.friend_code;
  return client;
}

function befriend(a, b) {
  assert.equal(b.call('friends.add', { code: a.friendCode }).state, 'pending');
  assert.equal(a.call('friends.accept', { account: b.account }).code, 'ok');
  a.inbox = [];
  b.inbox = [];
}

function make(client, room = MAKE) {
  const created = client.call('room.create', room);
  assert.equal(created.code, 'ok');
  assert.equal(client.call('presence.game', { state: 'waiting' }).code, 'ok');
  return created.room.id;
}

const rowOf = (viewer, friend) => viewer.call('friends.list').friends.find((f) => f.account === friend.account);

function pair(ipA = null, ipB = null) {
  const env = makeLobby({ log: () => {} });
  const b = player(env, { name: 'Host' }, ipB);
  const a = player(env, { name: 'Guest' }, ipA);
  befriend(b, a);
  return { env, a, b, room: make(b) };
}

function searchJoin(a, b, room) {
  const row = rowOf(a, b);
  assert.deepEqual([row.room, row.joinable, row.in_game, row.available], [room, true, true, true]);
  const [ext] = a.call('room.external', { rooms: [row.room] }).rooms;
  assert.equal(ext.id, room);
  assert.deepEqual(ext.ints, [[0x4c, 3], [0x4d, 2]]);
  assert.deepEqual(ext.bin_ext, MAKE.bin_ext);
  const joined = a.call('room.join', { room: row.room });
  assert.equal(joined.code, 'ok');
  return joined;
}

test('regression: a friend waiting in its public mode-2 room is found, read and joined through Search', () => {
  const { a, b, room } = pair();
  const row = rowOf(a, b);
  for (const hidden of ['code', 'ip', 'port', 'lan', 'public_ip']) assert.equal(row[hidden], undefined);
  const joined = searchJoin(a, b, room);
  assert.equal(joined.room.members.length, 2);
  assert.equal(b.events('room.member_joined').at(-1).member.name, 'Guest');
  assert.equal(rowOf(b, a).room, room);
  assert.equal(rowOf(b, a).joinable, false);
});

test('two-player capacity: a third friend sees the full room as not joinable and is refused', () => {
  const { env, a, b, room } = pair();
  const c = player(env, { name: 'Third' });
  befriend(b, c);
  searchJoin(a, b, room);
  assert.equal(rowOf(c, b).joinable, false);
  assert.equal(c.call('room.join', { room }).code, 'full');
});

test('an incompatible friend sees the room but not joinable, and the join is refused incompatible', () => {
  const env = makeLobby({ log: () => {} });
  const b = player(env, { name: 'Host' });
  const old = player(env, { name: 'Old', online_protocol: 2 });
  befriend(b, old);
  const room = make(b);
  assert.deepEqual([rowOf(old, b).room, rowOf(old, b).joinable], [room, false]);
  assert.equal(old.call('room.external', { rooms: [room] }).rooms.length, 0);
  assert.equal(old.call('room.join', { room }).code, 'incompatible');
});

test('two clients behind one address both work', () => {
  const { a, b, room } = pair('203.0.113.50', '203.0.113.50');
  searchJoin(a, b, room);
});

test('a private room stays out of public search and lists; friends do not see it without an invitation', () => {
  const env = makeLobby({ log: () => {} });
  const b = player(env, { name: 'Host' });
  const a = player(env, { name: 'Guest' });
  befriend(b, a);
  const room = make(b, { ...MAKE, private: true });
  assert.equal(a.call('room.search', { world: 0 }).total, 0);
  assert.equal(a.call('rooms.list').rooms.length, 0);
  assert.equal(rowOf(a, b).room, undefined);
  assert.equal(a.call('room.external', { rooms: [room] }).rooms.length, 0);
  assert.equal(a.call('room.join', { room }).code, 'not_found');
});

function invited() {
  const env = makeLobby({ log: () => {} });
  const b = player(env, { name: 'Host' });
  const a = player(env, { name: 'Guest' });
  const s = player(env, { name: 'Stranger' });
  befriend(b, a);
  befriend(b, s);
  const room = make(b);
  const sent = b.call('invite.send', { room, to: [a.account] });
  assert.equal(sent.code, 'ok');
  return { env, a, b, s, room, sent };
}

test('invite from an existing public room: it stays public, reserves the seat, the invitee joins through Search', () => {
  const { env, a, s, b, room } = invited();
  assert.equal(env.lobby.roomRow(Number(room)).private, 0);
  assert.equal(a.events('invite.received').at(-1).room, room);
  assert.equal(rowOf(s, b).joinable, false);
  assert.equal(s.call('room.join', { room }).code, 'full');
  assert.equal(s.call('room.search', { world: 0 }).total, 0);
  assert.equal(s.call('rooms.list').rooms[0].joinable, false);
  assert.equal(b.call('invite.send', { room, to: [s.account] }).code, 'invite_limit');
  searchJoin(a, b, room);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM invitations').n, 0);
});

test('an accepted invitation to a public room lets only the recipient take the seat', () => {
  const { a, b, s, room, sent } = invited();
  assert.equal(a.call('invite.answer', { invitation: sent.invitation, accept: true }).room, room);
  assert.equal(s.call('room.join', { room }).code, 'full');
  assert.equal(a.call('room.join', { room }).code, 'ok');
  assert.equal(b.events('room.member_joined').length, 1);
});

test('the reservation of a public room is released by expiry, decline, cancel and the host leaving', () => {
  let t = invited();
  t.env.advance(LIMITS.inviteMs + 1);
  assert.equal(rowOf(t.s, t.b).joinable, true);
  assert.equal(t.s.call('room.join', { room: t.room }).code, 'ok');

  t = invited();
  assert.equal(t.a.call('invite.answer', { invitation: t.sent.invitation, accept: false }).code, 'ok');
  assert.equal(t.s.call('room.search', { world: 0 }).total, 1);
  assert.equal(t.s.call('room.join', { room: t.room }).code, 'ok');

  t = invited();
  assert.equal(t.b.call('invite.cancel', { invitation: t.sent.invitation }).code, 'ok');
  assert.equal(t.s.call('room.join', { room: t.room }).code, 'ok');

  t = invited();
  assert.equal(t.b.call('room.leave', { room: t.room }).code, 'ok');
  assert.equal(t.env.host.sql.get('SELECT COUNT(*) AS n FROM invitations').n, 0);
  assert.equal(t.a.events('invite.cancelled').at(-1).reason, 'host_left');
});
