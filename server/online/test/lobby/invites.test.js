// Invitations, adapted from El Chavo Kart's eck-lobby test/invites.test.js: a friend in game is invited to the sender's
// hidden two-seat session, which holds the remote seat for that friend alone until an answer, a cancel or the expiry.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { PROTECTION } from '../../src/lobby/abuse.js';
import { LIMITS, Lobby } from '../../src/lobby/lobby.js';
import { sha256Hex } from '../../src/shared/sha256.js';
import { LocalHost, sqliteStore } from '../../local/host.js';
import { Client, ROOM, makeLobby } from './harness.js';

let nextIp = 10;
function player(env, fields = {}, ip = null) {
  const client = env.connect(ip ?? `198.51.${100 + (nextIp >> 8)}.${nextIp++ & 0xff}`);
  const reply = client.hello({ relay: true, online_protocol: 1, client: 'game', ...fields });
  assert.equal(reply.code, 'ok');
  if (!Object.hasOwn(fields, 'client') || fields.client === 'game') activity(client, 'main_menu');
  client.friendCode = reply.friend_code;
  return client;
}

function activity(client, state) {
  assert.equal(client.call('presence.game', { state }).code, 'ok');
}

function befriend(a, b) {
  assert.equal(b.call('friends.add', { code: a.friendCode }).state, 'pending');
  assert.equal(a.call('friends.accept', { account: b.account }).code, 'ok');
  a.inbox = [];
  b.inbox = [];
}

// The sender's hidden session: created first, invited into only once its seat is confirmed.
function session(client) {
  const created = client.call('room.create', { ...ROOM, invite_only: true });
  assert.equal(created.code, 'ok');
  assert.equal(created.private_code, undefined);
  client.session = created.room.id;
  activity(client, 'waiting');
  return client.session;
}

function setup(friends = 1, env = makeLobby({ log: () => {} })) {
  const host = player(env, { name: 'Host' });
  const others = Array.from({ length: friends }, (_, i) => player(env, { name: `Friend${i}` }));
  for (const f of others) befriend(host, f);
  const room = session(host);
  return { env, host, friends: others, room };
}

const invite = (host, target, room = host.session) => host.call('invite.send', { room, to: [target.account] });
const received = (client) => client.events('invite.received').at(-1);
const count = (env) => env.host.sql.get('SELECT COUNT(*) AS n FROM invitations').n;

test('the session is private, has no code and is never listed', () => {
  const { env, host, friends: [f], room } = setup();
  const watcher = player(env);
  assert.equal(watcher.call('room.search', { world: 0 }).total, 0);
  assert.equal(watcher.call('rooms.list').rooms.length, 0);
  assert.equal(f.call('friends.list').friends[0].room, undefined);
  assert.equal(host.call('room.create', { ...ROOM, invite_only: true, code: 'ABCD-EF23' }).code, 'in_room');
  assert.equal(watcher.call('room.create', { ...ROOM, invite_only: true, code: 'ABCD-EF23' }).code, 'bad_request');
  assert.equal(f.call('room.join', { room }).code, 'not_found');
});

test('only friends can be invited, only from the sender\'s own session', () => {
  const { env, host, friends: [f] } = setup();
  const stranger = player(env);
  assert.equal(invite(host, stranger).code, 'not_friends');
  assert.equal(host.call('invite.send', { room: host.session, to: [host.account] }).code, 'bad_request');
  assert.equal(host.call('invite.send', { room: host.session, to: [] }).code, 'bad_request');
  // A coded private room is not an invitation session; the sender's own public room is (see the Search tests).
  const other = player(env);
  befriend(other, f);
  const coded = other.call('room.create', { ...ROOM, private: true }).room.id;
  assert.equal(invite(other, f, coded).code, 'not_found');
  assert.equal(f.call('invite.send', { room: host.session, to: [host.account] }).code, 'not_found');
  assert.equal(count(env), 0);
});

test('a friend is available only in game, compatible and free; launcher-only is online but not in game', () => {
  const env = makeLobby({ log: () => {} });
  const host = player(env, { name: 'Host' });
  const launcher = player(env, { client: 'launcher' });
  const legacy = player(env, { client: undefined });
  const usa = player(env, { build: 'CUSA14836-1.00' });
  const gamer = player(env);
  for (const f of [launcher, legacy, usa, gamer]) befriend(host, f);
  session(host);
  const rows = Object.fromEntries(host.call('friends.list').friends.map((r) => [r.account, r]));
  assert.deepEqual([rows[launcher.account].online, rows[launcher.account].in_game, rows[launcher.account].available],
    [true, false, false]);
  assert.equal(rows[legacy.account].in_game, false);
  assert.deepEqual([rows[usa.account].in_game, rows[usa.account].available], [true, false]);
  assert.deepEqual([rows[gamer.account].in_game, rows[gamer.account].available], [true, true]);
  assert.equal(invite(host, launcher).code, 'not_in_game');
  assert.equal(invite(host, usa).code, 'version_mismatch');
  launcher.drop();
  assert.equal(invite(host, launcher).code, 'offline');
  assert.equal(host.call('friends.list').friends.find((r) => r.account === launcher.account).online, false);
  // A friend sitting alone in its own session is free; one in a full room is busy.
  session(gamer);
  assert.equal(host.call('friends.list').friends.find((r) => r.account === gamer.account).available, true);
  const bad = env.connect('198.51.200.1');
  assert.equal(bad.hello({ client: 'phone' }).code, 'bad_request');
});

test('a game session arriving or leaving is told to friends as friend.status', () => {
  const env = makeLobby({ log: () => {} });
  const a = player(env, { client: 'launcher' });
  const b = player(env);
  befriend(a, b);
  const game = env.connect('198.51.201.1');
  game.account = a.account;
  assert.equal(game.hello({ client: 'game', online_protocol: 1 }).code, 'ok');
  assert.deepEqual(b.events('friend.status').map((e) => e.in_game), [true]);
  game.drop();
  assert.deepEqual(b.events('friend.status').map((e) => e.in_game), [false]);
  assert.deepEqual(b.events('friend.offline'), []);
});

test('the recipient hears it with a gen; only the recipient can accept, then join; nobody else can enter', () => {
  const { env, host, friends: [f], room } = setup(2);
  const other = setup(0, env).host;
  const sent = invite(host, f);
  assert.equal(sent.code, 'ok');
  assert.match(sent.invitation, /^[0-9a-f]{32}$/);
  assert.equal(sent.expires, env.clock.now + LIMITS.inviteMs);
  const heard = received(f);
  assert.deepEqual([heard.invitation, heard.gen, heard.room, heard.name, heard.slots, heard.players],
    [sent.invitation, sent.gen, room, 'Host', 2, 1]);
  assert.equal(other.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'not_found');
  const answer = f.call('invite.answer', { invitation: sent.invitation, accept: true });
  assert.deepEqual([answer.code, answer.room, answer.gen], ['ok', room, sent.gen]);
  assert.deepEqual(host.events('invite.answered').map((e) => [e.invitation, e.accept, e.gen]), [[sent.invitation, true, sent.gen]]);
  const intruder = player(env);
  assert.equal(intruder.call('room.join', { room }).code, 'not_found');
  assert.equal(f.call('room.join', { room }).code, 'ok');
  assert.equal(count(env), 0);
  assert.equal(host.events('room.member_joined').length, 1);
  assert.equal(invite(host, f).code, 'already_in_room');
});

test('a joiner who is invited but has not accepted cannot join; a recipient leaving its own session can', () => {
  const { env, host, friends: [f], room } = setup();
  const sent = invite(host, f);
  assert.equal(f.call('room.join', { room }).code, 'not_found');
  session(f);
  assert.equal(f.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'ok');
  assert.equal(f.call('room.join', { room }).code, 'in_room');
  f.call('room.leave', { room: f.session });
  assert.equal(f.call('room.join', { room }).code, 'ok');
  assert.equal(count(env), 0);
});

test('compatibility is checked at send and again at accept; a refused accept leaves the invitation', () => {
  const { env, host, friends: [f] } = setup();
  const sent = invite(host, f);
  const launcher = env.connect('198.51.202.1');
  launcher.account = f.account;
  launcher.secret = f.secret;
  assert.equal(launcher.hello({ client: 'launcher', online_protocol: 1 }).code, 'ok');
  assert.equal(launcher.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'not_in_game');
  const usa = env.connect('198.51.202.2');
  usa.account = f.account;
  usa.secret = f.secret;
  assert.equal(usa.hello({ client: 'game', online_protocol: 1, build: 'CUSA14836-1.00' }).code, 'ok');
  assert.equal(usa.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'version_mismatch');
  assert.equal(f.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'ok');
});

test('capacity: one remote seat; a second friend is refused (invite_limit), the same friend is re-invited (replaced)', () => {
  const { env, host, friends: [a, b] } = setup(2);
  const first = invite(host, a);
  assert.equal(invite(host, b).code, 'invite_limit');
  assert.equal(host.call('invite.send', { room: host.session, to: [a.account, b.account] }).code, 'invite_limit');
  const again = invite(host, a);
  assert.equal(again.code, 'ok');
  assert.ok(again.gen > first.gen);
  assert.deepEqual(a.events('invite.cancelled').map((e) => [e.invitation, e.reason, e.gen]), [[first.invitation, 'replaced', first.gen]]);
  assert.equal(count(env), 1);
  assert.equal(a.call('invite.answer', { invitation: first.invitation, accept: true }).code, 'not_found');
  // Accepted and joined: the room is full.
  a.call('invite.answer', { invitation: again.invitation, accept: true });
  assert.equal(a.call('room.join', { room: host.session }).code, 'ok');
  assert.equal(invite(host, b).code, 'room_full');
});

test('a reserved seat refuses a full room and a room another player filled', () => {
  const { env, host, friends: [a, b] } = setup(2);
  const sent = invite(host, a);
  assert.equal(sent.code, 'ok');
  const pair = player(env);
  befriend(pair, b);
  const room = session(pair);
  const c = player(env);
  befriend(pair, c);
  const to = invite(pair, c);
  c.call('invite.answer', { invitation: to.invitation, accept: true });
  assert.equal(c.call('room.join', { room }).code, 'ok');
  assert.equal(invite(pair, b).code, 'room_full');
  assert.equal(invite(host, b).code, 'invite_limit');
});

test('decline tells the sender and frees the seat; the decliner hears nothing back', () => {
  const { env, host, friends: [a, b] } = setup(2);
  const sent = invite(host, a);
  assert.deepEqual(a.call('invite.answer', { invitation: sent.invitation, accept: false }), { re: a.seq, code: 'ok' });
  assert.deepEqual(host.events('invite.answered').map((e) => [e.invitation, e.accept, e.gen]), [[sent.invitation, false, sent.gen]]);
  assert.deepEqual(a.events('invite.cancelled'), []);
  assert.equal(a.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'not_found');
  assert.equal(count(env), 0);
  assert.equal(invite(host, b).code, 'ok');
});

test('a matchmaking intent follows the sender\'s temporary room and survives a normal leave', () => {
  const env = makeLobby({ log: () => {} });
  const host = player(env, { name: 'Host' });
  const f = player(env, { name: 'Friend' });
  befriend(host, f);
  const { room: { id: first } } = host.call('room.create', { ...ROOM, mode: 'versus_casual' });
  assert.equal(host.call('invite.send', { room: first, to: [f.account], intent: true, mode: 'versus_ranked' }).code, 'bad_request');
  const sent = host.call('invite.send', { room: first, to: [f.account], intent: true, mode: 'versus_casual' });
  assert.equal(sent.code, 'ok');
  assert.equal(received(f).mode, 'versus_casual');
  assert.equal(host.call('room.leave', { room: first }).code, 'ok');
  assert.equal(count(env), 1); // the temporary room went, the intent stayed
  const next = host.call('room.create', { ...ROOM, mode: 'versus_casual', ints: [[0x4c, 0], [0x4d, 1]] });
  assert.equal(next.code, 'ok');
  const target = next.room.id;
  assert.equal(host.call('invite.retarget', { invitation: sent.invitation, room: target }).code, 'ok');
  const dest = f.events('invite.destination').at(-1);
  assert.deepEqual([dest.room, dest.mode], [String(target), 'versus_casual']);
  const answer = f.call('invite.answer', { invitation: sent.invitation, accept: true });
  assert.deepEqual([answer.code, answer.room], ['ok', String(target)]);
  host.drop();
  env.advance(LIMITS.graceMs + 1);
  assert.equal(count(env), 0); // a disconnect ends it
});

test('a room-less pre-match intent is delivered at once and joins once the sender creates its room', () => {
  const env = makeLobby({ log: () => {} });
  const host = player(env, { name: 'Host' });
  const f = player(env, { name: 'Friend' });
  befriend(host, f);
  // No room yet (pre-match Character/Stage Select): the invitation is delivered immediately with room 0.
  const sent = host.call('invite.send', { to: [f.account], intent: true, mode: 'versus_ranked' });
  assert.equal(sent.code, 'ok');
  assert.equal(count(env), 1);
  const recv = received(f);
  assert.deepEqual([recv.mode, recv.room], ['versus_ranked', '0']);
  // Accepting before a room exists parks the invitee until the destination arrives.
  const parked = f.call('invite.answer', { invitation: sent.invitation, accept: true });
  assert.deepEqual([parked.code, parked.waiting], ['ok', true]);
  // The sender creates its Ranked room and attaches it to the pending intent.
  const next = host.call('room.create', { ...ROOM, mode: 'versus_ranked', ints: [[0x4c, 0], [0x4d, 0]] });
  assert.equal(next.code, 'ok');
  const target = next.room.id;
  assert.equal(host.call('invite.retarget', { invitation: sent.invitation, room: target }).code, 'ok');
  const dest = f.events('invite.destination').at(-1);
  assert.deepEqual([dest.room, dest.mode], [String(target), 'versus_ranked']);
  const answer = f.call('invite.answer', { invitation: sent.invitation, accept: true });
  assert.deepEqual([answer.code, answer.room], ['ok', String(target)]);
});

test('a Friend Match intent reserves the inviter\'s mode 2 room and is consumed by the join', () => {
  const env = makeLobby({ log: () => {} });
  const host = player(env, { name: 'Host' });
  const f = player(env, { name: 'Friend' });
  befriend(host, f);
  const { room: { id } } = host.call('room.create', { ...ROOM, mode: 'versus_private' });
  activity(host, 'waiting');
  const sent = host.call('invite.send', { room: id, to: [f.account], intent: true, mode: 'versus_private' });
  assert.equal(sent.code, 'ok');
  const recv = received(f);
  assert.deepEqual([recv.mode, recv.room], ['versus_private', String(id)]);
  const answer = f.call('invite.answer', { invitation: sent.invitation, accept: true });
  assert.deepEqual([answer.code, answer.room], ['ok', String(id)]);
  const joined = f.call('room.join', { room: id, invitation: sent.invitation });
  assert.equal(joined.code, 'ok');
  assert.equal(count(env), 0);
  assert.equal(host.events('room.member_joined').at(-1).member.name, 'Friend');
});

test('presence expires and invitations require both safe game states at send and acceptance', () => {
  const { env, host, friends: [f] } = setup();
  for (const state of ['story', 'babel', 'colosseum', 'versus_ranked', 'versus_casual', 'versus_private', 'loading',
    'preparing', 'saving', 'results', 'unknown']) {
    activity(f, state);
    const [row] = host.call('friends.list').friends;
    assert.deepEqual([row.activity, row.available], [state, false]);
    assert.equal(invite(host, f).code, 'busy');
  }
  assert.deepEqual(f.events('invite.received'), []);
  for (const state of ['main_menu', 'mode_select', 'online_menu', 'options', 'ranking', 'safe_menu', 'waiting']) {
    activity(f, state);
    assert.equal(host.call('friends.list').friends[0].available, true);
  }
  const { invitation } = invite(host, f);
  activity(f, 'story');
  assert.deepEqual(f.call('invite.list').invitations, []);
  assert.equal(f.call('invite.answer', { invitation, accept: true }).code, 'busy');
  activity(f, 'options');
  activity(host, 'loading');
  assert.equal(f.call('invite.answer', { invitation, accept: true }).code, 'busy');
  activity(host, 'waiting');
  assert.equal(f.call('invite.answer', { invitation, accept: false }).code, 'ok');
  assert.equal(host.call('friends.list').friends[0].activity, 'options');
  env.advance(LIMITS.gamePresenceMs);
  const [stale] = host.call('friends.list').friends;
  assert.deepEqual([stale.activity, stale.available, stale.availability_reason], ['unknown', false, 'stale']);
});

test('reversed matchmaking consumes the original invitation and reserves the exact participants', () => {
  const { env, host, friends: [f] } = setup();
  assert.equal(host.call('room.leave', { room: host.session }).code, 'ok');
  const mode = 'versus_ranked';
  const { room: first } = host.call('room.create', { ...ROOM, mode });
  const { invitation, gen } = host.call('invite.send', { room: first.id, to: [f.account], intent: true, mode });
  assert.equal(host.call('room.leave', { room: first.id }).code, 'ok');
  assert.deepEqual(f.call('invite.list').invitations.map((v) => [v.invitation, v.joinable]), [[invitation, false]]);
  assert.equal(f.call('invite.answer', { invitation, accept: true }).waiting, true);
  const { room: replacement } = f.call('room.create', { ...ROOM, mode, invitation });
  const stranger = player(env, { name: 'Stranger' });
  const { room: other } = stranger.call('room.create', { ...ROOM, mode });
  assert.equal(host.call('room.join', { room: other.id, invitation }).code, 'not_found');
  assert.deepEqual(host.call('room.search', { world: 1, invitation }).rooms.map((r) => r.id), [replacement.id]);
  const outside = player(env);
  assert.equal(outside.call('room.join', { room: replacement.id }).code, 'full');
  assert.deepEqual(outside.call('room.search', { world: 1 }).rooms.map((r) => r.id), [other.id]);
  const joined = host.call('room.join', { room: replacement.id, invitation });
  assert.deepEqual([joined.code, joined.invitation, joined.gen], ['ok', invitation, gen]);
  assert.deepEqual(host.events('invite.used').map((e) => [e.invitation, e.account]), [[invitation, f.account]]);
  assert.deepEqual(f.events('invite.used').map((e) => [e.invitation, e.account]), [[invitation, host.account]]);
  assert.equal(count(env), 0);
  const { match } = host.call('match.start', { room: replacement.id, mode });
  assert.equal(env.host.sql.get('SELECT invited FROM matches WHERE id = ?', match).invited, 1);
  env.advance(LIMITS.inviteMs + 1);
  assert.deepEqual(host.events('invite.expired'), []);
  assert.deepEqual(f.events('invite.expired'), []);
});

test('the sender cancels: the recipient is told and can no longer accept or join', () => {
  const { env, host, friends: [a] } = setup();
  const sent = invite(host, a);
  assert.equal(a.call('invite.cancel', { invitation: sent.invitation }).code, 'ok');
  assert.equal(count(env), 1);
  assert.equal(host.call('invite.cancel', { invitation: sent.invitation }).code, 'ok');
  assert.deepEqual(a.events('invite.cancelled').map((e) => [e.invitation, e.reason, e.gen]), [[sent.invitation, 'cancelled', sent.gen]]);
  assert.equal(a.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'not_found');
  // Cancelling after an accept takes back the seat too.
  const next = invite(host, a);
  a.call('invite.answer', { invitation: next.invitation, accept: true });
  host.call('invite.cancel', { invitation: next.invitation });
  assert.equal(a.call('room.join', { room: host.session }).code, 'not_found');
});

test(`invitations expire after ${LIMITS.inviteMs / 1000} s on the alarm, for both sides; an accepted one as long again`, () => {
  const { env, host, friends: [a, b] } = setup(2);
  assert.equal(LIMITS.inviteMs, 60 * 1000);
  const sent = invite(host, a);
  env.advance(LIMITS.inviteMs - 1);
  assert.equal(count(env), 1);
  env.advance(1);
  assert.equal(count(env), 0);
  assert.deepEqual(a.events('invite.expired').map((e) => [e.invitation, e.gen]), [[sent.invitation, sent.gen]]);
  assert.deepEqual(host.events('invite.expired').map((e) => [e.invitation, e.room, e.account]),
    [[sent.invitation, host.session, a.account]]);
  assert.equal(a.call('invite.answer', { invitation: sent.invitation, accept: true }).code, 'not_found');
  activity(host, 'waiting');
  activity(b, 'main_menu');
  const late = invite(host, b);
  env.advance(LIMITS.inviteMs - 1000);
  activity(host, 'waiting');
  activity(b, 'main_menu');
  assert.equal(b.call('invite.answer', { invitation: late.invitation, accept: true }).code, 'ok');
  env.advance(LIMITS.inviteMs - 1);
  assert.equal(b.call('room.join', { room: host.session }).code, 'ok');
});

test('the host leaving or dropping ends the invitations; they die with their room', () => {
  const { env, host, friends: [a] } = setup();
  const sent = invite(host, a);
  assert.equal(host.call('room.leave', { room: host.session }).code, 'ok');
  assert.deepEqual(a.events('invite.cancelled').map((e) => [e.invitation, e.reason]), [[sent.invitation, 'host_left']]);
  assert.equal(count(env), 0);
  const room = session(host);
  const again = invite(host, a);
  a.call('invite.answer', { invitation: again.invitation, accept: true });
  host.drop();
  env.advance(LIMITS.graceMs + 1);
  assert.deepEqual(a.events('invite.cancelled').map((e) => [e.invitation, e.reason]), [[again.invitation, 'room_closed']]);
  assert.equal(a.call('room.join', { room }).code, 'not_found');
  assert.equal(count(env), 0);
});

test('stale events are recognisable: every event of an invitation carries its gen, and gens only grow', () => {
  const { env, host, friends: [a] } = setup();
  const gens = [];
  for (let i = 0; i < 3; i++) gens.push(invite(host, a).gen);
  assert.deepEqual([...gens].sort((x, y) => x - y), gens);
  assert.equal(new Set(gens).size, 3);
  const cancelled = a.events('invite.cancelled').map((e) => e.gen);
  const heard = a.events('invite.received').map((e) => e.gen);
  assert.deepEqual(cancelled, gens.slice(0, 2));
  assert.deepEqual(heard, gens);
  // A client holding gen N drops any later-arriving event with a smaller gen.
  assert.ok(cancelled.every((g) => g < heard.at(-1)));
  const [listed] = a.call('invite.list').invitations;
  assert.equal(listed.gen, gens[2]);
  // The counter survives a restart of the object.
  const reopened = new env.lobby.constructor(env.host);
  assert.equal(reopened.nextInviteGen(), gens[2] + 1);
});

test('invitations are rate limited per account (ECK: 20, then 1 per 3 s)', () => {
  const { env, host, friends: [a] } = setup();
  const codes = [];
  for (let i = 0; i < PROTECTION.inviteAccount.burst + 1; i++) codes.push(invite(host, a).code);
  assert.deepEqual(codes.slice(0, -1).every((c) => c === 'ok'), true);
  assert.equal(codes.at(-1), 'limit');
  env.advance(3000);
  assert.equal(invite(host, a).code, 'ok');
});

test('storage from before invitation generations opens unchanged: one additive column, old rows expire quietly', () => {
  const store = sqliteStore();
  const before = [
    `CREATE TABLE meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)`,
    `CREATE TABLE accounts (account TEXT PRIMARY KEY, secret_hash TEXT NOT NULL, code TEXT NOT NULL UNIQUE,
       name TEXT NOT NULL, created INTEGER NOT NULL, seen INTEGER NOT NULL, session INTEGER NOT NULL DEFAULT 0)`,
    `CREATE TABLE friends (account TEXT NOT NULL, friend TEXT NOT NULL, since INTEGER NOT NULL, PRIMARY KEY (account, friend))`,
    `CREATE TABLE invitations (id TEXT PRIMARY KEY, room INTEGER NOT NULL, sender TEXT NOT NULL,
       target TEXT NOT NULL, ms INTEGER NOT NULL, state TEXT NOT NULL)`,
  ];
  for (const q of before) store.run(q);
  const now = 1_700_000_000_000;
  const hash = sha256Hex('ab'.repeat(32));
  store.run(`INSERT INTO meta (k, v) VALUES ('salt', 'aa'), ('room_id', '4200')`);
  store.run('INSERT INTO accounts VALUES (?, ?, ?, ?, ?, ?, 0)', '111', hash, 'AAAABBBB', 'Old', now - 1e9, now - 1e9);
  store.run('INSERT INTO accounts VALUES (?, ?, ?, ?, ?, ?, 0)', '222', hash, 'CCCCDDDD', 'Pal', now - 1e9, now - 1e9);
  store.run('INSERT INTO friends VALUES (?, ?, ?), (?, ?, ?)', '111', '222', now - 1e9, '222', '111', now - 1e9);
  store.run('INSERT INTO invitations VALUES (?, ?, ?, ?, ?, ?)', 'ab'.repeat(16), 4200, '111', '222', now - 1000, 'used');
  const clock = { now };
  const host = new LocalHost(store, { now: () => clock.now, log: (text) => { throw new Error(text); } });
  const lobby = new Lobby(host);
  const columns = host.sql.all('PRAGMA table_info(invitations)').map((c) => c.name);
  assert.deepEqual(columns, ['id', 'room', 'sender', 'target', 'ms', 'state', 'gen', 'intent', 'mode']);
  assert.equal(host.sql.get('SELECT gen FROM invitations').gen, 0);
  assert.equal(lobby.meta('salt'), 'aa');
  assert.equal(host.sql.get('SELECT COUNT(*) AS n FROM friends').n, 2);
  const old = new Client(lobby, host, '198.51.250.1');
  old.account = '111';
  assert.equal(old.hello({ client: 'game', online_protocol: 1 }).friend_code, 'AAAA-BBBB');
  clock.now += LIMITS.inviteMs;
  lobby.alarm();
  assert.equal(host.sql.get('SELECT COUNT(*) AS n FROM invitations').n, 0);
  assert.equal(old.events('invite.expired').length, 0);
  new Lobby(host);
  assert.equal(lobby.meta('schema'), '15');
});
