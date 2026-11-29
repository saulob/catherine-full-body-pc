// What the lobby does when a player goes away: a clean leave frees the seat at once, a dropped socket ends presence at once
// and frees the seat after LIMITS.graceMs, and invitations follow their room. The clock is the harness's.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { LIMITS } from '../../src/lobby/lobby.js';
import { makeLobby } from './harness.js';

const HIDDEN = 0x14000000;
const PUBLIC = 0x04000000;

let nextIp = 60;
function player(env, name) {
  const client = env.connect(`198.51.100.${nextIp++}`);
  assert.equal(client.hello({ name, relay: true }).code, 'ok');
  client.name = name;
  return client;
}

function befriend(a, b) {
  const code = a.lobby.accountRow(a.account).code;
  assert.equal(b.call('friends.add', { code }).code, 'ok');
  assert.equal(a.call('friends.accept', { account: b.account }).code, 'ok');
}

// Alpha hosts a public two-seat lobby, made public after creation as the game does; Bravo, a friend, joins.
function fullLobby(env) {
  const [alpha, bravo] = ['Alpha', 'Bravo'].map((name) => player(env, name));
  befriend(alpha, bravo);
  const created = alpha.call('room.create', { world: 1, slots: 2, flags: HIDDEN });
  assert.equal(created.code, 'ok');
  const room = created.room.id;
  assert.equal(alpha.call('room.set_internal', { room, flag_mask: HIDDEN, flag_value: PUBLIC }).code, 'ok');
  assert.equal(bravo.call('room.join', { room }).me, 0x20);
  for (const client of [alpha, bravo]) client.inbox = [];
  return { alpha, bravo, room };
}

const members = (client, room) => client.call('room.members', { room }).members.map((m) => m.name);
const friendOf = (client, other) => client.call('friends.list').friends.find((f) => f.account === other.account);

test('a clean leave removes the member and frees the seat at once, and closing the socket afterwards changes nothing', () => {
  const env = makeLobby({ log: () => {} });
  const { alpha, bravo, room } = fullLobby(env);
  assert.equal(bravo.call('room.leave', { room }).code, 'ok');
  assert.deepEqual(alpha.events('room.member_left').map((e) => [e.member, e.why]), [[0x20, 'leave']]);
  assert.deepEqual(alpha.events('peer.gone').map((e) => e.member), [0x20]);
  assert.deepEqual(members(alpha, room), ['Alpha']);

  bravo.drop();
  assert.deepEqual(alpha.events('friend.offline').map((e) => e.account), [bravo.account]);
  env.advance(LIMITS.graceMs + 1);
  assert.equal(alpha.events('room.member_left').length, 0);

  const charlie = player(env, 'Charlie');
  assert.equal(charlie.call('room.join', { room }).me, 0x20);
});

test('a dropped socket ends presence at once and the seat after the grace period, then the seat is reusable', () => {
  const env = makeLobby({ log: () => {} });
  const { alpha, bravo, room } = fullLobby(env);
  bravo.drop();

  assert.deepEqual(alpha.events('friend.offline').map((e) => e.account), [bravo.account]);
  assert.deepEqual([friendOf(alpha, bravo).online, friendOf(alpha, bravo).room], [false, undefined]);
  assert.deepEqual(members(alpha, room), ['Alpha', 'Bravo']);
  const charlie = player(env, 'Charlie');
  assert.equal(charlie.call('room.join', { room }).code, 'full');

  env.advance(LIMITS.graceMs - 1);
  assert.equal(alpha.events('room.member_left').length, 0);
  env.advance(1);
  assert.deepEqual(alpha.events('room.member_left').map((e) => [e.member, e.why]), [[0x20, 'disconnect']]);
  assert.deepEqual(members(alpha, room), ['Alpha']);
  assert.equal(charlie.call('room.join', { room }).me, 0x20);
});

test('a dropped member who comes back inside the grace period keeps the seat and is not announced as gone', () => {
  const env = makeLobby({ log: () => {} });
  const { alpha, bravo, room } = fullLobby(env);
  bravo.drop();
  env.advance(LIMITS.graceMs - 1000);
  const back = env.connect('198.51.100.200');
  back.account = bravo.account;
  back.secret = bravo.secret;
  assert.equal(back.hello({ name: 'Bravo', relay: true }).code, 'ok');
  assert.equal(back.call('room.resume', { room, member: 0x20 }).me, 0x20);
  env.advance(LIMITS.graceMs);
  assert.equal(alpha.events('room.member_left').length, 0);
  assert.equal(members(alpha, room).length, 2);
});

test('when every socket of a room drops, the room is gone after the grace period, not before', () => {
  const env = makeLobby({ log: () => {} });
  const { alpha, bravo, room } = fullLobby(env);
  const observer = player(env, 'Echo');
  const rooms = () => env.host.sql.get('SELECT COUNT(*) AS n FROM rooms').n;
  assert.equal(rooms(), 1);
  for (const client of [alpha, bravo]) client.drop();
  env.advance(LIMITS.graceMs - 1);
  assert.equal(rooms(), 1);
  env.advance(1);
  assert.equal(rooms(), 0);
  assert.equal(observer.call('room.join', { room }).code, 'not_found');
});

test('the lobby has no idle timer of its own for a seat: only a closed socket starts its grace period', () => {
  const env = makeLobby({ log: () => {} });
  const { alpha, room } = fullLobby(env);
  env.advance(LIMITS.graceMs * 10);
  assert.equal(alpha.events('room.member_left').length, 0);
  assert.deepEqual(members(alpha, room), ['Alpha', 'Bravo']);
});
