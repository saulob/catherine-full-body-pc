// The lobby: accounts, friends, presence, rooms, the endpoint exchange and match results (README.md). Game traffic passes
// through it only as relay frames (relay.js). State lives in SQL tables and in each socket's attachment, so a hibernated
// Durable Object resumes as if it had never stopped; the same class runs in the local development server
// (local/server.js).
import { PROTECTION, RateLimiter } from './abuse.js';
import { ipGroup } from '../shared/limits.js';
import { CAPABILITIES, Relay } from './relay.js';
import { Metrics, NET_REASONS, countryCode, dayStart, platformBit, platformCategory, sampleBucket, versionCategory, SAMPLE_MS,
  metricsDay } from './metrics.js';
import { sha256Hex, toHex } from '../shared/sha256.js';

export const PROTOCOL = 1;
// This service's own version, shown on the dashboard and in the hello answer; the protocol alone decides compatibility.
export const BACKEND_VERSION = '1.0.0';
// The only game this lobby serves; another game's client is refused at hello.
export const GAME = 'CatherineFullBody';
export const BUILDS = new Set(['CUSA14836-1.00', 'CUSA15036-1.00', 'CUSA15036-1.01']);
const COMPAT = /^[a-z0-9-]{1,32}$/;

export const LIMITS = {
  frameBytes: 32 * 1024,
  nameChars: 16,
  gameChars: 32,
  binAttrBytes: 0x100,
  binAttrsPerArray: 16,
  intAttrsPerRoom: 32,
  filters: 16,
  searchMax: 20,
  lanCandidates: 4,
  presenceDataBytes: 0x80,
  presenceStatusBytes: 0xc0,
  chatChars: 120,
  friends: 200,
  pendingOut: 50,
  pendingIn: 50,
  requestDays: 14,
  registrationsPerIpPerDay: 20,
  socketsPerIp: 16,
  heldEvents: 32,
  graceMs: 30000,
  versionChars: 16,
  platformChars: 16,
  lobbyPlayers: 100,
  roomList: 50,
  invitesPending: 20,
  // El Chavo Kart's invitation lifetime; an accepted one holds the seat for as long again.
  inviteMs: 60 * 1000,
  gamePresenceMs: 15 * 1000,
  inviteMessageChars: 128,
  // A private code found by room.search lets that socket join the room for this long.
  codeGrantMs: 2 * 60 * 1000,
  codeGrants: 8,
  matchMs: 2 * 3600 * 1000,
  resultMs: 60 * 1000,
  matchRounds: 99,
  rankingTop: 50,
  recentMatches: 20,
  // Three missed keepalives (LobbyLink::Options::keepalive_ms) and a margin.
  lobbyStaleMs: 75000,
};

const BUCKETS = {
  any: { burst: 60, perSecond: 20 },
  room: { burst: 30, perSecond: 1 },
  chat: { burst: 5, perSecond: 1 },
  code: { burst: 6, perSecond: 1 / 10 },
};
// Each kind is shared by a socket (kept in its attachment, so hibernation does not refill it), an account (a reconnect
// does not refill it) and an address group (every account behind it).
const WRITE_BUDGETS = {
  state: { socket: 'wstate', account: 'stateWriteAccount', address: 'stateWriteAddress' },
  friend: { socket: 'wfriend', account: 'friendWriteAccount', address: 'friendWriteAddress' },
};
const UNKNOWN_OP = 'unknown op';
const ROOM_OPS = new Set(['room.create', 'room.join', 'room.join_code', 'room.leave', 'room.search', 'room.resume']);
const NO_SESSION_OPS = new Set(['hello']);
// Operations after which the live counts can have grown.
const GROWING_OPS = new Set(['hello', 'room.create', 'room.join', 'room.join_code', 'room.resume', 'match.start']);

export const FLAG_CLOSED = 0x40000000;
export const FLAG_FULL = 0x20000000;
export const FLAG_HIDDEN = 0x10000000;

const CODE_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
const DAY_MS = 24 * 3600 * 1000;
// Catherine's online matches have two players.
export const MEMBER_IDS = [0x10, 0x20];
const FIRST_ROOM_ID = 4096;
// What net::online_name produces: the public list shows no text a real launcher could not have sent.
const LOBBY_NAME = /^[A-Za-z0-9_-]{1,16}$/;
const LOBBY_PLAYER = /^[0-9a-f]{32}$/;
const LOBBY_REV = /^[0-9a-f]{16}$/;
const LOBBY_VERSION = /^[0-9A-Za-z][0-9A-Za-z.+-]{0,15}$/;
const LOBBY_RANK = { incoming: 0, pending: 1, friend: 2, none: 3 };
const HEX_ID = /^[0-9a-f]{32}$/;
const ROOM_CODE = /^[A-Z2-9]{6}$/;
const DEFAULT_NAME = 'Player';
const CLIENTS = new Set(['game', 'launcher']);
const INVITABLE_STATES = new Set(['main_menu', 'mode_select', 'online_menu', 'options', 'ranking', 'waiting', 'safe_menu']);
const GAME_STATES = new Set([...INVITABLE_STATES, 'unknown', 'loading', 'preparing', 'saving', 'results', 'story', 'babel',
  'colosseum', 'versus_ranked', 'versus_casual', 'versus_private']);
const INVITE_MODES = new Set(['versus_ranked', 'versus_casual', 'versus_private']);

export const MATCH_MODES = new Set(['versus_ranked', 'versus_casual', 'versus_private', 'coop']);
const OUTCOMES = new Set(['win', 'loss', 'draw', 'complete', 'abandon']);
const DECISIONS = new Set(['win', 'loss', 'draw']);
const SCORE_SCOPES = new Set(['global', 'friends', 'accounts']);
const POINT_TIERS = [0n, 200n, 500n, 1000n, 2000n, 4000n, 8000n, 15000n, 30000n, 50000n];
const OVERALL_BOARD = 610;
export const RATING = { start: 1000, k: 32 };

export class LobbyError extends Error {
  constructor(code, detail = '', body = {}) {
    super(detail || code);
    this.code = code;
    this.body = body;
  }
}

const fail = (code, detail, body) => {
  throw new LobbyError(code, detail, body);
};

const SCHEMA = [
  `CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS accounts (account TEXT PRIMARY KEY, secret_hash TEXT NOT NULL, code TEXT NOT NULL UNIQUE,
     name TEXT NOT NULL, created INTEGER NOT NULL, seen INTEGER NOT NULL, session INTEGER NOT NULL DEFAULT 0)`,
  `CREATE TABLE IF NOT EXISTS friends (account TEXT NOT NULL, friend TEXT NOT NULL, since INTEGER NOT NULL,
     PRIMARY KEY (account, friend))`,
  `CREATE TABLE IF NOT EXISTS friend_requests (sender TEXT NOT NULL, target TEXT NOT NULL, ms INTEGER NOT NULL,
     PRIMARY KEY (sender, target))`,
  `CREATE TABLE IF NOT EXISTS registrations (ip TEXT NOT NULL, ms INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS rooms (id INTEGER PRIMARY KEY, game TEXT NOT NULL, world INTEGER NOT NULL,
     slots INTEGER NOT NULL, flags INTEGER NOT NULL, owner INTEGER NOT NULL, code TEXT NOT NULL UNIQUE,
     key TEXT NOT NULL, ints TEXT NOT NULL, bin_int TEXT NOT NULL, bin_ext TEXT NOT NULL, created INTEGER NOT NULL,
     online_protocol INTEGER NOT NULL DEFAULT 0, peak_members INTEGER NOT NULL DEFAULT 0, relayed INTEGER NOT NULL DEFAULT 0,
     platforms INTEGER NOT NULL DEFAULT 0, build TEXT NOT NULL DEFAULT '', compat TEXT NOT NULL DEFAULT '',
     private INTEGER NOT NULL DEFAULT 0, code_hash TEXT NOT NULL DEFAULT '', creator TEXT NOT NULL DEFAULT '',
     mode TEXT NOT NULL DEFAULT '')`,
  `CREATE INDEX IF NOT EXISTS rooms_code_hash ON rooms (code_hash) WHERE private = 1`,
  `CREATE TABLE IF NOT EXISTS members (room INTEGER NOT NULL, member INTEGER NOT NULL, account TEXT NOT NULL,
     name TEXT NOT NULL, joined INTEGER NOT NULL, bin TEXT NOT NULL, conn TEXT, ip TEXT NOT NULL DEFAULT '',
     port INTEGER NOT NULL DEFAULT 0, lan TEXT NOT NULL DEFAULT '[]', grace_until INTEGER,
     held TEXT NOT NULL DEFAULT '[]', version TEXT NOT NULL DEFAULT '', platform TEXT NOT NULL DEFAULT '',
     public_ip TEXT NOT NULL DEFAULT '', dlc INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (room, member))`,
  `CREATE TABLE IF NOT EXISTS invitations (id TEXT PRIMARY KEY, room INTEGER NOT NULL, sender TEXT NOT NULL,
     target TEXT NOT NULL, ms INTEGER NOT NULL, state TEXT NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS matches (id TEXT PRIMARY KEY, room INTEGER NOT NULL, mode TEXT NOT NULL,
     ranked INTEGER NOT NULL, state TEXT NOT NULL, started INTEGER NOT NULL, ended INTEGER, a_account TEXT NOT NULL,
     b_account TEXT NOT NULL)`,
  `CREATE INDEX IF NOT EXISTS matches_state ON matches (state, started)`,
  `CREATE TABLE IF NOT EXISTS match_results (match TEXT NOT NULL, account TEXT NOT NULL, outcome TEXT NOT NULL,
     rounds INTEGER, ms INTEGER NOT NULL, PRIMARY KEY (match, account))`,
  `CREATE TABLE IF NOT EXISTS ratings (account TEXT PRIMARY KEY, rating INTEGER NOT NULL, wins INTEGER NOT NULL,
     losses INTEGER NOT NULL, draws INTEGER NOT NULL, updated INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS native_score_results (match TEXT NOT NULL, board INTEGER NOT NULL, account TEXT NOT NULL,
     score TEXT NOT NULL, outcome TEXT NOT NULL, PRIMARY KEY (match, board, account))`,
  `CREATE TABLE IF NOT EXISTS native_scores (board INTEGER NOT NULL, account TEXT NOT NULL, score TEXT NOT NULL,
     recorded INTEGER NOT NULL, match TEXT NOT NULL, started INTEGER NOT NULL, match_order INTEGER NOT NULL,
     PRIMARY KEY (board, account))`,
  `CREATE INDEX IF NOT EXISTS native_scores_order ON native_scores (board, CAST(score AS INTEGER) DESC, recorded, account)`,
];

// Applied once each, in order, after SCHEMA; meta 'schema' counts the ones done.
const MIGRATIONS = [
  ['ALTER TABLE invitations ADD COLUMN gen INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE invitations ADD COLUMN intent INTEGER NOT NULL DEFAULT 0'],
  ["ALTER TABLE invitations ADD COLUMN mode TEXT NOT NULL DEFAULT ''"],
  ['ALTER TABLE matches ADD COLUMN rounds INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE matches ADD COLUMN invited INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE matches ADD COLUMN end_after INTEGER'],
  ["ALTER TABLE rooms ADD COLUMN invitation TEXT NOT NULL DEFAULT ''"],
  ['ALTER TABLE rooms ADD COLUMN invited INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE matches ADD COLUMN native_complete INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE matches ADD COLUMN decided INTEGER NOT NULL DEFAULT 0'],
  ['ALTER TABLE matches ADD COLUMN play_ended INTEGER'],
  ["ALTER TABLE rooms ADD COLUMN match TEXT NOT NULL DEFAULT ''"],
  ['ALTER TABLE matches ADD COLUMN decision_day TEXT'],
  ['ALTER TABLE matches ADD COLUMN rated INTEGER NOT NULL DEFAULT 0'],
  ['CREATE INDEX matches_decision ON matches (decision_day, decided) WHERE decision_day IS NOT NULL'],
];

// ---- input validation ----
const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const isInt = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
const uint32 = (v) => (isInt(v, 0, 0xffffffff) ? v : fail('bad_request', 'uint32 expected'));

function signedScore(v) {
  if (typeof v !== 'string' || !/^(?:0|-?[1-9][0-9]{0,18})$/.test(v)) fail('bad_request', 'score');
  const n = BigInt(v);
  if (n < -(1n << 63n) || n >= 1n << 63n) fail('bad_request', 'score');
  return n;
}

function decimalId(v) {
  if (typeof v !== 'string' || !/^[1-9][0-9]{0,19}$/.test(v) || BigInt(v) > 0xffffffffffffffffn) {
    fail('bad_request', 'id expected');
  }
  return v;
}

export function cleanText(v, maxChars) {
  if (typeof v !== 'string') fail('bad_request', 'text expected');
  // eslint-disable-next-line no-control-regex
  return Array.from(v.replace(/[\u0000-\u001f\u007f-\u009f]/g, '').trim()).slice(0, maxChars).join('');
}

function hexBytes(v, maxBytes) {
  if (typeof v !== 'string' || v.length % 2 || v.length > maxBytes * 2 || !/^[0-9a-fA-F]*$/.test(v)) {
    fail('bad_request', 'hex expected');
  }
  return v.toLowerCase();
}

// [[id, hex], ...]: binary attributes, merged by id.
function binAttrs(v) {
  if (v === undefined) return [];
  if (!Array.isArray(v) || v.length > LIMITS.binAttrsPerArray) fail('bad_request', 'attributes expected');
  return v.map((e) => {
    if (!Array.isArray(e) || e.length !== 2 || !isInt(e[0], 0, 0xffff)) fail('bad_request', 'attribute expected');
    return [e[0], hexBytes(e[1], LIMITS.binAttrBytes)];
  });
}

function intAttrs(v) {
  if (v === undefined) return [];
  if (!Array.isArray(v) || v.length > LIMITS.intAttrsPerRoom) fail('bad_request', 'attributes expected');
  return v.map((e) => {
    if (!Array.isArray(e) || e.length !== 2 || !isInt(e[0], 0, 0xffff)) fail('bad_request', 'attribute expected');
    return [e[0], uint32(e[1])];
  });
}

function merge(old, changes, cap) {
  const byId = new Map(old);
  for (const [id, value] of changes) byId.set(id, value);
  if (byId.size > cap) fail('limit', 'too many attributes');
  return [...byId.entries()].sort((a, b) => a[0] - b[0]);
}

// The port version and platform a client reported, for players to read.
function clientOf(v) {
  return { version: v?.version ?? '', platform: v?.platform ?? '' };
}

// Online play is 30 FPS only: a game's key ends in its engine rate and DLC setting (compat_key in
// src/net/online_version.cpp). A key without them names no rate.
const KEY_RATE = /-(\d+)-(?:dlc|base)$/;
export const ONLINE_FPS = 30;
export function onlineRate(compat) {
  const rate = KEY_RATE.exec(compat ?? '');
  return !rate || Number(rate[1]) === ONLINE_FPS;
}

// Players meet only with the same online protocol (a client that sent none has 0) and the same compatibility key, which
// is the build unless the client names a key shared by builds that play together, and only at the online rate.
function compatible(att, room) {
  return (att.online_protocol ?? 0) === room.online_protocol && (att.compat ?? '') === room.compat &&
    onlineRate(att.compat) && onlineRate(room.compat);
}

function requireBuild(att) {
  if (!att.build) fail('bad_request', 'build');
  if (att.client === 'game' && !onlineRate(att.compat)) fail('frame_rate');
}

// What a room search of the game finds: public, not closed or hidden.
function publicRoom(room) {
  return !room.private && !(room.flags & (FLAG_CLOSED | FLAG_HIDDEN));
}

const IPV4 = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/;

export function ipv4Kind(ip) {
  const m = typeof ip === 'string' ? IPV4.exec(ip) : null;
  if (!m) return 'invalid';
  const o = m.slice(1).map(Number);
  if (o.some((x) => x > 255)) return 'invalid';
  if (o[0] === 127) return 'loopback';
  if (o[0] === 10 || (o[0] === 172 && o[1] >= 16 && o[1] < 32) || (o[0] === 192 && o[1] === 168)) return 'private';
  if (o[0] === 169 && o[1] === 254) return 'link';
  if (o[0] === 100 && o[1] >= 64 && o[1] < 128) return 'cgnat';
  if (o[0] === 0 || o[0] >= 224) return 'reserved';
  return 'public';
}

const isLocalAddress = (ip) => ip === '::1' || ipv4Kind(ip) === 'loopback';
const memberEndpoint = (att) => ({ ip: '', public_ip: '', port: 0, lan: [], ...att.udp });

export function formatFriendCode(code) {
  return `${code.slice(0, 4)}-${code.slice(4)}`;
}

// Friend codes and private room codes share one format: XXXX-XXXX from an alphabet without look-alike characters.
export function normalizeFriendCode(text) {
  if (typeof text !== 'string') fail('bad_request', 'code expected');
  const code = text.toUpperCase().replace(/[\s-]/g, '');
  if (code.length !== 8 || [...code].some((c) => !CODE_ALPHABET.includes(c))) fail('bad_request', 'malformed code');
  return code;
}

// A private room code, or null when the text is a public room code instead.
function privateCode(text) {
  if (typeof text !== 'string' || text.length > 32) fail('bad_request', 'code');
  const compact = text.toUpperCase().replace(/[\s-]/g, '');
  if (ROOM_CODE.test(compact) && compact.length === 6) return null;
  return normalizeFriendCode(text);
}

function takeToken(bucket, spec, now) {
  const [tokens, last] = bucket ?? [spec.burst, now];
  const refilled = Math.min(spec.burst, tokens + ((now - last) / 1000) * spec.perSecond);
  if (refilled < 1) return null;
  return [refilled - 1, now];
}

function expectedScore(rating, other) {
  return 1 / (1 + 10 ** ((other - rating) / 400));
}

export class Lobby {
  // host: { sql: { all(q, ...a), get(q, ...a), run(q, ...a), transaction(work) }, sockets(): Conn[], now(): ms, setAlarm(ms), log(text) }
  // Conn: { send(text), close(code, reason), attachment(), setAttachment(object), keepaliveAt(): ms }
  constructor(host, options = {}) {
    this.host = host;
    this.local = Boolean(options.local);
    for (const statement of SCHEMA) host.sql.run(statement);
    for (let done = Number(this.meta('schema') ?? 0); done < MIGRATIONS.length; done++) {
      for (const statement of MIGRATIONS[done]) host.sql.run(statement);
      this.setMeta('schema', done + 1);
    }
    if (!this.meta('salt')) this.setMeta('salt', this.randomHex(16));
    this.salt = this.meta('salt');
    this.metrics = new Metrics(host.sql, () => host.now());
    this.alarmAt = options.alarmAt ?? null;
    this.guards = {};
    for (const name of ['hello', 'roomCreateAccount', 'roomCreateAddress', 'roomJoinAccount', 'publicEndpoint', 'roomListAccount',
      'roomListAddress', 'roomCodeAccount', 'roomCodeAddress', 'matchStartAccount', 'matchResultAccount', 'matchRoundAccount',
      'rankingAccount',
      'netReportAccount', 'lobbyPublishAccount', 'lobbyListAccount', 'lobbyListAddress', 'lobbyRequestAccount',
      'stateWriteAccount', 'stateWriteAddress', 'friendWriteAccount', 'friendWriteAddress', 'inviteAccount', 'inviteAddress']) {
      this.guards[name] = new RateLimiter(PROTECTION[name]);
    }
    this.guards.rejects = new RateLimiter({ burst: 1, perSecond: 1000 / PROTECTION.rejectWindowMs });
    this.relays = new Relay(this);
    this.reconcileSeats();
  }

  // Seats whose socket is gone (the object or the server restarted) get the usual grace instead of staying occupied.
  reconcileSeats() {
    const live = new Set(this.host.sockets().map((c) => c.attachment()?.cid).filter(Boolean));
    const until = this.host.now() + LIMITS.graceMs;
    for (const m of this.host.sql.all('SELECT room, member, conn FROM members WHERE conn IS NOT NULL')) {
      if (!live.has(m.conn)) {
        this.host.sql.run('UPDATE members SET conn = NULL, grace_until = ? WHERE room = ? AND member = ?', until, m.room, m.member);
      }
    }
    this.scheduleAlarm();
  }

  // A fresh development server has no sockets: rooms of the previous process are only ghosts.
  clearRooms() {
    const rooms = this.host.sql.get('SELECT COUNT(*) AS n FROM rooms').n;
    this.host.sql.run('DELETE FROM members');
    this.host.sql.run('DELETE FROM rooms');
    this.host.sql.run('DELETE FROM invitations');
    this.host.sql.run(`UPDATE matches SET state = 'abandoned', ended = ? WHERE state = 'active'`, this.host.now());
    return rooms;
  }

  stats() {
    return {
      accounts: this.host.sql.get('SELECT COUNT(*) AS n FROM accounts').n,
      friendships: this.host.sql.get('SELECT COUNT(*) AS n FROM friends').n / 2,
      requests: this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests').n,
    };
  }

  registerAccount(account, hash, name, session = 0) {
    let code;
    do code = this.randomCode(8);
    while (this.host.sql.get('SELECT 1 AS x FROM accounts WHERE code = ?', code));
    const now = this.host.now();
    this.host.sql.run(`INSERT INTO accounts (account, secret_hash, code, name, created, seen, session)
      VALUES (?, ?, ?, ?, ?, ?, ?)`, account, hash, code, name, now, now, session ? now : 0);
    return this.accountRow(account);
  }

  // Development only (local/server.js --seed-friends): makes two identities friends, registering them if needed.
  seedFriends(a, b) {
    for (const id of [a, b]) {
      const hash = sha256Hex(id.secret);
      const row = this.accountRow(id.account);
      if (!row) this.registerAccount(id.account, hash, id.name);
      else if (row.secret_hash !== hash) fail('unauthorized', `account ${id.account} belongs to another secret`);
    }
    this.makeFriends(a.account, b.account);
  }

  // ---- connection lifecycle ----
  // Refuses a socket over the per-address limit; else returns its first attachment. `country` is the edge's, never the
  // client's.
  admit(ip, country = '') {
    const group = ipGroup(ip);
    if (!(this.local && isLocalAddress(ip))) {
      const open = this.host.sockets().filter((c) => ipGroup(c.attachment()?.ip) === group).length;
      if (open >= LIMITS.socketsPerIp) {
        this.diagnose('ws_upgrade_ip_cap');
        return null;
      }
    }
    this.diagnose('ws_upgrade_accepted');
    return { cid: this.randomHex(8), ip, opened: this.host.now(), country: countryCode(country) };
  }

  // Upgrades the Worker refused before they reached this object.
  edgeLimited(count) {
    if (count > 0) this.diagnose('ws_upgrade_limited', count);
  }

  message(conn, text) {
    const att = conn.attachment();
    if (!att || att.abusive) return;
    this.diagnose('ws_text_messages');
    if (!att.hello && !this.beforeHello(conn, att)) return;
    let seq = null;
    this.current = att;
    try {
      if (typeof text !== 'string') fail('bad_request', 'text frames only');
      if (text.length > LIMITS.frameBytes * 4) fail('too_large');
      let msg;
      try {
        msg = JSON.parse(text);
      } catch {
        fail('bad_request', 'invalid JSON');
      }
      if (!isObject(msg) || typeof msg.op !== 'string' || !isInt(msg.seq, 0, 0x7fffffff)) fail('bad_request', 'envelope');
      seq = msg.seq;
      if (text.length > LIMITS.frameBytes) fail('too_large');
      const now = this.host.now();
      // The development server on loopback takes the game's whole headless suite in one burst; its per-socket frame
      // budgets follow the loopback exemption of the per-address limits.
      if (!this.exempt(att)) {
        const any = takeToken(att.ra, BUCKETS.any, now);
        if (!any) this.slowDown();
        att.ra = any;
        if (ROOM_OPS.has(msg.op)) {
          const room = takeToken(att.rr, BUCKETS.room, now);
          if (!room) this.slowDown();
          att.rr = room;
        }
      }
      if (att.lobby) att.lobby.seen = now;
      if (!Object.hasOwn(HANDLERS, msg.op)) fail('bad_request', UNKNOWN_OP);
      if (!NO_SESSION_OPS.has(msg.op) && !att.hello) fail('no_session');
      this.index = null;
      const body = HANDLERS[msg.op].call(this, att, msg, conn) ?? {};
      conn.setAttachment(att);
      conn.send(JSON.stringify({ re: seq, code: 'ok', ...body }));
      this.runDeferred();
      if (GROWING_OPS.has(msg.op)) this.observe();
    } catch (error) {
      this.deferred = null;
      const abusive = error instanceof LobbyError && this.strike(att, error, seq);
      conn.setAttachment(att);
      if (!(error instanceof LobbyError)) {
        this.host.log(`lobby: internal error in request ${seq}: ${error?.stack ?? error}`);
        conn.send(JSON.stringify({ re: seq, code: 'internal' }));
      } else {
        conn.send(JSON.stringify({ re: seq, code: error.code, ...error.body }));
      }
      if (abusive) this.closeAbusive(conn, att);
    } finally {
      this.current = null;
      this.index = null;
    }
  }

  // One binary message: a relay frame, forwarded to the other member of the sender's own room (relay.js).
  binary(conn, bytes) {
    this.relay(conn, bytes);
  }

  relay(conn, bytes) {
    this.relays.frame(conn, bytes);
  }

  slowDown() {
    this.diagnose('ws_control_limited');
    fail('limit', 'slow down');
  }

  // A refused or malformed request costs its sender nothing, so a socket that keeps producing them loses its connection.
  // True when this one was the last it gets.
  strike(att, error, seq) {
    const counted = error.code === 'limit' || error.code === 'too_large' || seq === null || error.message === UNKNOWN_OP;
    if (!counted) return false;
    const left = takeToken(att.strikes, PROTECTION.refusedRequests, this.host.now());
    if (left) att.strikes = left;
    return !left;
  }

  // Counted in the attachment, so a socket that never signs in cannot outlast the limit through hibernation.
  beforeHello(conn, att) {
    att.early = (att.early ?? 0) + 1;
    if (att.early > PROTECTION.preHelloFrames) {
      this.closeAbusive(conn, att, 'ws_preauth_closed', 'sign in first');
      return false;
    }
    conn.setAttachment(att);
    return true;
  }

  // Nothing the socket sends afterwards is handled, even what the runtime still delivers.
  closeAbusive(conn, att, diagnostic = 'lobby_abuse_closed', reason = 'too many refused requests') {
    att.abusive = true;
    conn.setAttachment(att);
    this.diagnose(diagnostic);
    try {
      conn.close(1008, reason);
    } catch {
      // Already closing.
    }
  }

  // Work queued while handling a message runs after its answer went out (events follow the response).
  runDeferred() {
    while (this.deferred?.length) {
      const batch = this.deferred;
      this.deferred = null;
      for (const fn of batch) fn();
    }
  }

  // A socket closed: a seat is held for the grace period; presence ends with the account's last present socket.
  closed(conn) {
    const att = conn.attachment();
    if (att) this.relays.forgetConnection(att.cid);
    if (!att?.hello) return;
    this.index = null;
    if (att.room) {
      const member = this.memberRow(att.room, att.member);
      if (member && member.conn === att.cid) {
        const until = this.host.now() + LIMITS.graceMs;
        this.host.sql.run('UPDATE members SET conn = NULL, grace_until = ? WHERE room = ? AND member = ?', until, att.room,
          att.member);
        this.scheduleAlarm();
      }
    }
    if (att.presence && !this.presentSockets(att.account, att.cid).length) {
      this.notifyFriends(att.account, { ev: 'friend.offline', account: att.account });
    } else if (att.presence && att.client === 'game' && !this.gameSockets(att.account, att.cid).length) {
      this.notifyFriends(att.account, { ev: 'friend.status', account: att.account, in_game: false });
    }
    att.room = 0;
    att.hello = false;
    conn.setAttachment(att);
    this.runDeferred();
    this.index = null;
  }

  alarm() {
    this.index = null;
    this.alarmAt = null;
    const now = this.host.now();
    for (const m of this.host.sql.all('SELECT room, member FROM members WHERE grace_until IS NOT NULL AND grace_until <= ?', now)) {
      this.removeMember(m.room, m.member, 'disconnect');
    }
    this.expireMatches();
    this.sweepInvitations();
    this.runDeferred();
    this.index = null;
    this.track(() => this.metrics.flushDiagnostics());
    this.observe();
  }

  // The next seat grace or match timeout to end, and while anyone is connected the next usage sample.
  scheduleAlarm() {
    const grace = this.host.sql.get('SELECT MIN(grace_until) AS t FROM members WHERE grace_until IS NOT NULL')?.t ?? null;
    const started = this.host.sql.get(`SELECT MIN(started) AS t FROM matches WHERE state = 'active'`)?.t ?? null;
    const timeout = started === null ? null : started + LIMITS.matchMs;
    const leaving = this.host.sql.get(`SELECT MIN(end_after) AS t FROM matches WHERE state = 'active' AND end_after IS NOT NULL`)?.t ?? null;
    const sample = this.sockets().length || this.metrics.waiting() ? sampleBucket(this.host.now()) + SAMPLE_MS : null;
    const invited = this.host.sql.get('SELECT MIN(ms) AS t FROM invitations')?.t ?? null;
    const invite = invited === null ? null : invited + LIMITS.inviteMs;
    const due = [grace, timeout, leaving, sample, invite].filter((t) => t !== null);
    const at = due.length ? Math.min(...due) : null;
    if (at && at !== this.alarmAt) {
      this.alarmAt = at;
      this.host.setAlarm(at);
    }
  }

  // ---- metrics ----
  // What is online now, from the open sockets and the room tables: a player with several connections counts once.
  liveMetrics() {
    this.index = null;
    const players = new Map();
    for (const { att } of this.sockets()) if (att.presence && !players.has(att.account)) players.set(att.account, att);
    const tally = (pick) => {
      const counts = new Map();
      for (const att of players.values()) counts.set(pick(att), (counts.get(pick(att)) ?? 0) + 1);
      return counts;
    };
    const rooms = this.host.sql.all(`SELECT r.slots, r.flags, r.build, r.private, COUNT(m.member) AS members FROM rooms r
      LEFT JOIN members m ON m.room = r.id GROUP BY r.id`);
    const roomTally = (pick) => {
      const counts = new Map();
      for (const room of rooms) counts.set(pick(room), (counts.get(pick(room)) ?? 0) + 1);
      return counts;
    };
    const seated = new Set(this.host.sql.all('SELECT DISTINCT account FROM members WHERE conn IS NOT NULL').map((r) => r.account));
    const matches = this.liveMatches();
    const playing = new Set(matches.flatMap((m) => [m.a_account, m.b_account]));
    return {
      online: players.size,
      in_rooms: seated.size,
      in_matches: playing.size,
      waiting: [...seated].filter((a) => !playing.has(a)).length,
      rooms: rooms.length,
      public_rooms: rooms.filter((r) => !r.private).length,
      private_rooms: rooms.filter((r) => r.private).length,
      active_matches: matches.length,
      joinable_rooms: rooms.filter((r) => publicRoom(r) && r.members > 0 && r.members < r.slots).length,
      room_players: roomTally((r) => `${r.members}/${r.slots}`),
      room_build: roomTally((r) => (BUILDS.has(r.build) ? r.build : 'None')),
      platform: tally((att) => platformCategory(att.platform)),
      version: tally((att) => versionCategory(att.version)),
      country: tally((att) => countryCode(att.country)),
      protocol: tally((att) => String(att.online_protocol ?? 0)),
      build: tally((att) => (BUILDS.has(att.build) ? att.build : 'None')),
      compat: tally((att) => att.compat || 'None'),
      dlc: tally((att) => (att.dlc ? 'DLC' : 'No DLC')),
      relay_capable: [...players.values()].filter((att) => att.relay).length,
    };
  }

  // Metrics never fail a lobby operation.
  track(fn) {
    try {
      fn();
    } catch (error) {
      this.host.log(`lobby: metrics error: ${error?.stack ?? error}`);
    }
  }

  diagnose(name, amount = 1) {
    if (!this.metrics.diagnose(name, amount)) return;
    this.scheduleAlarm();
    this.index = null;
  }

  // Counted in memory and written with the diagnostics, so neither a refused join nor a relayed frame costs a write.
  tally(dimension, value, amount = 1) {
    if (!this.metrics.tally(dimension, value, amount)) return;
    this.scheduleAlarm();
    this.index = null;
  }

  joinFailed(code, body = {}) {
    this.tally('join_failed', code);
    fail(code, '', body);
  }

  // One rejection per reason and key per window: a reconnect loop must not write on every turn.
  countReject(reason, key) {
    if (this.guards.rejects.take(`${reason}|${key}`, this.host.now())) this.track(() => this.metrics.reject(reason));
  }

  markRelayed(roomId) {
    this.track(() => this.host.sql.run('UPDATE rooms SET relayed = 1 WHERE id = ? AND relayed = 0', roomId));
  }

  exempt(att) {
    return this.local && isLocalAddress(att.ip);
  }

  observe() {
    this.track(() => this.metrics.observe(this.liveMetrics()));
    this.scheduleAlarm();
  }

  // Unique players are accounts, never sessions: an account seen in the window, or connected now.
  playerCounts(live) {
    const now = this.host.now();
    const online = new Set(this.sockets().filter((s) => s.att.presence).map((s) => s.att.account));
    const since = (from) => {
      const seen = this.host.sql.get('SELECT COUNT(*) AS n FROM accounts WHERE seen >= ?', from).n;
      const older = [...online].filter((a) => (this.accountRow(a)?.seen ?? 0) < from).length;
      return seen + older;
    };
    return {
      registered: this.host.sql.get('SELECT COUNT(*) AS n FROM accounts').n,
      active_today: since(dayStart(now)),
      active_7d: since(now - 7 * DAY_MS),
      active_30d: since(now - 30 * DAY_MS),
      online: live.online,
    };
  }

  // What the launcher shows beside its room list, with the dashboard's definitions.
  publicStats() {
    const online = new Set(this.sockets().filter((s) => s.att.presence).map((s) => s.att.account));
    return {
      players_online: online.size,
      public_rooms: this.host.sql.get('SELECT COUNT(*) AS n FROM rooms WHERE private = 0').n,
      active_matches: this.liveMatches().length,
    };
  }

  metricsSummary() {
    this.expireMatches();
    const live = this.liveMetrics();
    const recent = this.host.sql.all(`SELECT mode, started, ended, rounds, invited, decided,
      CASE WHEN state = 'active' AND end_after IS NOT NULL THEN 'awaiting_result' ELSE state END AS state
      FROM matches ORDER BY started DESC, rowid DESC LIMIT ?`, LIMITS.recentMatches);
    return { ...this.metrics.summary(live), players: this.playerCounts(live), recent_matches: recent, backend: BACKEND_VERSION,
      proto: PROTOCOL, builds: [...BUILDS] };
  }

  metricsHistory(days) {
    const history = this.metrics.history(days);
    history.dimensions.match_verdict = this.host.sql.all(`SELECT
      CASE decided WHEN 1 THEN 'decisive' WHEN 2 THEN 'draw' ELSE 'disputed' END AS value, COUNT(*) AS count
      FROM matches WHERE decision_day BETWEEN ? AND ? GROUP BY decided ORDER BY count DESC, value`, history.first, history.last);
    return history;
  }

  // ---- helpers ----
  meta(key) {
    return this.host.sql.get('SELECT v FROM meta WHERE k = ?', key)?.v ?? null;
  }

  setMeta(key, value) {
    this.host.sql.run('INSERT INTO meta (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v', key, String(value));
  }

  randomHex(bytes) {
    return toHex(crypto.getRandomValues(new Uint8Array(bytes)));
  }

  // 256 is a multiple of the alphabet's 32 letters, so the modulo keeps every letter equally likely.
  randomCode(length) {
    const values = crypto.getRandomValues(new Uint8Array(length));
    return Array.from(values, (v) => CODE_ALPHABET[v % CODE_ALPHABET.length]).join('');
  }

  ipKey(ip) {
    return sha256Hex(`${this.meta('salt')}|${ipGroup(ip)}`).slice(0, 32);
  }

  codeHash(code) {
    return sha256Hex(`${this.salt}|room|${code}`);
  }

  // Greeted sockets; the one whose message is being handled carries its live attachment, not a stored copy.
  sockets() {
    if (!this.index) {
      this.index = [];
      for (const conn of this.host.sockets()) {
        const stored = conn.attachment();
        const att = stored && this.current && stored.cid === this.current.cid ? this.current : stored;
        if (att?.hello) this.index.push({ conn, att });
      }
    }
    return this.index;
  }

  socketByCid(cid) {
    return cid ? this.sockets().find((s) => s.att.cid === cid) ?? null : null;
  }

  presentSockets(account, exceptCid = null) {
    return this.sockets().filter((s) => s.att.account === account && s.att.presence && s.att.cid !== exceptCid);
  }

  // A running game, as opposed to the launcher (hello `client`).
  gameSockets(account, exceptCid = null) {
    return this.presentSockets(account, exceptCid).filter((s) => s.att.client === 'game');
  }

  send(conn, event) {
    try {
      conn.send(JSON.stringify(event));
    } catch {
      // A socket that is closing; its close handler runs next.
    }
  }

  later(fn) {
    (this.deferred ??= []).push(fn);
  }

  // ---- rooms ----
  roomRow(id) {
    return this.host.sql.get('SELECT * FROM rooms WHERE id = ?', id) ?? null;
  }

  memberRows(room) {
    return this.host.sql.all('SELECT * FROM members WHERE room = ? ORDER BY member', room);
  }

  memberRow(room, member) {
    return this.host.sql.get('SELECT * FROM members WHERE room = ? AND member = ?', room, member) ?? null;
  }

  roomFlags(room, count) {
    return (count >= room.slots ? room.flags | FLAG_FULL : room.flags & ~FLAG_FULL) >>> 0;
  }

  memberView(m) {
    return { id: m.member, account: m.account, name: m.name, joined: m.joined, bin: JSON.parse(m.bin), dlc: m.dlc === 1,
      ...clientOf(m) };
  }

  // A private room's join code is never stored; its public room code is never shown.
  fullRoom(room) {
    const members = this.memberRows(room.id);
    return {
      id: String(room.id), world: room.world, slots: room.slots, flags: this.roomFlags(room, members.length),
      owner: room.owner, code: room.private ? '' : room.code, key: room.key, private: room.private === 1,
      members: members.map((m) => this.memberView(m)), ints: JSON.parse(room.ints), bin_int: JSON.parse(room.bin_int),
      bin_ext: JSON.parse(room.bin_ext), online_protocol: room.online_protocol, build: room.build, compat: room.compat,
    };
  }

  briefRoom(room, members) {
    const owner = members.find((m) => m.member === room.owner) ?? members[0];
    return {
      id: String(room.id), world: room.world, slots: room.slots, count: members.length,
      flags: this.roomFlags(room, members.length), code: room.private ? '' : room.code, owner_account: owner?.account ?? '0',
      owner_name: owner?.name ?? '', ints: JSON.parse(room.ints), bin_ext: JSON.parse(room.bin_ext),
      online_protocol: room.online_protocol, build: room.build, compat: room.compat, dlc: owner?.dlc === 1, ...clientOf(owner),
    };
  }

  // Sends to every member of a room; members in their grace period get it later (at most heldEvents, else their seat
  // ends now).
  toRoom(roomId, event, exceptMember = 0, hold = true) {
    for (const m of this.memberRows(roomId)) {
      if (m.member === exceptMember) continue;
      if (m.conn) {
        const s = this.socketByCid(m.conn);
        if (s) this.send(s.conn, event);
      } else if (hold && m.grace_until !== null) {
        const held = JSON.parse(m.held);
        if (held.length >= LIMITS.heldEvents) {
          this.later(() => this.removeMember(roomId, m.member, 'disconnect'));
          continue;
        }
        held.push(event);
        this.host.sql.run('UPDATE members SET held = ? WHERE room = ? AND member = ?', JSON.stringify(held), roomId, m.member);
      }
    }
  }

  // The endpoint of `about` as `to` may use it. `ip` is the observed address, which alone decides who gets LAN candidates;
  // `public_ip` is unverified, so it is only ever something to dial.
  peerEvent(roomId, about, to) {
    const event = { ev: 'peer', room: String(roomId), member: about.member, account: about.account,
      ip: about.public_ip || about.ip, port: about.port };
    if (about.ip && about.ip === to.ip) event.lan = JSON.parse(about.lan);
    return event;
  }

  sendPeer(roomId, about, to) {
    if (!about.port || !to.conn) return;
    const s = this.socketByCid(to.conn);
    if (s) this.send(s.conn, this.peerEvent(roomId, about, to));
  }

  removeMember(roomId, memberId, why) {
    const room = this.roomRow(roomId);
    const member = room && this.memberRow(roomId, memberId);
    if (!member) return;
    this.host.sql.run('DELETE FROM members WHERE room = ? AND member = ?', roomId, memberId);
    if (room.invited || room.match) this.host.sql.run(`UPDATE rooms SET invited = 0, match = '' WHERE id = ?`, roomId);
    this.relays.forgetMember(roomId, memberId);
    this.leftMatch(roomId, member.account);
    const rest = this.memberRows(roomId);
    // Invitations die with their room and with their sender's seat; a matchmaking intent is re-pointed at the next
    // temporary room by its sender and survives a normal temporary leave.
    for (const row of this.host.sql.all('SELECT * FROM invitations WHERE room = ? AND (sender = ? OR ? = 0)', roomId,
      member.account, rest.length)) {
      if (row.intent === 1 && why === 'leave') continue;
      this.endInvitation(row, why === 'disconnect' ? 'room_closed' : 'host_left');
    }
    if (!rest.length) {
      this.track(() => this.metrics.roomClosed({ peak: room.peak_members, lifetimeMs: this.host.now() - room.created,
        relayed: room.relayed === 1, platforms: room.platforms }));
      this.host.sql.run('DELETE FROM rooms WHERE id = ?', roomId);
      this.relays.forgetRoom(roomId);
      return;
    }
    const id = String(roomId);
    if (room.owner === memberId) {
      const next = (rest.find((m) => m.conn) ?? rest[0]).member;
      this.host.sql.run('UPDATE rooms SET owner = ? WHERE id = ?', next, roomId);
      this.toRoom(roomId, { ev: 'room.owner', room: id, from: memberId, to: next });
    }
    this.toRoom(roomId, { ev: 'peer.gone', room: id, member: memberId });
    this.toRoom(roomId, { ev: 'room.member_left', room: id, member: memberId, why });
  }

  requireRoom(att, roomText) {
    const roomId = Number(decimalId(roomText));
    if (att.room !== roomId) fail('not_found', 'not in that room');
    const room = this.roomRow(roomId);
    if (!room) fail('not_found');
    return room;
  }

  // A room this client may read: its own, or a public one of its compatibility key that a search could find.
  visibleRoom(att, roomId) {
    const room = this.roomRow(roomId);
    if (!room || room.game !== att.game) return null;
    if (att.room === room.id) return room;
    if (!compatible(att, room)) return null;
    if (publicRoom(room)) return room;
    // The Search path: a friend's public room, found by id from the friend list.
    const friendIn = !room.private && !(room.flags & FLAG_CLOSED) && att.account
      && this.memberRows(room.id).some((m) => this.areFriends(att.account, m.account));
    return friendIn ? room : null;
  }

  requireOwner(att, room) {
    if (room.owner !== att.member) fail('not_owner');
  }

  insertMember(att, roomId, memberId, bin) {
    const udp = memberEndpoint(att);
    this.host.sql.run(`INSERT INTO members (room, member, account, name, joined, bin, conn, ip, public_ip, port, lan, version,
      platform, dlc) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, roomId, memberId, att.account, att.name, this.host.now(),
    JSON.stringify(bin), att.cid, udp.ip, udp.public_ip, udp.port, JSON.stringify(udp.lan), att.version ?? '', att.platform ?? '',
    att.dlc ? 1 : 0);
    att.room = roomId;
    att.member = memberId;
  }

  exchangeEndpoints(roomId, joinerId) {
    const rows = this.memberRows(roomId);
    const joiner = rows.find((m) => m.member === joinerId);
    // A seat can be taken before its first report, and its socket always knows the observed address the LAN rule needs.
    const receiver = { ...joiner, ip: this.socketByCid(joiner.conn)?.att.ip ?? joiner.ip };
    for (const other of rows) {
      if (other.member === joinerId) continue;
      this.sendPeer(roomId, other, receiver);
      this.sendPeer(roomId, joiner, other);
    }
  }

  // ---- private rooms ----
  // Every attempt with a private code spends this budget, found or not: it is what bounds guessing.
  limitCodeAttempt(att) {
    const now = this.host.now();
    const socket = takeToken(att.rcode, BUCKETS.code, now);
    if (this.exempt(att)) return;
    const address = ipGroup(att.ip);
    const { roomCodeAccount, roomCodeAddress } = this.guards;
    if (!socket || !roomCodeAccount.allows(att.account, now) || !roomCodeAddress.allows(address, now)) {
      this.diagnose('room_code_limited');
      fail('limit', 'too many room codes');
    }
    att.rcode = socket;
    roomCodeAccount.take(att.account, now);
    roomCodeAddress.take(address, now);
  }

  privateRooms(att, code) {
    return this.host.sql.all('SELECT * FROM rooms WHERE private = 1 AND code_hash = ? AND game = ? ORDER BY id DESC',
      this.codeHash(code), att.game);
  }

  grantCode(att, roomId) {
    const now = this.host.now();
    const grants = Object.entries(att.codes ?? {}).filter(([, until]) => until > now).slice(-(LIMITS.codeGrants - 1));
    att.codes = Object.fromEntries([...grants, [String(roomId), now + LIMITS.codeGrantMs]]);
  }

  hasCodeGrant(att, roomId) {
    return (att.codes?.[String(roomId)] ?? 0) > this.host.now();
  }

  reservedSeats(roomId, account = null) {
    const room = this.roomRow(roomId);
    if (!room) return 0;
    const owner = this.memberRow(room.id, room.owner)?.account;
    const rows = this.host.sql.all('SELECT * FROM invitations WHERE (room = ? OR id = ?) AND ms > ?', room.id,
      room.invitation, this.host.now() - LIMITS.inviteMs);
    return new Set(rows.map((row) => this.inviteCounterpart(row, owner)).filter((other) => other && other !== account)).size;
  }

  // Open for `viewer`: compatible, not closed, no active match, a seat free after other players' reservations.
  openFor(viewer, room) {
    return Boolean(viewer.build) && viewer.game === room.game && compatible(viewer, room) && !(room.flags & FLAG_CLOSED)
      && !this.activeMatch(room.id)
      && this.memberRows(room.id).length + this.reservedSeats(room.id, viewer.account) < room.slots;
  }

  invitedTo(account, roomId, states = ['pending', 'accepted']) {
    return this.host.sql.get(`SELECT * FROM invitations WHERE room = ? AND target = ? AND ms > ? AND state IN (${
      states.map(() => '?').join(', ')})`, roomId, account, this.host.now() - LIMITS.inviteMs, ...states) ?? null;
  }

  // A private room is entered with its code (now, or found by room.search on this socket) or by an accepted invitation;
  // anything else reads as a room that does not exist.
  mayEnter(att, room) {
    return !room.private || this.hasCodeGrant(att, room.id) || Boolean(this.invitedTo(att.account, room.id, ['accepted']));
  }

  // The room a join names: by id, by public room code, or by private code (newest compatible joinable one first).
  joinTarget(att, msg) {
    if (msg.code !== undefined) {
      const code = privateCode(msg.code);
      if (code === null) {
        const room = this.host.sql.get('SELECT * FROM rooms WHERE code = ? AND private = 0', msg.code.toUpperCase().trim()) ?? null;
        return room;
      }
      this.limitCodeAttempt(att);
      const roomId = msg.room === undefined ? null : Number(decimalId(msg.room));
      const found = this.privateRooms(att, code).filter((r) => roomId === null || r.id === roomId);
      const room = found.find((r) => compatible(att, r) && this.memberRows(r.id).length < r.slots && !(r.flags & FLAG_CLOSED))
        ?? found[0] ?? null;
      if (room) this.grantCode(att, room.id);
      return room;
    }
    return this.roomRow(Number(decimalId(msg.room)));
  }

  joinRoom(att, msg) {
    if (att.room) fail('in_room');
    requireBuild(att);
    this.sweepInvitations();
    const room = this.joinTarget(att, msg);
    if (!room || room.game !== att.game || !this.mayEnter(att, room)) this.joinFailed('not_found');
    if (msg.invitation !== undefined && !this.inviteRoom(this.matchmakingInvite(att, msg.invitation), att, room)) {
      this.joinFailed('not_found');
    }
    if (!compatible(att, room)) {
      this.countReject(room.compat === att.compat ? 'online_protocol' : 'compat', att.account);
      const owner = this.memberRow(room.id, room.owner);
      this.joinFailed('incompatible', { online_protocol: room.online_protocol, build: room.build, compat: room.compat,
        ...clientOf(owner) });
    }
    const members = this.memberRows(room.id);
    if (members.length >= room.slots) this.joinFailed('full');
    if (room.flags & FLAG_CLOSED) this.joinFailed('closed');
    // A seat reserved by an invitation is only its recipient's.
    if (members.length + this.reservedSeats(room.id, att.account) >= room.slots) this.joinFailed('full');
    // The game finds its own player among the members by online id: two members must never share one.
    if (members.some((m) => m.name.toLowerCase() === att.name.toLowerCase() || m.account === att.account)) {
      this.joinFailed('name_taken');
    }
    const taken = new Set(members.map((m) => m.member));
    const memberId = MEMBER_IDS.slice(0, room.slots).find((id) => !taken.has(id));
    if (!memberId) this.joinFailed('full');
    const memberBin = binAttrs(msg.member_bin);
    this.limitRoomJoin(att);
    this.insertMember(att, room.id, memberId, memberBin);
    const paired = members.length === 1 && this.consumeInvitations(room, att.account, members[0].account);
    this.host.sql.run('UPDATE rooms SET peak_members = MAX(peak_members, ?) WHERE id = ? AND peak_members > 0', members.length + 1,
      room.id);
    this.host.sql.run('UPDATE rooms SET platforms = platforms | ? WHERE id = ? AND platforms > 0', platformBit(att.platform), room.id);
    const joined = this.memberView(this.memberRow(room.id, memberId));
    this.toRoom(room.id, { ev: 'room.member_joined', room: String(room.id), member: joined }, memberId);
    const roomId = room.id;
    this.later(() => this.exchangeEndpoints(roomId, memberId));
    this.track(() => this.metrics.count('room_joins'));
    return { room: this.fullRoom(this.roomRow(room.id)), me: memberId,
      ...(paired && { invitation: paired.id, gen: paired.gen }) };
  }

  // ---- matches ----
  activeMatch(roomId) {
    return this.host.sql.get(`SELECT * FROM matches WHERE room = ? AND state = 'active' AND end_after IS NULL`, roomId) ?? null;
  }

  liveMatches() {
    return this.host.sql.all(`SELECT x.a_account, x.b_account FROM matches x WHERE x.state = 'active'
      AND x.end_after IS NULL AND 2 = (SELECT COUNT(*) FROM members m WHERE m.room = x.room AND m.conn IS NOT NULL
      AND m.account IN (x.a_account, x.b_account))`);
  }

  participantMatch(att, id) {
    if (typeof id !== 'string' || !HEX_ID.test(id)) fail('bad_request', 'match');
    const match = this.host.sql.get('SELECT rowid AS match_order, * FROM matches WHERE id = ?', id);
    if (!match || (match.a_account !== att.account && match.b_account !== att.account)) fail('not_found');
    return match;
  }

  results(matchId) {
    return this.host.sql.all('SELECT account, outcome, rounds FROM match_results WHERE match = ?', matchId);
  }

  endMatch(match, state, results = []) {
    const now = this.host.now();
    const updated = this.host.sql.get(`UPDATE matches SET state = ?, ended = COALESCE(play_ended, ?)
      WHERE id = ? AND state = 'active' RETURNING rounds`, state, now, match.id);
    if (!updated) return;
    if (state === 'completed' && results.length === 2) this.decideMatch(match, results);
    this.track(() => this.metrics.matchEnded(state));
    const event = { ev: 'match.ended', match: match.id, room: String(match.room), state, rounds: updated.rounds };
    this.later(() => {
      for (const account of [match.a_account, match.b_account]) this.notifyAccount(account, event);
    });
  }

  decideMatch(match, results) {
    const scores = this.host.sql.all(`SELECT DISTINCT account, outcome FROM native_score_results
      WHERE match = ? AND outcome != ''`, match.id);
    const claims = new Map([...results.filter((row) => DECISIONS.has(row.outcome)), ...scores].map((row) => [row.account, row]));
    if (!scores.length && claims.size < 2) return;
    const opposite = (account) => account === match.a_account ? match.b_account : match.a_account;
    const choices = new Set([...claims.values()].map(({ account, outcome }) =>
      outcome === 'win' ? account : outcome === 'loss' ? opposite(account) : 'draw'));
    const decided = choices.size > 1 ? 3 : choices.has('draw') ? 2 : 1;
    this.host.sql.run(`UPDATE matches SET decided = ?, decision_day = COALESCE(decision_day, ?)
      WHERE id = ? AND decided <> ?`, decided, metricsDay(this.host.now()), match.id, decided);
    if (decided === 3 || !match.ranked || claims.size !== 2) return;
    const rated = this.host.sql.get('UPDATE matches SET rated = 1 WHERE id = ? AND rated = 0 RETURNING id', match.id);
    if (rated) this.rate(match, [...claims.values()]);
  }

  recordRounds(match, rounds) {
    if (rounds <= match.rounds) return;
    this.host.sql.run('UPDATE matches SET rounds = ? WHERE id = ?', rounds, match.id);
    this.track(() => this.metrics.roundsCompleted(rounds - match.rounds));
  }

  settle(match) {
    const results = this.results(match.id);
    const pair = results.map((r) => r.outcome).sort().join('/');
    const agrees = pair === 'loss/win' || pair === 'draw/draw';
    if (match.state === 'completed') {
      this.decideMatch(match, results);
      return;
    }
    if (results.some((r) => r.outcome === 'abandon')) return this.endMatch(match, 'abandoned');
    if (results.some((r) => r.outcome === 'complete')) return this.endMatch(match, 'completed');
    if (results.length < 2) return;
    if (agrees) return this.endMatch(match, 'completed', results);
    return this.endMatch(match, 'disputed');
  }

  rate(match, results) {
    const now = this.host.now();
    const row = (account) => this.host.sql.get('SELECT * FROM ratings WHERE account = ?', account)
      ?? { account, rating: RATING.start, wins: 0, losses: 0, draws: 0 };
    const [a, b] = [row(match.a_account), row(match.b_account)];
    const outcomeOf = (account) => results.find((r) => r.account === account).outcome;
    const score = { win: 1, loss: 0, draw: 0.5 }[outcomeOf(a.account)];
    const ea = expectedScore(a.rating, b.rating);
    const next = [[a, score, ea], [b, 1 - score, 1 - ea]];
    for (const [r, s, e] of next) {
      const rating = Math.max(0, Math.round(r.rating + RATING.k * (s - e)));
      this.host.sql.run(`INSERT INTO ratings (account, rating, wins, losses, draws, updated) VALUES (?, ?, ?, ?, ?, ?)
        ON CONFLICT(account) DO UPDATE SET rating = excluded.rating, wins = excluded.wins, losses = excluded.losses,
        draws = excluded.draws, updated = excluded.updated`, r.account, rating, r.wins + (s === 1 ? 1 : 0),
      r.losses + (s === 0 ? 1 : 0), r.draws + (s === 0.5 ? 1 : 0), now);
    }
  }

  leftMatch(roomId, account) {
    const match = this.activeMatch(roomId);
    if (!match || (match.a_account !== account && match.b_account !== account)) return;
    const now = this.host.now();
    this.host.sql.run(`UPDATE matches SET play_ended = ?, end_after = ? WHERE id = ?`, now, now + LIMITS.resultMs, match.id);
    this.scheduleAlarm();
  }

  expireMatches() {
    const now = this.host.now();
    const old = this.host.sql.all(`SELECT * FROM matches WHERE state = 'active' AND started <= ?`, now - LIMITS.matchMs);
    for (const match of old) this.endMatch(match, 'abandoned');
    const left = this.host.sql.all(`SELECT * FROM matches WHERE state = 'active' AND end_after IS NOT NULL AND end_after <= ?`,
      now);
    for (const match of left) this.endMatch(match, 'abandoned');
  }

  rankOf(rating) {
    return this.host.sql.get('SELECT COUNT(*) AS n FROM ratings WHERE rating > ?', rating).n + 1;
  }

  limitAccount(att, guard, diagnostic, what) {
    if (this.exempt(att) || this.guards[guard].take(att.account, this.host.now())) return;
    if (diagnostic) this.diagnose(diagnostic);
    fail('limit', what);
  }

  // ---- invitations ----
  inviteCounterpart(row, account) {
    if (row.sender === account) return row.target;
    return row.target === account ? row.sender : null;
  }

  matchmakingInvite(att, id) {
    if (typeof id !== 'string' || !HEX_ID.test(id)) fail('bad_request', 'invitation');
    const row = this.host.sql.get(`SELECT * FROM invitations WHERE id = ? AND intent = 1 AND ms > ?
      AND (sender = ? OR (target = ? AND state = 'accepted'))`, id, this.host.now() - LIMITS.inviteMs, att.account, att.account);
    if (!row || !this.areFriends(row.sender, row.target)) fail('not_found');
    return row;
  }

  inviteRoom(row, viewer, room) {
    const owner = this.memberRow(room.id, room.owner);
    if (owner?.account !== this.inviteCounterpart(row, viewer.account) || room.mode !== row.mode) return false;
    const peer = this.socketByCid(owner.conn);
    return peer?.att.client === 'game' && !this.inviteAvailability(peer.att, viewer);
  }

  consumeInvitations(room, a, b) {
    const rows = this.host.sql.all(`SELECT * FROM invitations WHERE ((sender = ? AND target = ?) OR (sender = ? AND target = ?))
      AND state IN ('pending', 'accepted') AND ((intent = 1 AND mode = ?) OR (intent = 0 AND room = ?))
      ORDER BY (state = 'accepted') DESC, gen DESC`,
    a, b, b, a, room.mode, room.id);
    if (!rows.length || !this.areFriends(a, b)) return null;
    this.host.sql.run('UPDATE rooms SET invited = 1 WHERE id = ?', room.id);
    for (const row of rows) {
      this.host.sql.run('DELETE FROM invitations WHERE id = ?', row.id);
      const event = { ev: 'invite.used', invitation: row.id, gen: row.gen, room: String(room.id), mode: room.mode };
      this.later(() => {
        this.notifyAccount(a, { ...event, account: b });
        this.notifyAccount(b, { ...event, account: a });
      });
      this.tally('activity', 'invites_used');
    }
    return rows[0];
  }

  // An invitation as its target sees it: who sent it, to which build, whether that room can still take a player.
  invitationView(row, viewer) {
    const room = this.roomRow(row.room);
    const sender = this.accountRow(row.sender);
    const game = this.gameSockets(row.sender).find((s) => s.att.game === viewer.game && compatible(s.att, viewer));
    const count = room ? this.memberRows(room.id).length : 0;
    return { invitation: row.id, gen: row.gen, state: row.state, room: String(row.room), account: row.sender,
      name: sender?.name ?? '', mode: row.mode ?? '', ...this.shownAs(row.sender, sender?.name ?? ''),
      build: room?.build ?? game?.att.build ?? '', players: count, slots: room?.slots ?? 0, expires: row.ms + LIMITS.inviteMs,
      joinable: Boolean(room && viewer.build && compatible(viewer, room) && count < room.slots && !(room.flags & FLAG_CLOSED)
        && this.memberRow(room.id, room.owner)?.account === row.sender) };
  }

  // Ends one invitation and frees its seat. `reason`: declined, cancelled, replaced, host_left, room_closed, expired.
  // Each side hears only what it did not do itself; every event carries the invitation's `gen`.
  endInvitation(row, reason) {
    this.host.sql.run('DELETE FROM invitations WHERE id = ?', row.id);
    if (row.state !== 'pending' && row.state !== 'accepted') return;
    const base = { invitation: row.id, gen: row.gen };
    this.later(() => {
      if (reason === 'expired') {
        this.notifyAccount(row.target, { ev: 'invite.expired', ...base });
        this.notifyAccount(row.sender, { ev: 'invite.expired', ...base, room: String(row.room), account: row.target });
      } else if (reason === 'declined') {
        const target = this.accountRow(row.target);
        this.notifyAccount(row.sender, { ev: 'invite.answered', ...base, room: String(row.room), account: row.target,
          name: target?.name ?? '', accept: false });
      } else {
        this.notifyAccount(row.target, { ev: 'invite.cancelled', ...base, reason });
      }
    });
    this.tally('activity', reason === 'declined' || reason === 'expired' ? `invites_${reason}` : 'invites_cancelled');
  }

  sweepInvitations() {
    for (const row of this.host.sql.all('SELECT * FROM invitations WHERE ms <= ?', this.host.now() - LIMITS.inviteMs)) {
      this.endInvitation(row, 'expired');
    }
  }

  // Server-wide, increasing: a client drops any invite event older than the newest `gen` it holds for that counterpart.
  nextInviteGen() {
    const gen = Number(this.meta('invite_gen') ?? 0) + 1;
    this.setMeta('invite_gen', gen);
    return gen;
  }

  limitInvite(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { inviteAccount, inviteAddress } = this.guards;
    if (!inviteAccount.allows(att.account, now) || !inviteAddress.allows(address, now)) {
      this.diagnose('invite_limited');
      fail('limit', 'inviting too fast');
    }
    inviteAccount.take(att.account, now);
    inviteAddress.take(address, now);
  }

  gameActivity(att) {
    return att.activity && att.activity_until > this.host.now() ? att.activity : 'unknown';
  }

  inviteAvailability(att, viewer) {
    if (!viewer.build || att.game !== viewer.game || !compatible(att, viewer)) return 'version_mismatch';
    const activity = this.gameActivity(att);
    if (activity === 'unknown') return 'stale';
    if (!INVITABLE_STATES.has(activity)) return 'busy';
    if (att.room && (this.memberRows(att.room).length > 1 || this.activeMatch(att.room))) return 'busy';
    return '';
  }

  // ---- friends ----
  accountRow(account) {
    return this.host.sql.get('SELECT * FROM accounts WHERE account = ?', account) ?? null;
  }

  areFriends(a, b) {
    return Boolean(this.host.sql.get('SELECT 1 AS x FROM friends WHERE account = ? AND friend = ?', a, b));
  }

  friendCount(account) {
    return this.host.sql.get('SELECT COUNT(*) AS n FROM friends WHERE account = ?', account).n;
  }

  // `viewer` is the reading session: a room is joinable only for a viewer of the same compatibility key and protocol. A
  // private room is named only to a viewer invited to it.
  friendView(account, viewer) {
    const viewerGame = viewer.game;
    const row = this.accountRow(account);
    const view = { account, name: row?.name ?? '', online: false, in_game: false, available: false,
      activity: 'offline', availability_reason: 'offline',
      ...this.shownAs(account, row?.name) };
    const present = this.presentSockets(account);
    if (!present.length) return view;
    view.online = true;
    const games = present.filter((s) => s.att.client === 'game');
    view.in_game = games.length > 0;
    const matching = games.filter((s) => viewer.build && s.att.game === viewerGame && compatible(s.att, viewer));
    const ready = matching.find((s) => !this.inviteAvailability(s.att, viewer));
    const inRoom = ready ?? matching.find((s) => this.gameActivity(s.att) !== 'unknown') ?? matching[0]
      ?? games[0] ?? present.find((s) => s.att.room) ?? present[0];
    view.available = Boolean(ready);
    view.activity = view.in_game ? this.gameActivity(inRoom.att) : 'unknown';
    view.availability_reason = view.in_game ? this.inviteAvailability(inRoom.att, viewer) : 'not_in_game';
    view.game = inRoom.att.game;
    Object.assign(view, { online_protocol: inRoom.att.online_protocol ?? 0, build: inRoom.att.build ?? '',
      compat: inRoom.att.compat ?? '', dlc: inRoom.att.dlc === true }, clientOf(inRoom.att));
    if (inRoom.att.room && inRoom.att.game === viewerGame) {
      const room = this.roomRow(inRoom.att.room);
      if (room && (!room.private || (viewer.account && room.owner === inRoom.att.member
        && this.invitedTo(viewer.account, room.id)))) {
        view.room = String(room.id);
        view.joinable = this.openFor(viewer, room);
      }
    }
    const withData = present.find((s) => s.att.pdata) ?? null;
    if (withData && withData.att.game === viewerGame) {
      view.data = withData.att.pdata;
      if (withData.att.pstatus) view.status = withData.att.pstatus;
    }
    return view;
  }

  friendsOf(account) {
    return this.host.sql.all('SELECT friend FROM friends WHERE account = ? ORDER BY friend', account).map((r) => r.friend);
  }

  notifyAccount(account, event) {
    for (const s of this.sockets()) if (s.att.account === account) this.send(s.conn, event);
  }

  notifyFriends(account, event) {
    for (const friend of this.friendsOf(account)) this.notifyAccount(friend, event);
  }

  expireRequests() {
    this.host.sql.run('DELETE FROM friend_requests WHERE ms < ?', this.host.now() - LIMITS.requestDays * DAY_MS);
  }

  makeFriends(a, b) {
    const now = this.host.now();
    this.host.sql.run('INSERT OR IGNORE INTO friends (account, friend, since) VALUES (?, ?, ?)', a, b, now);
    this.host.sql.run('INSERT OR IGNORE INTO friends (account, friend, since) VALUES (?, ?, ?)', b, a, now);
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', a, b, b, a);
    this.tally('activity', 'friendships');
  }

  // Counted after the secret matched, so nobody can lock out another account by guessing at it.
  limitHello(att, account, now) {
    if (this.exempt(att) || this.guards.hello.take(account, now)) return;
    this.diagnose('hello_limited');
    fail('limit', 'too many sign-ins');
  }

  // A reconnect rewrites the account only when something changed, the last write is old or the day changed (the
  // dashboard's unique players read `seen`).
  touchAccount(row, name, now, newSession) {
    if (newSession) {
      this.host.sql.run('UPDATE accounts SET name = ?, seen = ?, session = ? WHERE account = ?', name, now, now, row.account);
    } else if (row.name !== name || now - row.seen >= PROTECTION.seenRefreshMs || metricsDay(row.seen) !== metricsDay(now)) {
      this.host.sql.run('UPDATE accounts SET name = ?, seen = ? WHERE account = ?', name, now, row.account);
    }
  }

  limitRoomCreate(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { roomCreateAccount, roomCreateAddress } = this.guards;
    if (!roomCreateAccount.allows(att.account, now) || !roomCreateAddress.allows(address, now)) {
      this.diagnose('room_create_limited');
      fail('limit', 'creating rooms too fast');
    }
    roomCreateAccount.take(att.account, now);
    roomCreateAddress.take(address, now);
  }

  limitRoomJoin(att) {
    if (this.exempt(att) || this.guards.roomJoinAccount.take(att.account, this.host.now())) return;
    this.diagnose('room_join_limited');
    fail('limit', 'joining rooms too fast');
  }

  // Spent only by a request about to change a stored row, once it is valid: the game repeats most of its updates, and those
  // write nothing. A refusal spends nothing and writes nothing.
  limitWrite(att, kind) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const budget = WRITE_BUDGETS[kind];
    const spec = PROTECTION[budget.account];
    const account = this.guards[budget.account];
    const address = this.guards[budget.address];
    const group = ipGroup(att.ip);
    const socket = takeToken(att[budget.socket], spec, now);
    if (!socket || !account.allows(att.account, now) || !address.allows(group, now)) {
      this.diagnose('write_limited');
      fail('limit', 'writing too fast', { retry_ms: Math.ceil(1000 / spec.perSecond) });
    }
    att[budget.socket] = socket;
    account.take(att.account, now);
    address.take(group, now);
  }

  claimedIp(att, msg) {
    return att.ip.includes(':') && ipv4Kind(msg.public_ip) === 'public' ? msg.public_ip : '';
  }

  // Peers send UDP toward a client's advertised IPv4 and nothing can verify it, so each new endpoint spends budget of the
  // observed address. Past that budget the client has no public IPv4 and its peers use the relay.
  advertisedIp(att, msg, lan) {
    if (!this.claimedIp(att, msg)) return '';
    const last = att.udp;
    if (last?.public_ip === msg.public_ip && last.port === msg.port && JSON.stringify(last.lan) === JSON.stringify(lan)) {
      return msg.public_ip;
    }
    if (this.exempt(att) || this.guards.publicEndpoint.take(ipGroup(att.ip), this.host.now())) return msg.public_ip;
    this.diagnose('public_endpoint_limited');
    return '';
  }

  // The launcher's room list reads tables only; its budget is its own, so it never costs a room.search token of the game.
  limitRoomList(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { roomListAccount, roomListAddress } = this.guards;
    if (!roomListAccount.allows(att.account, now) || !roomListAddress.allows(address, now)) {
      this.diagnose('room_list_limited');
      fail('limit', 'listing rooms too fast');
    }
    roomListAccount.take(att.account, now);
    roomListAddress.take(address, now);
  }

  requireFriendRoom(a, b) {
    if (this.friendCount(a) >= LIMITS.friends || this.friendCount(b) >= LIMITS.friends) fail('limit', 'friend list full');
  }

  // Players who kept the default name stay apart. Salted, so an alias cannot be checked against an account.
  displayName(account, name) {
    if (name !== DEFAULT_NAME) return name;
    return `${DEFAULT_NAME}-${sha256Hex(`${this.salt}|alias|${account}`).slice(0, 4).toUpperCase()}`;
  }

  // Beside `name`, never in place of it: the game matches room members to friends by the real name.
  shownAs(account, name) {
    const shown = this.displayName(account, name);
    return shown === name ? {} : { display_name: shown };
  }

  // ---- public lobby ----
  // Presence is the socket's own attachment, so publishing writes no SQL and it ends with the socket. `player` is random
  // for each publish: it names a row of this list and nothing else.
  showInLobby(att, now) {
    att.lobby = { player: this.randomHex(16), since: now, seen: now };
  }

  hideFromLobby(account) {
    for (const { conn, att } of this.sockets()) {
      if (att.account !== account || !att.lobby) continue;
      delete att.lobby;
      conn.setAttachment(att);
    }
  }

  // Everyone listed now, newest first, one row per account. Keepalives never reach this object, so the host says when
  // the last one passed.
  lobbyEntries() {
    const oldest = this.host.now() - LIMITS.lobbyStaleMs;
    const listed = this.sockets().filter(({ conn, att }) => att.lobby && Math.max(att.lobby.seen, conn.keepaliveAt()) >= oldest);
    listed.sort((a, b) => b.att.lobby.since - a.att.lobby.since || a.att.lobby.player.localeCompare(b.att.lobby.player));
    const entries = new Map();
    for (const s of listed) if (!entries.has(s.att.account)) entries.set(s.att.account, s);
    return [...entries.values()];
  }

  // Selects instead of expireRequests(): reading the list writes nothing.
  lobbyRelations(account) {
    const since = this.host.now() - LIMITS.requestDays * DAY_MS;
    const accounts = (query, key) => new Set(this.host.sql.all(query, account, since).map((r) => r[key]));
    const friends = new Set(this.friendsOf(account));
    const incoming = accounts('SELECT sender FROM friend_requests WHERE target = ? AND ms >= ?', 'sender');
    const outgoing = accounts('SELECT target FROM friend_requests WHERE sender = ? AND ms >= ?', 'target');
    return (other) => {
      if (friends.has(other)) return 'friend';
      if (incoming.has(other)) return 'incoming';
      return outgoing.has(other) ? 'pending' : 'none';
    };
  }

  lobbyRefused(what) {
    this.diagnose('public_lobby_limited');
    fail('limit', what);
  }

  limitLobbyPublish(att) {
    if (this.exempt(att) || this.guards.lobbyPublishAccount.take(att.account, this.host.now())) return;
    this.lobbyRefused('publishing too fast');
  }

  limitLobbyList(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { lobbyListAccount, lobbyListAddress } = this.guards;
    if (!lobbyListAccount.allows(att.account, now) || !lobbyListAddress.allows(address, now)) this.lobbyRefused('listing too fast');
    lobbyListAccount.take(att.account, now);
    lobbyListAddress.take(address, now);
  }

  // Only someone listed themselves can reach a listed player, and only for as long as that player stays listed.
  lobbyTarget(att, player) {
    if (typeof player !== 'string' || !LOBBY_PLAYER.test(player)) fail('bad_request', 'player');
    if (!att.lobby) fail('not_visible');
    if (!this.exempt(att) && !this.guards.lobbyRequestAccount.take(att.account, this.host.now())) this.lobbyRefused('asking too fast');
    const entry = this.lobbyEntries().find((e) => e.att.lobby.player === player);
    if (!entry) fail('not_found');
    return this.accountRow(entry.att.account);
  }

  accountByCode(text) {
    return this.host.sql.get('SELECT * FROM accounts WHERE code = ?', normalizeFriendCode(text)) ?? fail('not_found');
  }
}

const HANDLERS = {
  hello(att, msg) {
    if (att.hello) fail('bad_request', 'already greeted');
    if (msg.proto !== PROTOCOL) {
      if (!att.protoRejected) this.countReject('lobby_protocol', ipGroup(att.ip));
      att.protoRejected = true;
      fail('proto');
    }
    if (typeof msg.game !== 'string' || !/^[A-Za-z0-9._-]{1,32}$/.test(msg.game)) fail('bad_request', 'game');
    if (msg.game !== GAME) {
      if (!att.protoRejected) this.countReject('lobby_game', ipGroup(att.ip));
      att.protoRejected = true;
      fail('wrong_game');
    }
    if (msg.build !== undefined && (typeof msg.build !== 'string' || !BUILDS.has(msg.build))) fail('bad_request', 'build');
    if (msg.compat !== undefined && (typeof msg.compat !== 'string' || !COMPAT.test(msg.compat))) fail('bad_request', 'compat');
    if (msg.dlc !== undefined && typeof msg.dlc !== 'boolean') fail('bad_request', 'dlc');
    if (msg.client !== undefined && !CLIENTS.has(msg.client)) fail('bad_request', 'client');
    const account = decimalId(msg.account);
    if (typeof msg.secret !== 'string' || !/^[0-9a-f]{64}$/.test(msg.secret)) fail('bad_request', 'secret');
    const name = cleanText(msg.name ?? '', LIMITS.nameChars) || DEFAULT_NAME;
    const hash = sha256Hex(msg.secret);
    const now = this.host.now();
    const presence = msg.presence !== false;
    let row = this.accountRow(account);
    if (row && row.secret_hash !== hash) fail('unauthorized');
    this.limitHello(att, account, now);
    let newSession = presence;
    if (!row) {
      const ipKey = this.ipKey(att.ip);
      if (!(this.local && isLocalAddress(att.ip))) {
        this.host.sql.run('DELETE FROM registrations WHERE ms < ?', now - DAY_MS);
        const recent = this.host.sql.get('SELECT COUNT(*) AS n FROM registrations WHERE ip = ?', ipKey).n;
        if (recent >= LIMITS.registrationsPerIpPerDay) fail('limit', 'too many new accounts');
      }
      row = this.registerAccount(account, hash, name, presence);
      this.host.sql.run('INSERT INTO registrations (ip, ms) VALUES (?, ?)', ipKey, now);
    } else {
      newSession = presence && now - row.session >= PROTECTION.sessionWindowMs;
      this.touchAccount(row, name, now, newSession);
    }
    const wasOnline = presence && this.presentSockets(account).length > 0;
    const wasInGame = this.gameSockets(account).length > 0;
    const online = isInt(msg.online_protocol, 1, 0xffff) ? msg.online_protocol : 0;
    const version = cleanText(msg.version ?? '', LIMITS.versionChars);
    const platform = cleanText(msg.platform ?? '', LIMITS.platformChars);
    const build = msg.build ?? '';
    Object.assign(att, { hello: true, account, name, presence, game: msg.game, build, compat: build ? msg.compat ?? build : '',
      dlc: msg.dlc === true, room: 0, member: 0, online_protocol: online, version, platform, relay: msg.relay === true,
      client: msg.client ?? 'launcher' });
    if (att.relay) this.relays.negotiated(att);
    if (msg.lobby === true && presence && LOBBY_NAME.test(name)) this.showInLobby(att, now);
    this.index = null;
    const inGame = presence && att.client === 'game';
    if (presence && !wasOnline) this.notifyFriends(account, { ev: 'friend.online', account, name, in_game: inGame });
    else if (inGame && !wasInGame) this.notifyFriends(account, { ev: 'friend.status', account, in_game: true });
    if (newSession) this.track(() => this.metrics.session(att));
    else if (presence) this.diagnose('hello_reconnect_deduped');
    this.diagnose('hello_accepted');
    return { account, name, friend_code: formatFriendCode(row.code), ip: att.ip, time: now, capabilities: CAPABILITIES,
      backend: BACKEND_VERSION };
  },

  worlds(att) {
    const rooms = this.host.sql.all('SELECT id FROM rooms WHERE game = ? AND compat = ? AND private = 0', att.game, att.compat ?? '');
    let members = 0;
    for (const r of rooms) members += this.host.sql.get('SELECT COUNT(*) AS n FROM members WHERE room = ?', r.id).n;
    return { worlds: [{ world: 1, rooms: rooms.length, members }] };
  },

  udp(att, msg) {
    if (!isInt(msg.port, 1, 0xffff)) fail('bad_request', 'port');
    const lanIn = msg.lan ?? [];
    if (!Array.isArray(lanIn) || lanIn.length > LIMITS.lanCandidates) fail('bad_request', 'lan');
    const lan = [];
    for (const c of lanIn) {
      if (!isObject(c) || !isInt(c.port, 1, 0xffff)) fail('bad_request', 'lan');
      if (['private', 'loopback', 'link'].includes(ipv4Kind(c.ip))) lan.push({ ip: c.ip, port: c.port });
    }
    const rows = att.room ? this.memberRows(att.room) : [];
    const me = rows.find((m) => m.member === att.member);
    const lanText = JSON.stringify(lan);
    const differs = (ip) => me.ip !== att.ip || me.public_ip !== ip || me.port !== msg.port || me.lan !== lanText;
    if (me && differs(this.claimedIp(att, msg))) this.limitWrite(att, 'state');
    const publicIp = this.advertisedIp(att, msg, lan);
    att.udp = { ip: att.ip, public_ip: publicIp, port: msg.port, lan };
    if (me) {
      const changed = differs(publicIp);
      if (changed) {
        this.host.sql.run('UPDATE members SET ip = ?, public_ip = ?, port = ?, lan = ? WHERE room = ? AND member = ?', att.ip,
          publicIp, msg.port, lanText, att.room, att.member);
        Object.assign(me, { ip: att.ip, public_ip: publicIp, port: msg.port, lan: lanText });
      }
      if (changed || !publicIp) for (const other of rows) if (other.member !== att.member) this.sendPeer(att.room, me, other);
    }
    return { ip: att.ip, port: msg.port, ...(publicIp && { public_ip: publicIp }) };
  },

  // `private: true` makes a room no search or list ever shows; it is entered with its code or by invitation. The code is
  // the client's (both players typed it) or, when none is given, one made here and returned to the creator only.
  'room.create'(att, msg) {
    if (att.room) fail('in_room');
    requireBuild(att);
    if (!isInt(msg.world, 1, 0xffff) || !isInt(msg.slots, 1, MEMBER_IDS.length)) fail('bad_request', 'room');
    if (msg.private !== undefined && typeof msg.private !== 'boolean') fail('bad_request', 'private');
    if (msg.invite_only !== undefined && typeof msg.invite_only !== 'boolean') fail('bad_request', 'invite_only');
    // An invitation session: private, without any code (code_hash ''), entered only by an accepted invitation.
    const inviteOnly = msg.invite_only === true;
    const isPrivate = msg.private === true || inviteOnly;
    if (msg.code !== undefined && (!isPrivate || inviteOnly)) fail('bad_request', 'code');
    if (msg.mode !== undefined && (typeof msg.mode !== 'string' || !MATCH_MODES.has(msg.mode))) fail('bad_request', 'mode');
    const invitation = msg.invitation === undefined ? null : this.matchmakingInvite(att, msg.invitation);
    if (invitation && (invitation.mode !== msg.mode || msg.slots !== 2 || isPrivate)) fail('bad_request', 'invitation room');
    const given = msg.code === undefined ? null : normalizeFriendCode(msg.code);
    const flags = uint32(msg.flags ?? 0);
    const ints = merge([], intAttrs(msg.ints), LIMITS.intAttrsPerRoom);
    const binInt = merge([], binAttrs(msg.bin_int), LIMITS.binAttrsPerArray);
    const binExt = merge([], binAttrs(msg.bin_ext), LIMITS.binAttrsPerArray);
    const memberBin = binAttrs(msg.member_bin);
    this.limitRoomCreate(att);
    const privateCodeText = isPrivate && !inviteOnly ? given ?? this.randomCode(8) : null;
    const last = Number(this.meta('room_id') ?? FIRST_ROOM_ID - 1);
    const id = last + 1;
    this.setMeta('room_id', id);
    let code;
    do code = this.randomCode(6);
    while (this.host.sql.get('SELECT 1 AS x FROM rooms WHERE code = ?', code));
    this.host.sql.run(`INSERT INTO rooms (id, game, world, slots, flags, owner, code, key, ints, bin_int, bin_ext, created,
      online_protocol, peak_members, platforms, build, compat, private, code_hash, creator, mode, invitation)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?)`, id, att.game,
    msg.world, msg.slots, (flags & ~FLAG_FULL) >>> 0, MEMBER_IDS[0], code, this.randomHex(16), JSON.stringify(ints),
    JSON.stringify(binInt), JSON.stringify(binExt), this.host.now(), att.online_protocol ?? 0, platformBit(att.platform), att.build,
    att.compat, isPrivate ? 1 : 0, privateCodeText ? this.codeHash(privateCodeText) : '', att.account, msg.mode ?? '',
    invitation?.id ?? '');
    this.insertMember(att, id, MEMBER_IDS[0], memberBin);
    this.track(() => {
      this.metrics.count('rooms_created');
      if (isPrivate) this.metrics.count('private_rooms_created');
    });
    this.diagnose('room_create_accepted');
    return { room: this.fullRoom(this.roomRow(id)), me: MEMBER_IDS[0],
      ...(privateCodeText && !given && { private_code: formatFriendCode(privateCodeText) }) };
  },

  // Without `code`: public rooms only. With a private code: only the private rooms of that code this client can join.
  'room.search'(att, msg) {
    requireBuild(att);
    const from = isInt(msg.from, 1, 0x7fffffff) ? msg.from : 1;
    const count = isInt(msg.count, 1, LIMITS.searchMax) ? msg.count : LIMITS.searchMax;
    if (msg.invitation !== undefined) {
      const invitation = this.matchmakingInvite(att, msg.invitation);
      const rooms = this.host.sql.all(`SELECT r.* FROM rooms r JOIN members m ON m.room = r.id AND m.member = r.owner
        WHERE r.game = ? AND r.mode = ? AND r.private = 0 AND m.account = ? ORDER BY r.id DESC`, att.game,
      invitation.mode, this.inviteCounterpart(invitation, att.account)).filter((room) =>
        this.inviteRoom(invitation, att, room) && this.openFor(att, room));
      return { total: rooms.length, from, rooms: rooms.slice(from - 1, from - 1 + count)
        .map((room) => this.briefRoom(room, this.memberRows(room.id))) };
    }
    let rooms;
    let filtered = 0;
    if (msg.code !== undefined) {
      const code = privateCode(msg.code);
      if (code === null) {
        rooms = this.host.sql.all('SELECT * FROM rooms WHERE game = ? AND code = ? AND private = 0', att.game,
          msg.code.toUpperCase().trim()).filter((room) => !(room.flags & FLAG_CLOSED));
      } else {
        this.limitCodeAttempt(att);
        rooms = this.privateRooms(att, code).filter((room) => !(room.flags & FLAG_CLOSED));
      }
    } else {
      if (!isInt(msg.world, 0, 0xffff)) fail('bad_request', 'world');
      const mask = uint32(msg.flag_mask ?? 0);
      const value = uint32(msg.flag_value ?? 0);
      const filters = msg.filters ?? [];
      if (!Array.isArray(filters)) fail('bad_request', 'filters');
      const checks = filters.slice(0, LIMITS.filters).map((f) => {
        if (!Array.isArray(f) || f.length !== 3 || !isInt(f[0], 0, 0xffff) || !isInt(f[1], 1, 6)) fail('bad_request', 'filter');
        return [f[0], f[1], uint32(f[2])];
      });
      rooms = this.host.sql.all('SELECT * FROM rooms WHERE game = ? AND private = 0 AND (? = 0 OR world = ?) ORDER BY id',
        att.game, msg.world, msg.world).filter((room) => {
        if (room.flags & (FLAG_CLOSED | FLAG_HIDDEN)) {
          filtered++;
          return false;
        }
        if (((room.flags & mask) >>> 0) !== ((value & mask) >>> 0)) {
          filtered++;
          return false;
        }
        const ints = new Map(JSON.parse(room.ints));
        const matches = checks.every(([id, op, want]) => {
          const have = ints.get(id) ?? 0;
          return [have === want, have !== want, have < want, have <= want, have > want, have >= want][op - 1];
        });
        if (!matches) filtered++;
        return matches;
      });
    }
    const open = [];
    let incompatible = 0, full = 0;
    for (const room of rooms) {
      const members = this.memberRows(room.id);
      if (members.length + this.reservedSeats(room.id, att.account) >= room.slots) {
        full++;
        continue;
      }
      if (!compatible(att, room)) {
        incompatible++;
        continue;
      }
      if (room.private) this.grantCode(att, room.id);
      open.push(this.briefRoom(room, members));
    }
    // `filtered` counts rooms the game's predicates, flags or visibility left out; `full` those without a free seat.
    return { total: open.length, from, rooms: open.slice(from - 1, from - 1 + count), incompatible, filtered, full };
  },

  'room.join'(att, msg) {
    return this.joinRoom(att, msg);
  },

  'room.join_code'(att, msg) {
    if (msg.code === undefined) fail('bad_request', 'code');
    return this.joinRoom(att, { code: msg.code, member_bin: msg.member_bin });
  },

  // A room's external data as a search shows it (GetRoomDataExternalList): own room, or a room the game could find.
  'room.external'(att, msg) {
    requireBuild(att);
    if (!Array.isArray(msg.rooms) || msg.rooms.length < 1 || msg.rooms.length > LIMITS.searchMax) fail('bad_request', 'rooms');
    const rooms = [];
    for (const text of msg.rooms) {
      const room = this.visibleRoom(att, Number(decimalId(text)));
      if (room) rooms.push(this.briefRoom(room, this.memberRows(room.id)));
    }
    return { rooms };
  },

  // Who is in a room (GetRoomMemberDataExternalList): names, the owner and whether each has the DLC.
  'room.members'(att, msg) {
    requireBuild(att);
    const room = this.visibleRoom(att, Number(decimalId(msg.room))) ?? fail('not_found');
    return { members: this.memberRows(room.id).map((m) => ({ id: m.member, name: m.name, owner: m.member === room.owner,
      dlc: m.dlc === 1 })) };
  },

  'room.leave'(att, msg) {
    if (!att.room || Number(decimalId(msg.room)) !== att.room) return {};
    const { room, member } = att;
    att.room = 0;
    att.member = 0;
    this.removeMember(room, member, 'leave');
    this.tally('activity', 'room_leaves');
    return {};
  },

  // Retakes a seat held after a lost connection (LIMITS.graceMs). The events held for it follow the answer, then the
  // endpoints: peer events are not held.
  'room.resume'(att, msg, conn) {
    if (att.room) fail('in_room');
    const roomId = Number(decimalId(msg.room));
    if (!isInt(msg.member, 1, 0xffff)) fail('bad_request', 'member');
    const member = this.memberRow(roomId, msg.member);
    if (!member || member.account !== att.account) fail('not_found');
    if (member.grace_until !== null && member.grace_until <= this.host.now()) fail('not_found');
    const found = this.socketByCid(member.conn);
    const old = found && found.att.cid !== att.cid ? found : null;
    if (!old && member.grace_until === null && member.conn !== null) fail('not_found');
    this.relays.forgetMember(roomId, msg.member);
    if (old) {
      this.relays.forgetConnection(old.att.cid);
      old.att.room = 0;
      old.conn.setAttachment(old.att);
      try {
        old.conn.close(4001, 'seat taken by a new connection');
      } catch {
        // Already closing.
      }
    }
    const udp = memberEndpoint(att);
    this.host.sql.run(`UPDATE members SET conn = ?, grace_until = NULL, held = '[]', name = ?, ip = ?, public_ip = ?, port = ?,
      lan = ?, dlc = ? WHERE room = ? AND member = ?`, att.cid, att.name, udp.ip, udp.public_ip, udp.port, JSON.stringify(udp.lan),
    att.dlc ? 1 : 0, roomId, msg.member);
    att.room = roomId;
    att.member = msg.member;
    const held = JSON.parse(member.held);
    this.later(() => {
      for (const event of held) this.send(conn, event);
      this.exchangeEndpoints(roomId, msg.member);
    });
    return { room: this.fullRoom(this.roomRow(roomId)), me: msg.member };
  },

  'room.set_internal'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    const mask = uint32(msg.flag_mask ?? 0);
    const value = uint32(msg.flag_value ?? 0);
    const changed = binAttrs(msg.bin_int);
    const binInt = merge(JSON.parse(room.bin_int), changed, LIMITS.binAttrsPerArray);
    const flags = (((room.flags & ~mask) | (value & mask)) & ~FLAG_FULL) >>> 0;
    const binIntText = JSON.stringify(binInt);
    if (flags === room.flags && binIntText === room.bin_int) return {};
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE rooms SET flags = ?, bin_int = ? WHERE id = ?', flags, binIntText, room.id);
    if (room.match && (room.flags & FLAG_CLOSED) && !(flags & FLAG_CLOSED)) {
      this.leftMatch(room.id, att.account);
      this.host.sql.run(`UPDATE rooms SET match = '' WHERE id = ?`, room.id);
    }
    const count = this.memberRows(room.id).length;
    this.toRoom(room.id, { ev: 'room.internal', room: String(room.id), flags: this.roomFlags({ ...room, flags }, count),
      bin_int: changed }, att.member);
    return {};
  },

  'room.set_external'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    const ints = merge(JSON.parse(room.ints), intAttrs(msg.ints), LIMITS.intAttrsPerRoom);
    const binExt = merge(JSON.parse(room.bin_ext), binAttrs(msg.bin_ext), LIMITS.binAttrsPerArray);
    const intsText = JSON.stringify(ints);
    const binExtText = JSON.stringify(binExt);
    if (intsText === room.ints && binExtText === room.bin_ext) return {};
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE rooms SET ints = ?, bin_ext = ? WHERE id = ?', intsText, binExtText, room.id);
    return {};
  },

  // SetRoomMemberDataInternal: a member changes its own member data only; the others hear the whole member.
  'room.set_member'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    if (msg.member !== undefined && msg.member !== att.member) fail('forbidden', 'own member data only');
    const me = this.memberRow(room.id, att.member) ?? fail('not_found');
    const bin = JSON.stringify(merge(JSON.parse(me.bin), binAttrs(msg.member_bin), LIMITS.binAttrsPerArray));
    if (bin === me.bin) return {};
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE members SET bin = ? WHERE room = ? AND member = ?', bin, room.id, att.member);
    const member = this.memberView(this.memberRow(room.id, att.member));
    this.toRoom(room.id, { ev: 'room.member_updated', room: String(room.id), member }, att.member);
    return {};
  },

  'room.kick'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    if (!isInt(msg.member, 1, 0xffff) || msg.member === att.member) fail('bad_request', 'member');
    const target = this.memberRow(room.id, msg.member);
    if (!target) fail('not_found');
    const s = this.socketByCid(target.conn);
    if (s) {
      s.att.room = 0;
      s.att.member = 0;
      s.conn.setAttachment(s.att);
      this.send(s.conn, { ev: 'room.kicked', room: String(room.id) });
    }
    this.removeMember(room.id, msg.member, 'kicked');
    return {};
  },

  // Sent from the sender's existing room: one friend, in game and compatible, holds the other seat until answer or
  // expiry. `intent` keeps the invitation alive across the sender's temporary matchmaking rooms; its room is updated by
  // invite.retarget.
  'invite.send'(att, msg) {
    const intent = msg.intent === true;
    // A room-less intent is a pre-match invitation: the sender has not created its matchmaking room yet and attaches
    // one later with invite.retarget. A non-intent invite, and an intent that already names a room, keep the old path.
    const roomless = intent && (msg.room === undefined || msg.room === null || String(msg.room) === '' || String(msg.room) === '0');
    let room = null;
    if (!roomless) {
      room = this.requireRoom(att, msg.room);
      if ((room.private && room.code_hash !== '') || room.owner !== att.member) fail('not_found', 'not your invitation session');
    }
    const targets = msg.to;
    if (!Array.isArray(targets) || targets.length < 1) fail('bad_request', 'to');
    if (targets.length > 1) fail('invite_limit');
    const message = msg.message === undefined ? '' : cleanText(msg.message, LIMITS.inviteMessageChars);
    const mode = msg.mode === undefined ? '' : msg.mode;
    if (intent && !INVITE_MODES.has(mode)) fail('bad_request', 'mode');
    if (intent && room && room.mode && room.mode !== mode) fail('bad_request', 'mode');
    if (!intent && mode !== '') fail('bad_request', 'mode');
    const target = decimalId(targets[0]);
    if (target === att.account) fail('bad_request', 'own account');
    if (!this.areFriends(att.account, target)) fail('not_friends');
    this.sweepInvitations();
    if (!this.presentSockets(target).length) fail('offline');
    const games = this.gameSockets(target);
    if (!games.length) fail('not_in_game');
    const senderGames = this.gameSockets(att.account);
    if (room) {
      if (!games.some((s) => s.att.game === room.game && compatible(s.att, room))) fail('version_mismatch');
      if (games.some((s) => s.att.room === room.id)) fail('already_in_room');
    } else {
      // No room yet: the two players only have to be able to meet in the same game/build right now.
      if (!senderGames.length) fail('not_in_game');
      if (!games.some((s) => senderGames.some((sg) => sg.att.game === s.att.game && compatible(sg.att, s.att))))
        fail('version_mismatch');
    }
    const eligible = games.filter((s) => !this.inviteAvailability(s.att, att));
    if (!eligible.length) fail('busy');
    if (room) {
      const members = this.memberRows(room.id).length;
      if (members >= room.slots) fail('room_full');
    }
    if (att.client !== 'game' || !att.presence) fail('not_in_game');
    if (this.inviteAvailability(att, att)) fail('busy');
    if (room) {
      const members = this.memberRows(room.id).length;
      const others = this.host.sql.all('SELECT * FROM invitations WHERE room = ?', room.id);
      // One remote seat: an invitation to someone else holds it; a second one to the same friend replaces the first.
      if (others.some((r) => r.target !== target) || members + others.length > room.slots) fail('invite_limit');
      for (const old of others) this.endInvitation(old, 'replaced');
    }
    const pending = this.host.sql.get('SELECT COUNT(*) AS n FROM invitations WHERE target = ? AND room != ?', target, room ? room.id : 0).n;
    if (pending >= LIMITS.invitesPending) fail('limit', 'too many pending invitations');
    this.limitInvite(att);
    const id = this.randomHex(16);
    const gen = this.nextInviteGen();
    const now = this.host.now();
    this.host.sql.run(`INSERT INTO invitations (id, room, sender, target, ms, state, gen, intent, mode)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`, id, room ? room.id : 0, att.account, target, now, 'pending', gen, intent ? 1 : 0, mode);
    const row = this.host.sql.get('SELECT * FROM invitations WHERE id = ?', id);
    const event = { ev: 'invite.received', message, ...this.invitationView(row, {}) };
    delete event.joinable;
    delete event.state;
    this.later(() => {
      for (const { conn, att: recipient } of eligible) if (!this.inviteAvailability(recipient, att)) this.send(conn, event);
    });
    this.tally('activity', 'invites_sent');
    this.scheduleAlarm();
    return { sent: 1, invitation: id, gen, expires: now + LIMITS.inviteMs };
  },

  // A matchmaking intent follows the sender's temporary room: the invitation keeps its identity and recipient, and the
  // reserved seat moves to the new room. The target hears the new destination at once.
  'invite.retarget'(att, msg) {
    const row = this.matchmakingInvite(att, msg.invitation);
    if (row.sender !== att.account) fail('not_found');
    const room = this.requireRoom(att, msg.room);
    if (room.owner !== att.member) fail('not_owner');
    if (row.mode && room.mode !== row.mode) fail('bad_request', 'mode');
    if (room.flags & FLAG_CLOSED) fail('closed');
    const members = this.memberRows(room.id).length;
    if (members >= room.slots) fail('room_full');
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE invitations SET room = ? WHERE id = ?', room.id, row.id);
    const updated = this.host.sql.get('SELECT * FROM invitations WHERE id = ?', row.id);
    this.later(() => this.notifyAccount(row.target, { ev: 'invite.destination', invitation: row.id, gen: row.gen,
      room: String(room.id), mode: row.mode, account: row.sender, name: att.name, joinable: true }));
    this.scheduleAlarm();
    return { room: String(room.id), mode: row.mode, ...this.invitationView(updated, {}) };
  },

  // The sender takes back its invitation (pending or accepted but not yet used).
  'invite.cancel'(att, msg) {
    if (typeof msg.invitation !== 'string' || !HEX_ID.test(msg.invitation)) fail('bad_request', 'invitation');
    const row = this.host.sql.get('SELECT * FROM invitations WHERE id = ? AND sender = ?', msg.invitation, att.account);
    if (row) this.endInvitation(row, 'cancelled');
    this.scheduleAlarm();
    return {};
  },

  // Invitations waiting for this player's answer, newest first.
  'invite.list'(att) {
    this.sweepInvitations();
    if (att.client !== 'game' || !att.presence || this.inviteAvailability(att, att)) return { invitations: [] };
    const rows = this.host.sql.all(`SELECT * FROM invitations WHERE target = ? AND state = 'pending' ORDER BY ms DESC LIMIT ?`,
      att.account, LIMITS.invitesPending);
    return { invitations: rows.filter((row) => this.gameSockets(row.sender).some((s) => !this.inviteAvailability(s.att, att)))
      .map((row) => this.invitationView(row, att)).filter((v) => v.build) };
  },

  // Accept or Decline. Only the recipient, from a compatible running game, can accept; the answer names the room it then
  // joins by id, or a matchmaking intent that is waiting for the sender's next temporary room.
  'invite.answer'(att, msg) {
    if (typeof msg.invitation !== 'string' || !HEX_ID.test(msg.invitation)) fail('bad_request', 'invitation');
    if (typeof msg.accept !== 'boolean') fail('bad_request', 'accept');
    this.sweepInvitations();
    const row = this.host.sql.get('SELECT * FROM invitations WHERE id = ? AND target = ?', msg.invitation, att.account);
    if (!row) fail('not_found');
    const intent = row.intent === 1;
    if (!this.areFriends(row.sender, att.account)) {
      this.endInvitation(row, 'room_closed');
      fail('not_found');
    }
    if (!msg.accept) {
      this.limitWrite(att, 'friend');
      this.endInvitation(row, 'declined');
      this.scheduleAlarm();
      return {};
    }
    if (att.client !== 'game' || !att.presence) fail('not_in_game');
    const room = this.roomRow(row.room);
    if (!intent && !room) fail('not_found');
    const senderGames = this.gameSockets(row.sender);
    if (!senderGames.length) fail('offline');
    if (!senderGames.some((s) => s.att.game === att.game && compatible(att, s.att))) fail('version_mismatch');
    if (!intent && (!compatible(att, room) || att.game !== room.game)) fail('version_mismatch');
    if (this.inviteAvailability(att, att) || !senderGames.some((s) => !this.inviteAvailability(s.att, att))) fail('busy');
    const joinable = room && this.invitationView(row, att).joinable;
    if (!intent && !joinable) fail('room_full');
    const answer = { mode: row.mode, gen: row.gen, invitation: row.id,
      ...(joinable ? { room: String(row.room), joinable: true, build: room.build } : { waiting: true }) };
    if (row.state === 'accepted') return answer;
    this.limitWrite(att, 'friend');
    this.host.sql.run(`UPDATE invitations SET state = 'accepted', ms = ? WHERE id = ?`, this.host.now(), row.id);
    this.tally('activity', 'invites_accepted');
    this.later(() => this.notifyAccount(row.sender, { ev: 'invite.answered', invitation: row.id, gen: row.gen,
      room: String(row.room), mode: row.mode, account: att.account, name: att.name, accept: true }));
    this.scheduleAlarm();
    return answer;
  },

  // Kept for older clients: a join through the invitation already consumed it.
  'invite.used'(att, msg) {
    if (typeof msg.invitation !== 'string' || !HEX_ID.test(msg.invitation)) fail('bad_request', 'invitation');
    return {};
  },

  'match.start'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    if (typeof msg.mode !== 'string' || !MATCH_MODES.has(msg.mode)) fail('bad_request', 'mode');
    if ((msg.mode === 'versus_ranked' && room.private) || (room.mode && room.mode !== msg.mode)) fail('bad_request', 'mode');
    if (msg.age_ms !== undefined && !isInt(msg.age_ms, 0, LIMITS.matchMs)) fail('bad_request', 'age_ms');
    const members = this.memberRows(room.id);
    if (members.length !== 2 || members.some((m) => !m.conn) || members[0].account === members[1].account) fail('not_ready');
    const prior = room.match ? this.participantMatch(att, room.match) : this.activeMatch(room.id);
    if (prior) {
      if (prior.mode !== msg.mode) fail('busy');
      return { match: prior.id, state: prior.state };
    }
    this.limitAccount(att, 'matchStartAccount', 'match_start_limited', 'starting matches too fast');
    const id = this.randomHex(16);
    const other = members.find((m) => m.member !== att.member);
    const started = this.host.now() - (msg.age_ms ?? 0);
    this.host.sql.run(`INSERT INTO matches (id, room, mode, ranked, state, started, a_account, b_account, invited)
      VALUES (?, ?, ?, ?, 'active', ?, ?, ?, ?)`, id, room.id, msg.mode, msg.mode === 'versus_ranked' ? 1 : 0, started,
    att.account, other.account, room.invited);
    this.host.sql.run('UPDATE rooms SET match = ? WHERE id = ?', id, room.id);
    this.track(() => this.metrics.matchStarted(msg.mode, room.invited === 1));
    this.toRoom(room.id, { ev: 'match.started', room: String(room.id), match: id, mode: msg.mode }, att.member);
    return { match: id, state: 'active' };
  },

  'match.round'(att, msg) {
    if (!isInt(msg.rounds, 1, LIMITS.matchRounds)) fail('bad_request', 'rounds');
    this.expireMatches();
    const match = this.participantMatch(att, msg.match);
    if (msg.rounds <= match.rounds) return { rounds: match.rounds, state: match.state };
    const recent = match.ended + LIMITS.resultMs > this.host.now() &&
      (match.state === 'completed' || match.state === 'abandoned');
    if (match.state !== 'active' && !recent) fail('closed', '', { state: match.state });
    this.limitAccount(att, 'matchRoundAccount', null, 'reporting too fast');
    this.recordRounds(match, msg.rounds);
    return { rounds: msg.rounds, state: match.state };
  },

  // Each member reports its own outcome once; repeating it changes nothing, changing it is refused.
  'match.result'(att, msg) {
    if (typeof msg.outcome !== 'string' || !OUTCOMES.has(msg.outcome)) fail('bad_request', 'outcome');
    if (msg.rounds !== undefined && !isInt(msg.rounds, 0, LIMITS.matchRounds)) fail('bad_request', 'rounds');
    this.expireMatches();
    const match = this.participantMatch(att, msg.match);
    const mine = this.host.sql.get('SELECT outcome FROM match_results WHERE match = ? AND account = ?', match.id, att.account);
    if (mine) {
      if (mine.outcome !== msg.outcome) fail('already_reported', '', { state: match.state });
      return { state: match.state };
    }
    const corroborating = match.state === 'completed' && match.native_complete && match.ended + LIMITS.resultMs > this.host.now()
      && ['win', 'loss', 'draw'].includes(msg.outcome);
    if (match.state !== 'active' && !corroborating) fail('closed', '', { state: match.state });
    this.limitAccount(att, 'matchResultAccount', 'match_result_limited', 'reporting too fast');
    this.host.sql.run('INSERT INTO match_results (match, account, outcome, rounds, ms) VALUES (?, ?, ?, ?, ?)', match.id,
      att.account, msg.outcome, msg.rounds ?? null, this.host.now());
    this.recordRounds(match, msg.rounds ?? 0);
    this.settle(match);
    return { state: this.host.sql.get('SELECT state FROM matches WHERE id = ?', match.id).state };
  },

  'score.record'(att, msg) {
    if (att.client !== 'game') fail('not_in_game');
    const points = signedScore(msg.score);
    const tier = Math.max(0, POINT_TIERS.findLastIndex((threshold) => points >= threshold));
    if (msg.board !== OVERALL_BOARD && msg.board !== 600 + tier) fail('bad_request', 'board');
    this.expireMatches();
    const match = this.participantMatch(att, msg.match);
    if (!match.ranked || match.mode !== 'versus_ranked') fail('bad_request', 'match mode');
    const known = this.host.sql.all('SELECT board, score FROM native_score_results WHERE match = ? AND account = ?',
      match.id, att.account);
    if (known.some((row) => row.score !== msg.score)) fail('already_reported', '', { state: match.state });
    if (!known.some((row) => row.board === msg.board)) {
      const now = this.host.now();
      if (match.state !== 'active' && (match.state !== 'completed' || match.ended + LIMITS.resultMs <= now)) {
        fail('closed', '', { state: match.state });
      }
      this.limitAccount(att, 'matchResultAccount', 'match_result_limited', 'reporting too fast');
      this.host.sql.transaction(() => {
        this.host.sql.run(`INSERT INTO native_score_results (match, board, account, score, outcome)
          VALUES (?, ?, ?, ?, '')`, match.id, msg.board, att.account, msg.score);
        this.host.sql.run(`INSERT INTO native_scores (board, account, score, recorded, match, started, match_order)
          VALUES (?, ?, ?, ?, ?, ?, ?) ON CONFLICT(board, account) DO UPDATE SET score = excluded.score,
          recorded = excluded.recorded, match = excluded.match, started = excluded.started, match_order = excluded.match_order
          WHERE (excluded.started, excluded.match_order) > (native_scores.started, native_scores.match_order)`,
        msg.board, att.account, msg.score, now, match.id, match.started, match.match_order);
        if (!match.native_complete) this.host.sql.run('UPDATE matches SET native_complete = 1 WHERE id = ?', match.id);
        if (match.state === 'active') this.endMatch(match, 'completed');
      });
    }
    const current = this.host.sql.get(`SELECT match, (SELECT COUNT(*) + 1 FROM native_scores AS higher
      WHERE higher.board = s.board AND CAST(higher.score AS INTEGER) > CAST(s.score AS INTEGER)) AS rank
      FROM native_scores AS s WHERE s.board = ? AND s.account = ?`, msg.board, att.account);
    return { state: 'completed', rank: current.rank, published: current.match === match.id };
  },

  'score.read'(att, msg) {
    const board = uint32(msg.board);
    const scope = msg.scope ?? 'global';
    const first = msg.from ?? 1;
    const count = msg.count ?? (scope === 'accounts' ? 101 : 100);
    if (!SCORE_SCOPES.has(scope)) fail('bad_request', 'scope');
    if (!isInt(first, 1, 0x7fffffff) || !isInt(count, 1, scope === 'accounts' ? 101 : 100)) fail('bad_request', 'range');
    if (msg.include_self !== undefined && typeof msg.include_self !== 'boolean') fail('bad_request', 'include_self');
    let requested = [];
    if (scope === 'accounts') {
      if (!Array.isArray(msg.accounts) || msg.accounts.length < 1 || msg.accounts.length > 101) fail('bad_request', 'accounts');
      requested = msg.accounts.map(decimalId);
    }
    this.limitAccount(att, 'rankingAccount', null, 'reading the ranking too fast');
    const filter = scope === 'friends'
      ? 'AND (s.account IN (SELECT friend FROM friends WHERE account = ?) OR s.account = ?)'
      : '';
    const filterArgs = scope === 'friends' ? [att.account, msg.include_self === true ? att.account : ''] : [];
    const { total, last } = this.host.sql.get(`SELECT COUNT(*) AS total, COALESCE(MAX(recorded), 0) AS last
      FROM native_scores s WHERE s.board = ? ${filter}`, board, ...filterArgs);
    const accountFilter = scope === 'accounts' ? 'AND s.account IN (SELECT value FROM json_each(?))' : filter;
    const rowArgs = scope === 'accounts' ? [JSON.stringify(requested)] : filterArgs;
    const rows = this.host.sql.all(`WITH ordered AS (
      SELECT account, score, recorded, RANK() OVER (ORDER BY CAST(score AS INTEGER) DESC) AS rank,
        ROW_NUMBER() OVER (ORDER BY CAST(score AS INTEGER) DESC, recorded, account) AS serial
      FROM native_scores WHERE board = ?)
      SELECT s.account, a.name, s.score, s.recorded, s.rank, s.serial FROM ordered s
      JOIN accounts a USING (account) WHERE 1 = 1 ${accountFilter} ORDER BY s.serial LIMIT ? OFFSET ?`,
    board, ...rowArgs, count, first - 1);
    return { total, last, rows, update_mode: 1, sort_mode: 0, rank_limit: 100, upload_num_limit: 1,
      upload_size_limit: 0 };
  },

  'ranking.top'(att, msg) {
    if (msg.limit !== undefined && !isInt(msg.limit, 1, LIMITS.rankingTop)) fail('bad_request', 'limit');
    this.limitAccount(att, 'rankingAccount', null, 'reading the ranking too fast');
    const rows = this.host.sql.all(`SELECT r.account, r.rating, r.wins, r.losses, r.draws, a.name FROM ratings r
      LEFT JOIN accounts a ON a.account = r.account ORDER BY r.rating DESC, r.wins DESC, r.account LIMIT ?`, msg.limit ?? 10);
    return { players: rows.map((r) => ({ rank: this.rankOf(r.rating), name: this.displayName(r.account, r.name ?? ''),
      rating: r.rating, wins: r.wins, losses: r.losses, draws: r.draws, ...(r.account === att.account && { me: true }) })) };
  },

  'ranking.me'(att) {
    this.limitAccount(att, 'rankingAccount', null, 'reading the ranking too fast');
    const row = this.host.sql.get('SELECT rating, wins, losses, draws FROM ratings WHERE account = ?', att.account);
    if (!row) return { rating: RATING.start, wins: 0, losses: 0, draws: 0, rank: null };
    return { ...row, rank: this.rankOf(row.rating) };
  },

  // Why a connection to a peer failed or ended, from a fixed vocabulary: counted, never stored per player.
  'net.report'(att, msg) {
    const reasons = typeof msg.kind === 'string' && Object.hasOwn(NET_REASONS, msg.kind) ? NET_REASONS[msg.kind] : null;
    if (!reasons) fail('bad_request', 'kind');
    if (typeof msg.reason !== 'string' || !reasons.includes(msg.reason)) fail('bad_request', 'reason');
    this.limitAccount(att, 'netReportAccount', 'net_report_limited', 'reporting too fast');
    this.tally('net', `${msg.kind}.${msg.reason}`);
    return {};
  },

  // Room chat: never stored, never held for a seat in its grace period.
  chat(att, msg) {
    if (!att.room) fail('not_found', 'not in a room');
    const bucket = takeToken(att.rc, BUCKETS.chat, this.host.now());
    if (!bucket) fail('limit', 'slow down');
    att.rc = bucket;
    const text = cleanText(msg.text, LIMITS.chatChars);
    if (!text) fail('bad_request', 'empty');
    const roomId = att.room;
    const event = { ev: 'chat', room: String(roomId), member: att.member, account: att.account, name: att.name, text };
    this.later(() => this.toRoom(roomId, event, 0, false));
    return {};
  },

  'presence.set'(att, msg) {
    const data = hexBytes(msg.data ?? '', LIMITS.presenceDataBytes);
    const status = hexBytes(msg.status ?? '', LIMITS.presenceStatusBytes);
    att.pdata = data || undefined;
    att.pstatus = data && status ? status : undefined;
    return {};
  },

  'presence.game'(att, msg) {
    if (att.client !== 'game' || !att.presence) fail('not_in_game');
    if (!GAME_STATES.has(msg.state)) fail('bad_request', 'state');
    const changed = this.gameActivity(att) !== msg.state;
    att.activity = msg.state;
    att.activity_until = this.host.now() + LIMITS.gamePresenceMs;
    if (changed) this.later(() => this.notifyFriends(att.account, { ev: 'friend.status', account: att.account,
      in_game: true, activity: msg.state }));
    return {};
  },

  'friends.list'(att) {
    return { friends: this.friendsOf(att.account).map((f) => this.friendView(f, att)) };
  },

  'friends.requests'(att) {
    this.expireRequests();
    const named = (rows, key) => rows.map((r) => {
      const name = this.accountRow(r[key])?.name ?? '';
      return { account: r[key], name, ...this.shownAs(r[key], name), ms: r.ms };
    });
    return {
      incoming: named(this.host.sql.all('SELECT sender, ms FROM friend_requests WHERE target = ? ORDER BY ms', att.account), 'sender'),
      outgoing: named(this.host.sql.all('SELECT target, ms FROM friend_requests WHERE sender = ? ORDER BY ms', att.account), 'target'),
    };
  },

  'friends.add'(att, msg) {
    const target = msg.player !== undefined ? this.lobbyTarget(att, msg.player) : this.accountByCode(msg.code);
    if (target.account === att.account) fail('bad_request', 'own code');
    const result = { account: target.account, name: target.name, ...this.shownAs(target.account, target.name) };
    if (this.areFriends(att.account, target.account)) return { ...result, state: 'friends' };
    this.expireRequests();
    if (this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', target.account, att.account)) {
      this.requireFriendRoom(att.account, target.account);
      this.limitWrite(att, 'friend');
      this.makeFriends(att.account, target.account);
      this.notifyAccount(target.account, { ev: 'friend.added', friend: this.friendView(att.account, { game: att.game }) });
      return { ...result, state: 'friends' };
    }
    if (this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', att.account, target.account)) {
      return { ...result, state: 'pending' };
    }
    const outgoing = this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests WHERE sender = ?', att.account).n;
    const incoming = this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests WHERE target = ?', target.account).n;
    if (outgoing >= LIMITS.pendingOut || incoming >= LIMITS.pendingIn) fail('limit', 'too many pending requests');
    this.requireFriendRoom(att.account, target.account);
    this.limitWrite(att, 'friend');
    this.host.sql.run('INSERT INTO friend_requests (sender, target, ms) VALUES (?, ?, ?)', att.account, target.account, this.host.now());
    this.tally('activity', 'friend_requests');
    this.notifyAccount(target.account, { ev: 'friend.request', account: att.account, name: att.name });
    return { ...result, state: 'pending' };
  },

  'friends.accept'(att, msg) {
    const sender = decimalId(msg.account);
    this.expireRequests();
    if (!this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', sender, att.account)) fail('not_found');
    this.requireFriendRoom(att.account, sender);
    this.limitWrite(att, 'friend');
    this.makeFriends(att.account, sender);
    this.notifyAccount(sender, { ev: 'friend.added', friend: this.friendView(att.account, { game: att.game }) });
    return { friend: this.friendView(sender, att) };
  },

  'friends.decline'(att, msg) {
    const other = msg.player !== undefined ? this.lobbyTarget(att, msg.player).account : decimalId(msg.account);
    const before = this.host.sql.get(`SELECT COUNT(*) AS n FROM friend_requests WHERE (sender = ? AND target = ?)
      OR (sender = ? AND target = ?)`, other, att.account, att.account, other).n;
    if (!before) fail('not_found');
    this.limitWrite(att, 'friend');
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', other,
      att.account, att.account, other);
    return {};
  },

  'friends.remove'(att, msg) {
    const other = decimalId(msg.account);
    const were = this.areFriends(att.account, other);
    const pending = this.host.sql.get(`SELECT 1 AS x FROM friend_requests WHERE (sender = ? AND target = ?)
      OR (sender = ? AND target = ?)`, other, att.account, att.account, other);
    if (!were && !pending) return {};
    this.limitWrite(att, 'friend');
    this.host.sql.run('DELETE FROM friends WHERE (account = ? AND friend = ?) OR (account = ? AND friend = ?)', att.account,
      other, other, att.account);
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', other,
      att.account, att.account, other);
    if (were) this.notifyAccount(other, { ev: 'friend.removed', account: att.account });
    return {};
  },

  // Opt-in only. The name and the account are the session's: nothing in the request can set them.
  'lobby.publish'(att, msg) {
    if (typeof msg.visible !== 'boolean') fail('bad_request', 'visible');
    if (!msg.visible) {
      this.hideFromLobby(att.account);
      return { visible: false };
    }
    if (att.lobby) return { visible: true };
    if (!att.presence) fail('not_found', 'no presence');
    if (!LOBBY_NAME.test(att.name)) fail('bad_request', 'name');
    this.limitLobbyPublish(att);
    this.showInLobby(att, this.host.now());
    return { visible: true };
  },

  // Only those listed may read the list. `rev` is what the client holds: an unchanged list is not sent again.
  'lobby.list'(att, msg) {
    if (msg.rev !== undefined && (typeof msg.rev !== 'string' || !LOBBY_REV.test(msg.rev))) fail('bad_request', 'rev');
    if (!att.lobby) fail('not_visible');
    this.limitLobbyList(att);
    const others = this.lobbyEntries().filter((e) => e.att.account !== att.account);
    const relation = this.lobbyRelations(att.account);
    // Ranked before the cap, so a request waiting for an answer is never the row left out.
    const ranked = others.map((e) => ({ e, state: relation(e.att.account) }));
    ranked.sort((a, b) => LOBBY_RANK[a.state] - LOBBY_RANK[b.state]);
    const players = ranked.slice(0, LIMITS.lobbyPlayers).map(({ e, state }) => ({ player: e.att.lobby.player,
      name: this.displayName(e.att.account, e.att.name), version: LOBBY_VERSION.test(e.att.version) ? e.att.version : '', state,
      compat: e.att.compat ?? '', online_protocol: e.att.online_protocol ?? 0, platform: e.att.platform ?? '' }));
    const rev = sha256Hex(JSON.stringify(players)).slice(0, 16);
    return rev === msg.rev ? { rev, total: others.length, unchanged: true } : { rev, total: others.length, players };
  },

  // The launcher's Public Lobby rooms: what the game's own search would find, for this client's compatibility key. A row
  // names the host as shown to others and what the room says about itself; never an address, a room key or a code.
  'rooms.list'(att, msg) {
    if (msg.rev !== undefined && (typeof msg.rev !== 'string' || !LOBBY_REV.test(msg.rev))) fail('bad_request', 'rev');
    this.limitRoomList(att);
    const rows = this.host.sql.all('SELECT * FROM rooms WHERE game = ? AND private = 0 ORDER BY id DESC', att.game);
    const rooms = [];
    let incompatible = 0;
    let total = 0;
    for (const room of rows) {
      if (!publicRoom(room)) continue;
      const members = this.memberRows(room.id);
      if (!members.length) continue;
      if (!att.build || !compatible(att, room)) {
        incompatible++;
        continue;
      }
      total++;
      if (rooms.length >= LIMITS.roomList) continue;
      const owner = members.find((m) => m.member === room.owner) ?? members[0];
      const mode = this.activeMatch(room.id)?.mode || room.mode;
      rooms.push({ host: this.displayName(owner.account, owner.name), players: members.length, slots: room.slots,
        joinable: members.length + this.reservedSeats(room.id, att.account) < room.slots && !(room.flags & FLAG_CLOSED), ints: JSON.parse(room.ints),
        version: LOBBY_VERSION.test(owner.version) ? owner.version : '', dlc: owner.dlc === 1,
        minutes: Math.floor((this.host.now() - room.created) / 60000), ...(mode && { mode }) });
    }
    const rev = sha256Hex(JSON.stringify(rooms)).slice(0, 16);
    const stats = this.publicStats();
    return rev === msg.rev ? { rev, total, incompatible, stats, unchanged: true } : { rev, total, incompatible, stats, rooms };
  },
};
