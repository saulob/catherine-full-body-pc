// What this lobby adds for Catherine: builds and compatibility keys, DLC, two seats, private rooms, invitations to rooms,
// matches and ratings, connection reports and the launcher's room list.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { PROTECTION } from '../../src/lobby/abuse.js';
import { BACKEND_VERSION, GAME, LIMITS, ONLINE_FPS, RATING, onlineRate } from '../../src/lobby/lobby.js';
import { SAMPLE_MS } from '../../src/lobby/metrics.js';
import { encodeRelayFrame, roomToken } from '../../src/lobby/relay.js';
import { ROOM, makeLobby } from './harness.js';

const USA = 'CUSA14836-1.00';
const EU_100 = 'CUSA15036-1.00';
const EU_101 = 'CUSA15036-1.01';
const WESTERN = { compat: 'cfb-western-1' };

let nextIp = 10;
function greeted(env, fields = {}) {
  const client = env.connect(`198.51.${nextIp >> 8}.${nextIp++ & 0xff}`);
  const reply = client.hello({ relay: true, online_protocol: 1, ...fields });
  assert.equal(reply.code, 'ok');
  client.friendCode = reply.friend_code;
  return client;
}

function host(env, fields = {}, room = {}) {
  const client = greeted(env, fields);
  const created = client.call('room.create', { ...ROOM, ...room });
  assert.equal(created.code, 'ok');
  client.room = created.room;
  client.created = created;
  return client;
}

function pair(env, fields = {}, room = {}) {
  const a = host(env, fields, room);
  const { name, ...rest } = fields;
  const b = greeted(env, rest);
  const joined = b.call('room.join', { room: a.room.id });
  assert.equal(joined.code, 'ok');
  b.room = joined.room;
  a.inbox = [];
  b.inbox = [];
  return { a, b, room: a.room.id };
}

function befriend(a, b) {
  assert.equal(b.call('friends.add', { code: a.friendCode }).state, 'pending');
  assert.equal(a.call('friends.accept', { account: b.account }).code, 'ok');
}

const env0 = () => makeLobby({ log: () => {} });

// ---- service, builds, compatibility ----

test('the service names this game and refuses any other at hello', () => {
  const env = env0();
  assert.equal(GAME, 'CatherineFullBody');
  const reply = env.connect().hello();
  assert.equal(reply.backend, BACKEND_VERSION);
  for (const game of ['Alienation', 'DragonsCrownPro', 'catherinefullbody']) {
    assert.equal(env.connect('192.0.2.50').hello({ game }).code, 'wrong_game', game);
  }
});

test('hello takes the three supported builds and refuses the others; compat and dlc are validated', () => {
  const env = env0();
  for (const build of [USA, EU_100, EU_101]) assert.equal(env.connect('192.0.2.60').hello({ build }).code, 'ok', build);
  for (const build of ['CUSA14836-1.01', 'CUSA15036-1.02', 'CUSA00062-1.00', '', 7]) {
    assert.equal(env.connect('192.0.2.61').hello({ build }).code, 'bad_request', String(build));
  }
  for (const compat of ['', 'CFB-Western', 'a'.repeat(33), 'cfb western', 7, null, 'cfb_western']) {
    assert.equal(env.connect('192.0.2.62').hello({ compat }).code, 'bad_request', String(compat));
  }
  assert.equal(env.connect('192.0.2.63').hello({ compat: 'a'.repeat(32) }).code, 'ok');
  for (const dlc of ['yes', 1, null]) assert.equal(env.connect('192.0.2.64').hello({ dlc }).code, 'bad_request', String(dlc));
});

test('USA and EU builds with the same compatibility key meet: search, join and relay', () => {
  const env = env0();
  const usa = host(env, { build: USA, ...WESTERN });
  const eu = greeted(env, { build: EU_101, ...WESTERN });
  const found = eu.call('room.search', { world: 1 });
  assert.deepEqual([found.total, found.incompatible], [1, 0]);
  assert.deepEqual([found.rooms[0].build, found.rooms[0].compat], [USA, 'cfb-western-1']);
  const joined = eu.call('room.join', { room: usa.room.id });
  assert.equal(joined.code, 'ok');
  assert.equal(eu.call('rooms.list').code, 'ok');
  usa.relay(encodeRelayFrame(roomToken(usa.room.key), joined.me, 1, Uint8Array.of(1, 2, 3)));
  assert.equal(eu.binary.length, 1);
});

test('without a key the build is the key: two builds never meet, and a different key or online protocol is refused', () => {
  const env = env0();
  const old = host(env, { build: EU_100 });
  const fresh = greeted(env, { build: EU_101 });
  assert.deepEqual([fresh.call('room.search', { world: 1 }).incompatible, fresh.call('room.join', { room: old.room.id }).code],
    [1, 'incompatible']);
  const western = host(env, { build: USA, ...WESTERN });
  const other = greeted(env, { build: USA, compat: 'cfb-western-2' });
  const refused = other.call('room.join', { room: western.room.id });
  assert.deepEqual([refused.code, refused.compat, refused.build], ['incompatible', 'cfb-western-1', USA]);
  const nextProtocol = greeted(env, { build: USA, ...WESTERN, online_protocol: 2 });
  assert.equal(nextProtocol.call('room.join', { room: western.room.id }).code, 'incompatible');
  assert.equal(nextProtocol.call('room.search', { world: 1 }).total, 0);
  assert.equal(greeted(env, { build: EU_101, ...WESTERN }).call('room.join', { room: western.room.id }).code, 'ok');
  env.advance(SAMPLE_MS);
  const rejects = env.host.sql.all(`SELECT value FROM metrics_daily_dimensions WHERE dimension = 'reject' ORDER BY value`);
  assert.deepEqual(rejects.map((r) => r.value), ['compat', 'online_protocol']);
});

test('online play is 30 FPS only: a game at another rate gets no room, search or join, a launcher sees none joinable', () => {
  const env = env0();
  assert.equal(ONLINE_FPS, 30);
  assert.deepEqual(['cusa14836-1-00-30-base', 'cusa14836-1-00-30-dlc', 'cfb-western-1', '', undefined].map(onlineRate),
    [true, true, true, true, true]);
  assert.deepEqual(['cusa14836-1-00-60-base', 'cusa15036-1-01-240-dlc', 'cusa14836-1-00-0-base'].map(onlineRate),
    [false, false, false]);
  const at30 = host(env, { build: USA, compat: 'cusa14836-1-00-30-base', client: 'game' });
  assert.equal(greeted(env, { build: USA, compat: 'cusa14836-1-00-30-base', client: 'game' })
    .call('room.join', { room: at30.room.id }).code, 'ok');
  for (const rate of [60, 90, 120, 144, 165, 240]) {
    const fast = greeted(env, { build: USA, compat: `cusa14836-1-00-${rate}-base`, client: 'game' });
    assert.deepEqual([fast.call('room.create', ROOM).code, fast.call('room.search', { world: 1 }).code,
      fast.call('room.join', { room: at30.room.id }).code], ['frame_rate', 'frame_rate', 'frame_rate']);
  }
  const open = host(env, { build: USA, compat: 'cusa14836-1-00-30-base', client: 'game' });
  const launcher60 = greeted(env, { build: USA, compat: 'cusa14836-1-00-60-base' });
  const launcher30 = greeted(env, { build: USA, compat: 'cusa14836-1-00-30-base' });
  assert.deepEqual([launcher60.call('room.search', { world: 1 }).total, launcher30.call('room.search', { world: 1 }).total],
    [0, 1]);
  assert.ok(open.room.id);
});

// Catherine's Ranked search: attr 0x4c (tier) with operator 6 (>=) and 4 (<=), attr 0x4d (mode) with 1 (==).
test('ranked search: tier bounds 0x4c with operators 6 and 4, mode 0x4d with 1, zero values included', () => {
  const env = env0();
  const ranked = host(env, { name: 'Ranked', ...WESTERN }, { ints: [[0x4c, 0], [0x4d, 0]] });
  const casual = host(env, { name: 'Casual', ...WESTERN }, { ints: [[0x4c, 0xf0a00100], [0x4d, 1]] });
  const higher = host(env, { name: 'Higher', ...WESTERN }, { ints: [[0x4c, 2], [0x4d, 0]] });
  const seeker = greeted(env, WESTERN);
  const tier0 = [[0x4c, 6, 0], [0x4c, 4, 1], [0x4d, 1, 0]];
  const narrow = seeker.call('room.search', { world: 1, filters: tier0 });
  assert.deepEqual([narrow.total, narrow.rooms.map((r) => r.id)], [1, [ranked.room.id]]);
  const widened = seeker.call('room.search', { world: 1, filters: [[0x4c, 6, 0], [0x4c, 4, 2], [0x4d, 1, 0]] });
  assert.deepEqual([widened.total, widened.rooms.map((r) => r.id)], [2, [ranked.room.id, higher.room.id]]);
  assert.equal(seeker.call('room.join', { room: ranked.room.id }).code, 'ok');
  const other = greeted(env, WESTERN);
  const none = other.call('room.search', { world: 1, filters: tier0 });
  assert.deepEqual([none.total, none.filtered, none.full], [0, 2, 1]);
  assert.ok(casual && higher);
});

test('the relay never joins two compatibility keys, even inside one room', () => {
  const env = env0();
  const { a, b } = pair(env, WESTERN);
  const frame = encodeRelayFrame(roomToken(a.room.key), 0x20, 1, Uint8Array.of(1));
  a.relay(frame);
  assert.equal(b.binary.length, 1);
  const seat = env.host.sockets().find((c) => c.attachment().account === b.account);
  seat.setAttachment({ ...seat.attachment(), compat: 'cfb-other' });
  env.lobby.relays.forgetConnection(a.conn.attachment().cid);
  a.relay(frame);
  assert.equal(b.binary.length, 1);
});

// ---- DLC ----

test('dlc is carried per member and in listings, and never refuses a join', () => {
  const env = env0();
  const owner = host(env, { dlc: true, name: 'WithDlc' });
  assert.equal(owner.room.members[0].dlc, true);
  const guest = greeted(env, { dlc: false, name: 'NoDlc' });
  const joined = guest.call('room.join', { room: owner.room.id });
  assert.equal(joined.code, 'ok');
  assert.deepEqual(joined.room.members.map((m) => m.dlc), [true, false]);
  assert.equal(owner.events('room.member_joined')[0].member.dlc, false);
  assert.deepEqual(owner.call('room.members', { room: owner.room.id }).members,
    [{ id: 0x10, name: 'WithDlc', owner: true, dlc: true }, { id: 0x20, name: 'NoDlc', owner: false, dlc: false }]);
  assert.equal(greeted(env).call('room.join', { room: owner.room.id }).code, 'full');
  const other = host(env, { name: 'Plain' });
  const reader = greeted(env, { dlc: true });
  const list = reader.call('rooms.list');
  assert.deepEqual(list.rooms.map((r) => [r.host, r.dlc]), [['Plain', false], ['WithDlc', true]]);
  assert.equal(reader.call('room.search', { world: 1 }).rooms[0].dlc, false);
  assert.ok(other);
});

// ---- two seats ----

test('rooms have at most two seats: more is refused at creation, and a full room refuses a third player', () => {
  const env = env0();
  const c = greeted(env);
  for (const slots of [3, 4, 0, 9]) assert.equal(c.call('room.create', { ...ROOM, slots }).code, 'bad_request', String(slots));
  const { room } = pair(env);
  const third = greeted(env);
  assert.equal(third.call('room.join', { room }).code, 'full');
  assert.equal(third.call('room.search', { world: 1 }).total, 0);
  assert.equal(c.call('room.create', { ...ROOM, slots: 1 }).code, 'ok');
});

// ---- private rooms ----

const CODE = 'ABCD-EF23';

test('a private room with the players\' own code: never listed, entered with the code, by search or join', () => {
  const env = env0();
  const owner = host(env, { name: 'Owner' }, { private: true, code: 'abcd ef23' });
  assert.equal(owner.created.private_code, undefined);
  assert.deepEqual([owner.room.private, owner.room.code], [true, '']);
  const stranger = greeted(env);
  assert.equal(stranger.call('room.search', { world: 1 }).total, 0);
  assert.equal(stranger.call('rooms.list').rooms.length, 0);
  assert.deepEqual(stranger.call('room.external', { rooms: [owner.room.id] }).rooms, []);
  assert.equal(stranger.call('room.members', { room: owner.room.id }).code, 'not_found');
  assert.equal(stranger.call('room.join', { room: owner.room.id }).code, 'not_found');
  assert.equal(stranger.call('room.join', { code: 'ABCD-EF24' }).code, 'not_found');

  const found = stranger.call('room.search', { code: CODE.toLowerCase() });
  assert.deepEqual([found.total, found.rooms[0].id, found.rooms[0].code], [1, owner.room.id, '']);
  const joined = stranger.call('room.join', { room: owner.room.id });
  assert.equal(joined.code, 'ok');
  assert.equal(joined.room.code, '');
  assert.equal(stranger.call('room.leave', { room: owner.room.id }).code, 'ok');

  const typed = greeted(env);
  assert.equal(typed.call('room.join', { code: CODE }).code, 'ok');
  typed.call('room.leave', { room: owner.room.id });
  assert.equal(greeted(env).call('room.join_code', { code: CODE }).code, 'ok');
});

test('a private room without a code gets one from the lobby, returned to its creator only', () => {
  const env = env0();
  const owner = host(env, {}, { private: true });
  const code = owner.created.private_code;
  assert.match(code, /^[A-HJ-NP-Z2-9]{4}-[A-HJ-NP-Z2-9]{4}$/);
  const guest = greeted(env);
  const joined = guest.call('room.join_code', { code });
  assert.equal(joined.code, 'ok');
  assert.ok(!JSON.stringify(joined).includes(code) && !JSON.stringify(joined).includes(code.replace('-', '')));
  assert.ok(!JSON.stringify(owner.events('room.member_joined')).includes(code.replace('-', '')));
});

test('private codes never reach a listing, the dashboard, the friends list or the tables', () => {
  const env = env0();
  const owner = host(env, { name: 'Owner' }, { private: true, code: CODE });
  const friend = greeted(env, { name: 'Friend' });
  befriend(owner, friend);
  const row = friend.call('friends.list').friends[0];
  assert.deepEqual([row.online, row.room, row.code, row.joinable], [true, undefined, undefined, undefined]);
  host(env, { name: 'Public' });
  const texts = [
    JSON.stringify(friend.call('rooms.list')), JSON.stringify(friend.call('room.search', { world: 1 })),
    JSON.stringify(env.lobby.metricsSummary()), JSON.stringify(env.lobby.metricsHistory(30)),
    JSON.stringify(env.host.sql.all('SELECT * FROM rooms')), JSON.stringify(env.host.sql.all('SELECT * FROM metrics_daily_dimensions')),
  ];
  for (const text of texts) {
    for (const secret of [CODE, CODE.replace('-', ''), CODE.toLowerCase()]) assert.ok(!text.includes(secret), secret);
  }
  assert.equal(env.lobby.metricsSummary().live.private_rooms, 1);
  assert.equal(env.lobby.metricsSummary().live.public_rooms, 1);
});

test('a private code must be compatible, joinable and well formed', () => {
  const env = env0();
  const owner = host(env, { build: USA }, { private: true, code: CODE });
  const eu = greeted(env, { build: EU_101 });
  const search = eu.call('room.search', { code: CODE });
  assert.deepEqual([search.total, search.incompatible], [0, 1]);
  assert.equal(eu.call('room.join', { code: CODE }).code, 'incompatible');
  const usa = greeted(env, { build: USA });
  assert.equal(usa.call('room.join', { code: CODE }).code, 'ok');
  assert.equal(greeted(env, { build: USA }).call('room.search', { code: CODE }).total, 0);
  assert.equal(greeted(env, { build: USA }).call('room.join_code', { code: CODE }).code, 'full');
  const c = greeted(env);
  for (const code of ['ABCD-EF2', 'ABCD-EF20', 'ABCD-EFI2', 42, '']) {
    assert.equal(c.call('room.join_code', { code }).code, 'bad_request', String(code));
  }
  assert.equal(c.call('room.create', { ...ROOM, code: CODE }).code, 'bad_request');
  assert.equal(c.call('room.create', { ...ROOM, private: 'yes' }).code, 'bad_request');
  assert.equal(c.call('room.create', { ...ROOM, private: true, code: 'nope' }).code, 'bad_request');
  assert.ok(owner);
});

test('guessing private codes is bounded per connection, account and address, found or not', () => {
  const env = env0();
  host(env, {}, { private: true, code: CODE });
  const guesser = greeted(env);
  const codes = [];
  for (let i = 0; i < 20; i++) codes.push(guesser.call('room.search', { code: `ABCD-EF${'23456789'[i % 8]}${'2345'[i >> 3]}` }).code);
  const refused = codes.indexOf('limit');
  assert.ok(refused > 0 && refused <= PROTECTION.roomCodeAccount.burst, String(refused));
  assert.equal(guesser.call('room.join', { code: CODE }).code, 'limit');
  assert.equal(guesser.call('room.join_code', { code: CODE }).code, 'limit');
  const again = env.connect(guesser.ip);
  Object.assign(again, { account: guesser.account, secret: guesser.secret });
  again.hello({ online_protocol: 1 });
  let more = 0;
  while (again.call('room.join_code', { code: 'WXYZ-WXYZ' }).code === 'not_found') more++;
  assert.equal(more, PROTECTION.roomCodeAccount.burst - refused);
  assert.equal(again.call('room.join_code', { code: CODE }).code, 'limit');
  env.advance(60_000);
  assert.equal(again.call('room.join_code', { code: CODE }).code, 'ok');
  env.advance(SAMPLE_MS);
  assert.ok(env.host.sql.get(`SELECT count FROM metrics_daily_dimensions WHERE value = 'room_code_limited'`).count >= 1);
});

test('a code found by search is valid for a short while on that connection only', () => {
  const env = env0();
  const owner = host(env, {}, { private: true, code: CODE });
  const finder = greeted(env);
  assert.equal(finder.call('room.search', { code: CODE }).total, 1);
  const sibling = env.connect(finder.ip);
  Object.assign(sibling, { account: finder.account, secret: finder.secret });
  sibling.hello();
  assert.equal(sibling.call('room.join', { room: owner.room.id }).code, 'not_found');
  env.clock.now += LIMITS.codeGrantMs + 1;
  assert.equal(finder.call('room.join', { room: owner.room.id }).code, 'not_found');
  assert.equal(finder.call('room.join', { room: owner.room.id, code: CODE }).code, 'ok');
});

// ---- matches ----

function results(a, b, match, [ra, rb]) {
  return [a.call('match.result', { match, outcome: ra, rounds: 3 }), b.call('match.result', { match, outcome: rb })];
}

function started(env, mode = 'versus_ranked', fields = {}) {
  const { a, b, room } = pair(env, fields);
  const reply = a.call('match.start', { room, mode });
  assert.equal(reply.code, 'ok');
  assert.match(reply.match, /^[0-9a-f]{32}$/);
  return { a, b, room, match: reply.match };
}

test('either participant can signal gameplay start, and the same paired room counts once', () => {
  const env = env0();
  const lone = host(env);
  assert.equal(lone.call('match.start', { room: lone.room.id, mode: 'coop' }).code, 'not_ready');
  const { a, b, room } = pair(env);
  for (const mode of [undefined, 'versus', 'COOP', 7]) assert.equal(a.call('match.start', { room, mode }).code, 'bad_request');
  assert.equal(greeted(env).call('match.start', { room, mode: 'coop' }).code, 'not_found');
  const reply = b.call('match.start', { room, mode: 'coop' });
  assert.equal(reply.code, 'ok');
  assert.deepEqual(a.events('match.started').map((e) => [e.match, e.mode, e.room]), [[reply.match, 'coop', room]]);
  assert.equal(a.call('match.start', { room, mode: 'coop' }).match, reply.match);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM matches').n, 1);
  const secret = host(env, {}, { private: true, code: CODE });
  const guest = greeted(env);
  guest.call('room.join', { code: CODE });
  assert.equal(secret.call('match.start', { room: secret.room.id, mode: 'versus_ranked' }).code, 'bad_request');
  assert.equal(secret.call('match.start', { room: secret.room.id, mode: 'versus_private' }).code, 'ok');
});

test('a match completes only when both results agree, and ranked ratings move then', () => {
  const env = env0();
  const { a, b, match } = started(env);
  const first = a.call('match.result', { match, outcome: 'win', rounds: 3 });
  assert.deepEqual([first.code, first.state], ['ok', 'active']);
  assert.equal(a.call('ranking.me').rating, RATING.start);
  const second = b.call('match.result', { match, outcome: 'loss' });
  assert.deepEqual([second.code, second.state], ['ok', 'completed']);
  assert.deepEqual(a.events('match.ended').map((e) => e.state), ['completed']);
  assert.deepEqual(b.events('match.ended').map((e) => e.state), ['completed']);
  const winner = a.call('ranking.me');
  const loser = b.call('ranking.me');
  assert.deepEqual([winner.rating, winner.wins, winner.losses, winner.rank], [RATING.start + 16, 1, 0, 1]);
  assert.deepEqual([loser.rating, loser.losses, loser.rank], [RATING.start - 16, 1, 2]);
});

test('results are idempotent per member and never come from someone else', () => {
  const env = env0();
  const { a, b, match } = started(env);
  assert.equal(a.call('match.result', { match, outcome: 'win' }).state, 'active');
  assert.equal(a.call('match.result', { match, outcome: 'win' }).state, 'active');
  assert.equal(a.call('match.result', { match, outcome: 'loss' }).code, 'already_reported');
  const outsider = greeted(env);
  assert.equal(outsider.call('match.result', { match, outcome: 'loss' }).code, 'not_found');
  assert.equal(outsider.call('match.result', { match: 'ab'.repeat(16), outcome: 'loss' }).code, 'not_found');
  for (const bad of [{ match, outcome: 'won' }, { match: 'xyz', outcome: 'win' }, { match, outcome: 'loss', rounds: -1 },
    { match, outcome: 'loss', rounds: 100 }]) assert.equal(b.call('match.result', bad).code, 'bad_request');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM match_results').n, 1);
  assert.equal(b.call('match.result', { match, outcome: 'loss' }).state, 'completed');
  assert.equal(b.call('match.result', { match, outcome: 'loss' }).state, 'completed');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 2);
  assert.equal(a.call('ranking.me').wins, 1);
});

test('results that disagree make a dispute, and a dispute changes no rating', () => {
  const env = env0();
  const { a, b, match } = started(env);
  const [, last] = results(a, b, match, ['win', 'win']);
  assert.equal(last.state, 'disputed');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 0);
  const draw = started(env);
  assert.equal(results(draw.a, draw.b, draw.match, ['draw', 'draw'])[1].state, 'completed');
  assert.equal(draw.a.call('ranking.me').draws, 1);
  const mixed = started(env);
  assert.equal(results(mixed.a, mixed.b, mixed.match, ['draw', 'loss'])[1].state, 'disputed');
});

test('only completed ranked matches move the ranking; casual and co-op ones do not', () => {
  const env = env0();
  for (const mode of ['versus_casual', 'coop', 'versus_private']) {
    const { a, b, match } = started(env, mode);
    assert.equal(results(a, b, match, ['win', 'loss'])[1].state, 'completed');
  }
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 0);
  const ranked = started(env, 'versus_ranked');
  results(ranked.a, ranked.b, ranked.match, ['loss', 'win']);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 2);
});

test('leaving holds completion briefly, then abandons if a match stays unfinished', () => {
  const env = env0();
  const { a, b, room, match } = started(env);
  assert.equal(b.call('room.leave', { room }).code, 'ok');
  assert.equal(a.call('match.result', { match, outcome: 'win' }).state, 'active');
  assert.equal(env.lobby.metricsSummary().recent_matches[0].state, 'awaiting_result');
  env.advance(LIMITS.resultMs);
  assert.deepEqual(a.events('match.ended').map((e) => e.state), ['abandoned']);
  const kept = started(env);
  assert.equal(kept.b.call('match.result', { match: kept.match, outcome: 'loss' }).state, 'active');
  kept.b.call('room.leave', { room: kept.room });
  assert.equal(kept.a.call('match.result', { match: kept.match, outcome: 'win' }).state, 'completed');
  const quitter = started(env);
  assert.equal(quitter.a.call('match.result', { match: quitter.match, outcome: 'abandon' }).state, 'abandoned');
  assert.equal(env.host.sql.get(`SELECT state FROM matches WHERE id = ?`, quitter.match).state, 'abandoned');
});

test('a disconnect abandons the match only past the seat grace, and a resume keeps it', () => {
  const env = env0();
  const { a, b, room, match } = started(env);
  b.drop();
  env.advance(LIMITS.graceMs - 1000);
  const back = env.connect(b.ip);
  Object.assign(back, { account: b.account, secret: b.secret });
  back.hello({ relay: true, online_protocol: 1 });
  assert.equal(back.call('room.resume', { room, member: 0x20 }).code, 'ok');
  env.advance(LIMITS.graceMs);
  assert.equal(env.host.sql.get('SELECT state FROM matches WHERE id = ?', match).state, 'active');
  back.drop();
  env.advance(LIMITS.graceMs + 1);
  assert.equal(env.lobby.metricsSummary().live.active_matches, 0);
  env.advance(LIMITS.resultMs);
  assert.equal(env.host.sql.get('SELECT state FROM matches WHERE id = ?', match).state, 'abandoned');
  assert.deepEqual(a.events('match.ended').map((e) => e.state), ['abandoned']);
});

test('an unfinished match times out as abandoned', () => {
  const env = env0();
  const { a, match } = started(env, 'coop');
  a.call('match.result', { match, outcome: 'win' });
  for (let t = 0; t < LIMITS.matchMs; t += SAMPLE_MS) env.advance(SAMPLE_MS);
  env.advance(SAMPLE_MS);
  assert.equal(env.host.sql.get('SELECT state FROM matches WHERE id = ?', match).state, 'abandoned');
  assert.equal(env.lobby.metricsSummary().live.active_matches, 0);
});

test('the ranking lists names and records only, best first, bounded and rate limited', () => {
  const env = env0();
  for (let i = 0; i < 3; i++) {
    const { a, b, match } = started(env, 'versus_ranked', { name: `Rival${i}` });
    results(a, b, match, ['win', 'loss']);
  }
  const reader = greeted(env, { name: 'Reader' });
  const top = reader.call('ranking.top', { limit: 2 });
  assert.equal(top.players.length, 2);
  assert.deepEqual(Object.keys(top.players[0]).sort(), ['draws', 'losses', 'name', 'rank', 'rating', 'wins']);
  assert.equal(top.players[0].rank, 1);
  assert.ok(top.players[0].rating >= top.players[1].rating);
  assert.ok(!JSON.stringify(top).match(/\b\d{6,}\b/));
  assert.deepEqual(reader.call('ranking.me'), { re: reader.seq, code: 'ok', rating: RATING.start, wins: 0, losses: 0, draws: 0, rank: null });
  for (const limit of [0, 51, 'x']) assert.equal(reader.call('ranking.top', { limit }).code, 'bad_request');
  let limited = false;
  for (let i = 0; i < 20 && !limited; i++) limited = reader.call('ranking.top').code === 'limit';
  assert.ok(limited);
});

// ---- connection reports ----

test('net.report takes a fixed vocabulary, is rate limited and counted without any address', () => {
  const env = env0();
  const c = greeted(env);
  assert.equal(c.call('net.report', { kind: 'connect_failed', reason: 'nat' }).code, 'ok');
  assert.equal(c.call('net.report', { kind: 'disconnect', reason: 'peer_left' }).code, 'ok');
  assert.equal(c.call('net.report', { kind: 'desync', reason: 'state_mismatch' }).code, 'ok');
  for (const bad of [{ kind: 'crash', reason: 'nat' }, { kind: 'desync', reason: 'nat' }, { kind: 'disconnect' },
    { kind: 'connect_failed', reason: 'Timeout' }, { kind: 'toString', reason: 'nat' }, { kind: 'connect_failed', reason: '203.0.113.7' }]) {
    assert.equal(c.call('net.report', bad).code, 'bad_request', JSON.stringify(bad));
  }
  let codes = [];
  for (let i = 0; i < PROTECTION.netReportAccount.burst; i++) codes.push(c.call('net.report', { kind: 'disconnect', reason: 'timeout' }).code);
  assert.equal(codes.at(-1), 'limit');
  env.advance(SAMPLE_MS);
  const rows = env.host.sql.all(`SELECT value, count FROM metrics_daily_dimensions WHERE dimension = 'net' ORDER BY value`);
  assert.deepEqual(rows.map((r) => r.value), ['connect_failed.nat', 'desync.state_mismatch', 'disconnect.peer_left', 'disconnect.timeout']);
  assert.ok(!JSON.stringify(rows).includes(c.ip) && !JSON.stringify(rows).includes(c.account));
  codes = [];
  assert.equal(c.call('net.report', { kind: 'disconnect', reason: 'timeout' }).code, 'ok');
});

// ---- the launcher's room list ----

test('rooms.list carries the launcher stats, and each row its dlc and mode', () => {
  const env = env0();
  host(env, { name: 'Casual' }, { mode: 'versus_casual' });
  host(env, { name: 'Plain' });
  host(env, { name: 'Secret' }, { private: true, code: CODE });
  const { a, room } = pair(env, { name: 'Coop' });
  a.call('match.start', { room, mode: 'coop' });
  greeted(env, { presence: false });
  const reader = greeted(env);
  const list = reader.call('rooms.list');
  assert.deepEqual(list.stats, { players_online: 6, public_rooms: 3, active_matches: 1 });
  const rows = Object.fromEntries(list.rooms.map((r) => [r.host, r]));
  assert.deepEqual(Object.keys(rows).sort(), ['Casual', 'Coop', 'Plain']);
  assert.deepEqual([rows.Casual.mode, rows.Plain.mode, rows.Coop.mode], ['versus_casual', undefined, 'coop']);
  assert.deepEqual(Object.keys(rows.Casual).sort(), ['dlc', 'host', 'ints', 'joinable', 'minutes', 'mode', 'players', 'slots', 'version']);
  const again = reader.call('rooms.list', { rev: list.rev });
  assert.deepEqual([again.unchanged, again.stats.active_matches], [true, 1]);
  assert.equal(reader.call('room.create', { ...ROOM, mode: 'ranked' }).code, 'bad_request');
});

test('a friend row carries the friend\'s build, compatibility key and online protocol', () => {
  const env = env0();
  const a = greeted(env, { name: 'A', build: USA, ...WESTERN, dlc: true });
  const b = greeted(env, { name: 'B' });
  befriend(a, b);
  const [row] = b.call('friends.list').friends;
  assert.deepEqual([row.build, row.compat, row.online_protocol, row.dlc], [USA, 'cfb-western-1', 1, true]);
});

// ---- the dashboard's live numbers ----

test('the dashboard summary counts players, lobbies and matches from the real state', () => {
  const env = env0();
  const waiting = pair(env);
  const playing = started(env, 'coop');
  host(env, {}, { private: true, code: CODE });
  greeted(env, { presence: false });
  greeted(env);
  const finished = started(env, 'versus_casual');
  results(finished.a, finished.b, finished.match, ['win', 'loss']);
  const disputed = started(env, 'versus_ranked');
  results(disputed.a, disputed.b, disputed.match, ['win', 'win']);
  const summary = env.lobby.metricsSummary();
  assert.deepEqual([summary.live.online, summary.live.in_rooms, summary.live.in_matches, summary.live.waiting], [10, 9, 2, 7]);
  assert.deepEqual([summary.live.rooms, summary.live.public_rooms, summary.live.private_rooms, summary.live.active_matches], [5, 4, 1, 1]);
  assert.deepEqual([summary.players.registered, summary.players.active_today, summary.players.active_7d], [11, 11, 11]);
  const t = summary.today;
  assert.deepEqual([t.matches_started, t.matches_completed, t.matches_disputed, t.matches_abandoned, t.matches_coop, t.matches_versus,
    t.private_rooms_created], [3, 1, 1, 0, 1, 2, 1]);
  assert.deepEqual(summary.recent_matches.map((m) => Object.keys(m).sort().join()),
    Array(3).fill('decided,ended,invited,mode,rounds,started,state'));
  assert.deepEqual(summary.builds, ['CUSA14836-1.00', 'CUSA15036-1.00', 'CUSA15036-1.01']);
  const text = JSON.stringify(summary);
  for (const secret of [waiting.a.account, waiting.a.ip, playing.match, waiting.a.room.key, CODE.replace('-', '')]) {
    assert.ok(!text.includes(secret), secret);
  }
  env.advance(8 * 24 * 3600 * 1000);
  const later = env.lobby.metricsSummary().players;
  assert.ok(later.active_7d <= later.active_30d && later.active_30d === 11);
});

test('refused joins and relayed traffic are counted in memory, then written with the diagnostics', () => {
  const env = env0();
  const eu = host(env);
  const usa = greeted(env, { build: USA });
  assert.equal(usa.call('room.join', { room: eu.room.id }).code, 'incompatible');
  assert.equal(usa.call('room.join', { room: '999999' }).code, 'not_found');
  const guest = greeted(env);
  assert.equal(guest.call('room.join', { room: eu.room.id }).code, 'ok');
  eu.relay(encodeRelayFrame(roomToken(eu.room.key), 0x20, 1, new Uint8Array(100)));
  assert.equal(guest.call('room.leave', { room: eu.room.id }).code, 'ok');
  const rows = () => env.host.sql.all(`SELECT dimension, value, count FROM metrics_daily_dimensions
    WHERE dimension IN ('join_failed', 'relay', 'activity') ORDER BY dimension, value`);
  assert.deepEqual(rows(), []);
  env.advance(16 * 60 * 1000);
  assert.deepEqual(rows(), [
    { dimension: 'activity', value: 'room_leaves', count: 1 },
    { dimension: 'join_failed', value: 'incompatible', count: 1 },
    { dimension: 'join_failed', value: 'not_found', count: 1 },
    { dimension: 'relay', value: 'bytes', count: 100 },
    { dimension: 'relay', value: 'frames', count: 1 },
  ]);
});

test('NP sessions, party statistics and bug reports are not part of this lobby', () => {
  const env = env0();
  const c = host(env);
  for (const op of ['session.create', 'session.join', 'session.data', 'session.update', 'session.leave', 'party.report',
    'incident.file', 'incident.status', 'incident.dump']) {
    assert.equal(c.call(op, { room: c.room.id }).code, 'bad_request', op);
  }
  const tables = env.host.sql.all(`SELECT name FROM sqlite_master WHERE type = 'table'`).map((r) => r.name);
  assert.ok(!tables.some((t) => /incident|session/.test(t)), tables.join());
});

// ---- member data ----

test('room.set_member: each member changes its own data only, and the other member hears the whole member', () => {
  const env = env0();
  const { a, b, room } = pair(env, { dlc: true });
  const attr = (hex) => ({ room, member_bin: [[0x59, hex]] });
  assert.deepEqual(b.call('room.set_member', attr('ab'.repeat(16))), { re: b.seq, code: 'ok' });
  const [heard] = a.events('room.member_updated');
  assert.deepEqual([heard.room, heard.member.id, heard.member.account, heard.member.dlc, heard.member.bin],
    [room, 0x20, b.account, true, [[0x59, 'ab'.repeat(16)]]]);
  assert.ok('name' in heard.member && 'joined' in heard.member);
  assert.equal(b.events('room.member_updated').length, 0);
  assert.equal(a.call('room.set_member', attr('cd'.repeat(16))).code, 'ok');
  assert.deepEqual(b.events('room.member_updated').map((e) => e.member.id), [0x10]);
  assert.equal(a.events('room.member_updated').length, 0);

  const writes = env.host.sql.get('SELECT total_changes() AS n').n;
  assert.equal(a.call('room.set_member', attr('cd'.repeat(16))).code, 'ok');
  assert.equal(env.host.sql.get('SELECT total_changes() AS n').n, writes);
  assert.equal(b.events('room.member_updated').length, 0);

  assert.equal(a.call('room.set_member', { ...attr('00'), member: 0x20 }).code, 'forbidden');
  assert.equal(a.call('room.set_member', { ...attr('00'), member: 0x10 }).code, 'ok');
  assert.equal(greeted(env).call('room.set_member', attr('00')).code, 'not_found');
  assert.equal(a.call('room.set_member', attr('00'.repeat(0x101))).code, 'bad_request');
  assert.equal(a.call('room.set_member', attr('zz')).code, 'bad_request');
  assert.equal(a.call('room.set_member', { room, member_bin: Array.from({ length: 17 }, (_, i) => [i, '00']) }).code, 'bad_request');
  assert.deepEqual(new Map(env.host.sql.all('SELECT member, bin FROM members').map((m) => [m.member, JSON.parse(m.bin)])).get(0x20),
    [[0x59, 'ab'.repeat(16)]]);

  b.drop();
  const back = env.connect(b.ip);
  Object.assign(back, { account: b.account, secret: b.secret });
  back.hello({ relay: true, online_protocol: 1, dlc: true });
  const resumed = back.call('room.resume', { room, member: 0x20 });
  assert.deepEqual(resumed.room.members.map((m) => m.bin), [[[0x59, '00']], [[0x59, 'ab'.repeat(16)]]]);
});

// ---- results without a winner ----

test('a casual session completes from its verified rounds and keeps their count', () => {
  const env = env0();
  const { a, b, match } = started(env, 'versus_casual');
  assert.equal(a.call('match.result', { match, outcome: 'complete', rounds: 5 }).state, 'completed');
  assert.equal(b.call('match.result', { match, outcome: 'complete', rounds: 5 }).code, 'closed');
  const row = env.host.sql.get('SELECT state, rounds, invited FROM matches WHERE id = ?', match);
  assert.deepEqual([row.state, row.rounds, row.invited], ['completed', 5, 0]);
  const t = env.lobby.metricsSummary().today;
  assert.deepEqual([t.matches_started, t.matches_completed, t.rounds_completed], [1, 1, 5]);
  // A duplicate report does not add the rounds again.
  assert.equal(a.call('match.result', { match, outcome: 'complete', rounds: 5 }).state, 'completed');
  assert.equal(env.lobby.metricsSummary().today.rounds_completed, 5);
  const other = started(env, 'versus_casual');
  assert.equal(other.a.call('match.result', { match: other.match, outcome: 'complete', rounds: 2 }).state, 'completed');
  assert.deepEqual([env.lobby.metricsSummary().today.matches_completed,
    env.lobby.metricsSummary().today.rounds_completed], [2, 7]);
});

test('complete means the match ran to its end: it completes the match and rates nobody', () => {
  const env = env0();
  const both = started(env, 'versus_ranked');
  assert.equal(results(both.a, both.b, both.match, ['complete', 'complete'])[1].state, 'completed');
  const mixed = started(env, 'versus_ranked');
  assert.equal(results(mixed.a, mixed.b, mixed.match, ['win', 'complete'])[1].state, 'completed');
  const draw = started(env, 'coop');
  assert.equal(results(draw.a, draw.b, draw.match, ['complete', 'draw'])[1].state, 'completed');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 0);
  const t = env.lobby.metricsSummary().today;
  assert.deepEqual([t.matches_completed, t.matches_disputed, t.matches_versus, t.matches_coop], [3, 0, 2, 1]);
  const completed = started(env, 'versus_casual');
  assert.equal(results(completed.a, completed.b, completed.match, ['complete', 'abandon'])[0].state, 'completed');
  assert.equal(env.host.sql.get('SELECT state FROM matches WHERE id = ?', completed.match).state, 'completed');
  const ranked = started(env, 'versus_ranked');
  results(ranked.a, ranked.b, ranked.match, ['win', 'loss']);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM ratings').n, 2);
});

test('the two clients share a match and completed rounds survive abandonment', () => {
  const env = env0();
  const { a, b, match, room } = started(env, 'versus_casual');
  assert.equal(a.call('match.round', { match, rounds: 1 }).rounds, 1);
  assert.equal(b.call('match.round', { match, rounds: 1 }).rounds, 1);
  assert.equal(b.call('match.round', { match, rounds: 2 }).rounds, 2);
  assert.equal(a.call('match.round', { match, rounds: 1 }).rounds, 2);
  assert.equal(greeted(env).call('match.round', { match, rounds: 3 }).code, 'not_found');
  assert.equal(b.call('room.leave', { room }).code, 'ok');
  env.advance(LIMITS.resultMs);
  const summary = env.lobby.metricsSummary();
  assert.deepEqual([summary.today.matches_started, summary.today.matches_abandoned, summary.today.rounds_completed], [1, 1, 2]);
  assert.deepEqual([summary.recent_matches[0].state, summary.recent_matches[0].rounds], ['abandoned', 2]);
});

test('Ranked result from only the client survives room closure and a newer session', () => {
  const env = env0();
  const { a, b, match, room } = started(env, 'versus_ranked', { client: 'game' });
  assert.equal(b.call('match.round', { match, rounds: 2 }).rounds, 2);
  env.advance(50_000);
  for (const player of [b, a]) assert.equal(player.call('room.leave', { room }).code, 'ok');
  env.advance(3000);
  const { room: next } = b.call('room.create', { ...ROOM, mode: 'versus_casual' });
  assert.equal(a.call('room.join', { room: next.id }).code, 'ok');
  const other = a.call('match.start', { room: next.id, mode: 'versus_casual' });
  assert.notEqual(other.match, match);
  assert.equal(b.call('score.record', { board: 600, score: '4', match: other.match }).code, 'bad_request');
  const points = (board) => ({ board, score: '4', match });
  const outsider = greeted(env, { client: 'game' });
  assert.equal(outsider.call('score.record', points(600)).code, 'not_found');
  assert.equal(b.call('score.record', points(600)).state, 'completed');
  assert.equal(b.call('score.record', points(610)).state, 'completed');
  assert.equal(b.call('score.record', points(600)).state, 'completed');
  assert.equal(b.call('score.record', { ...points(610), score: '3' }).code, 'already_reported');
  assert.deepEqual(b.events('match.ended').map((e) => [e.match, e.state]), [[match, 'completed']]);
  assert.equal(b.call('ranking.me').wins, 0);
  assert.equal(b.call('match.result', { match, outcome: 'win' }).state, 'completed');
  assert.equal(a.call('match.result', { match, outcome: 'loss' }).state, 'completed');
  assert.equal(b.call('match.result', { match, outcome: 'win' }).state, 'completed');
  assert.equal(b.call('ranking.me').wins, 1);
  const summary = env.lobby.metricsSummary();
  assert.deepEqual([summary.today.matches_started, summary.today.matches_completed, summary.today.rounds_completed], [2, 1, 2]);
  const completed = summary.recent_matches.find((entry) => entry.state === 'completed');
  assert.equal(completed.ended - completed.started, 50_000);
  assert.deepEqual(env.lobby.metricsHistory(1).dimensions.match_verdict, [{ value: 'decisive', count: 1 }]);
});

test('native scores use the latest matching board total, with stable ranking, pagination, friends and account reads', () => {
  const env = env0();
  const { a, b, match, room } = started(env, 'versus_ranked', { client: 'game' });
  befriend(a, b);
  const latest = b.call('score.record', { board: 602, score: '900', match });
  assert.deepEqual([latest.code, latest.rank, latest.published], ['ok', 1, true]);
  assert.equal(a.call('score.record', { board: 610, score: '800', match }).rank, 1);
  for (const player of [b, a]) assert.equal(player.call('room.leave', { room }).code, 'ok');
  env.advance(4000);
  const { room: rematch } = b.call('room.create', { ...ROOM, mode: 'versus_ranked' });
  assert.equal(a.call('room.join', { room: rematch.id }).code, 'ok');
  const second = a.call('match.start', { room: rematch.id, mode: 'versus_ranked' }).match;
  assert.equal(b.call('score.record', { board: 602, score: '700', match: second }).published, true);
  assert.equal(b.call('score.record', { board: 610, score: '700', match: second }).published, true);
  assert.equal(b.call('score.record', { board: 610, score: '900', match }).published, false);
  const stranger = started(env, 'versus_ranked', { client: 'game' });
  assert.equal(stranger.b.call('score.record', { board: 610, score: '800', match: stranger.match }).rank, 1);
  assert.equal(stranger.a.call('score.record', { board: 610, score: '-9', match: stranger.match }).rank, 4);
  const read = (fields) => a.call('score.read', { board: 610, ...fields });
  const global = read({ from: 2, count: 2 });
  assert.equal(global.total, 4);
  assert.ok(global.last >= global.rows[0].recorded);
  assert.deepEqual(global.rows.map((r) => [r.score, r.rank, r.serial]), [['800', 1, 2], ['700', 3, 3]]);
  assert.deepEqual(read({ scope: 'friends', include_self: false }).rows.map((r) => r.account), [b.account]);
  assert.deepEqual(read({ scope: 'friends', include_self: true }).rows.map((r) => r.account), [a.account, b.account]);
  const personal = read({ scope: 'accounts', accounts: [a.account, '9999999999'] });
  assert.deepEqual([personal.total, personal.rows[0].account, personal.rows[0].name, personal.rows[0].rank],
    [4, a.account, a.conn.attachment().name, 1]);
  assert.deepEqual(read({ board: 602 }).rows.map((r) => r.score), ['700']);
  for (const board of [609, 300, 1000, 5000]) {
    const empty = read({ board });
    assert.deepEqual([empty.code, empty.total, empty.last, empty.rows], ['ok', 0, 0, []]);
  }
});
