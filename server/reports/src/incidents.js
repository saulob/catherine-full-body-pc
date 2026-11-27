// Bug reports sent from the launcher's Bug Report page. A report holds only the fields below, all of them shown to the
// player first; where it came from stays apart, in a quota whose keys are salted hashes and whose rows are gone after a
// day. A report's receipt is stored only as a salted hash.
import { digestsMatch, sha256, sha256Hex, toHex } from './sha256.js';

export const INCIDENT = {
  requestChars: 160 * 1024,
  descriptionChars: 500,
  logBytes: 64 * 1024,
  metadataChars: 64,
  previewChars: 140,
  perAddressPerHour: 2,
  perAddressPerDay: 10,
  perDay: 300,
  kept: 500,
  messageChars: 500,
  statusBatch: 50,
  statusKept: 5000,
  requestKeptMs: 24 * 3600 * 1000,
  dumpBytes: 8 * 1024 * 1024,
  dumpMinBytes: 32,
  dumpChunkBytes: 64 * 1024,
  dumpsKept: 100,
  dumpPendingMs: 24 * 3600 * 1000,
};

// A binary request with crash dump bytes: "DI", version, type, the report, its receipt, the offset, then the bytes.
export const DUMP_FRAME = { magic: [0x44, 0x49], version: 2, chunk: 1, ticketBytes: 10, receiptBytes: 64, headerBytes: 86 };
const MINIDUMP_MAGIC = [0x4d, 0x44, 0x4d, 0x50];

export const INCIDENT_STATUSES = ['new', 'investigating', 'awaiting_player_test', 'fixed', 'cannot_reproduce', 'duplicate', 'closed'];
export const AWAITING_TEST = 'awaiting_player_test';
export const TEST_RESULTS = ['fixed', 'not_fixed'];

const HOUR_MS = 3600 * 1000;
const DAY_MS = 24 * HOUR_MS;
const ENVELOPE = new Set(['op', 'proto']);
const LOG_FILE = /^catherine_full_body_[0-9]{3,10}\.log$/;
const DUMP_KEYS = new Set(['dump_file', 'dump_bytes', 'dump_sha256']);
const VERSION = /^[0-9A-Za-z][0-9A-Za-z.+-]{0,31}$/;
const TITLE_ID = /^(?:[A-Z]{4}[0-9]{5})?$/;
const TICKET = /^CFB-[A-HJ-NP-Z2-9]{6}$/;
const RECEIPT = /^[0-9a-f]{64}$/;
const REQUEST_ID = /^[0-9a-f]{32}$/;
const SHA256 = /^[0-9a-f]{64}$/;
const STATUS_FIELDS = new Set(['status', 'fixed_version', 'player_message']);
const FEEDBACK_FIELDS = new Set(['ticket', 'receipt', 'revision', 'result', 'launcher_version', 'game_build']);
export const TICKET_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

export const isTicket = (text) => typeof text === 'string' && TICKET.test(text);
export const isReceipt = (text) => typeof text === 'string' && RECEIPT.test(text);

// Built from validated names only, so nothing the client sent beyond them reaches a header.
export function logDownloadName(incident) {
  if (!isTicket(incident.ticket)) return 'catherine-full-body-report.log';
  return LOG_FILE.test(incident.log_file) ? `${incident.ticket}-${incident.log_file}` : `${incident.ticket}.log`;
}

// The crash handler names a log's dumps after it: the log's own name, or _2 to _19 when that name was taken.
export function dumpNamesOf(logFile) {
  const stem = logFile.slice(0, -4);
  const names = [`${stem}.dmp`];
  for (let attempt = 2; attempt < 20; attempt++) names.push(`${stem}_${attempt}.dmp`);
  return names;
}

export function dumpDownloadName(incident, file) {
  if (!isTicket(incident.ticket)) return 'catherine-full-body-report.dmp';
  return LOG_FILE.test(incident.log_file) && dumpNamesOf(incident.log_file).includes(file) ? `${incident.ticket}-${file}` : `${incident.ticket}.dmp`;
}

export const isMinidump = (bytes) => bytes.length >= MINIDUMP_MAGIC.length && MINIDUMP_MAGIC.every((b, i) => bytes[i] === b);

const utf8Bytes = (text) => new TextEncoder().encode(text).length;

// What the launcher's filter leaves in text: line feeds and tabs, no other control characters, no carriage returns.
// eslint-disable-next-line no-control-regex
const HAS_FORBIDDEN = /[\u0000-\u0008\u000b-\u001f\u007f-\u009f]/;
// eslint-disable-next-line no-control-regex
const HAS_CONTROL = /[\u0000-\u001f\u007f-\u009f]/;

class Refusal extends Error {
  constructor(code, detail) {
    super(detail);
    this.code = code;
  }
}

// Fields are stored as received or refused, never rewritten, so the stored report is the one the player previewed.
function text(msg, field, maxChars) {
  const value = msg[field];
  if (typeof value !== 'string' || HAS_CONTROL.test(value) || value !== value.trim()) throw new Refusal('bad_request', field);
  if (Array.from(value).length > maxChars) throw new Refusal('too_large', field);
  return value;
}

function description(msg) {
  const value = msg.description;
  if (typeof value !== 'string' || HAS_FORBIDDEN.test(value) || value.includes('\r')) throw new Refusal('bad_request', 'description');
  if (!value.trim()) throw new Refusal('bad_request', 'empty description');
  if (Array.from(value).length > INCIDENT.descriptionChars) throw new Refusal('too_large', 'description');
  return value;
}

function logText(msg) {
  const value = msg.log_text;
  if (typeof value !== 'string') throw new Refusal('bad_request', 'log_text');
  if (utf8Bytes(value) > INCIDENT.logBytes) throw new Refusal('too_large', 'log_text');
  if (HAS_FORBIDDEN.test(value) || value.includes('\r')) throw new Refusal('bad_request', 'log_text');
  if (!value.trim()) throw new Refusal('bad_request', 'empty log');
  return value;
}

function matching(msg, field, pattern) {
  const value = text(msg, field, INCIDENT.metadataChars);
  if (!pattern.test(value)) throw new Refusal('bad_request', field);
  return value;
}

function yesNo(msg, field) {
  if (msg[field] !== 'yes' && msg[field] !== 'no') throw new Refusal('bad_request', field);
  return msg[field];
}

const READERS = {
  description,
  launcher_version: (msg) => matching(msg, 'launcher_version', VERSION),
  game_build: (msg) => text(msg, 'game_build', INCIDENT.metadataChars),
  game_version: (msg) => text(msg, 'game_version', INCIDENT.metadataChars),
  title_id: (msg) => matching(msg, 'title_id', TITLE_ID),
  operating_system: (msg) => matching(msg, 'operating_system', /./),
  log_file: (msg) => matching(msg, 'log_file', LOG_FILE),
  log_clipped: (msg) => yesNo(msg, 'log_clipped'),
  log_text: logText,
};
export const INCIDENT_FIELDS = Object.keys(READERS);

// The announced crash dump of a report, or null for a report without one. Its name must be one of the selected log's.
function readDump(msg, logFile) {
  const given = [...DUMP_KEYS].filter((key) => Object.hasOwn(msg, key));
  if (given.length === 0) return null;
  if (given.length !== DUMP_KEYS.size) throw new Refusal('bad_request', 'dump_file, dump_bytes and dump_sha256 go together');
  if (typeof msg.dump_file !== 'string' || !dumpNamesOf(logFile).includes(msg.dump_file)) throw new Refusal('bad_request', 'dump_file');
  const bytes = msg.dump_bytes;
  if (!Number.isInteger(bytes) || bytes < INCIDENT.dumpMinBytes) throw new Refusal('bad_request', 'dump_bytes');
  if (bytes > INCIDENT.dumpBytes) throw new Refusal('too_large', 'dump_bytes');
  if (typeof msg.dump_sha256 !== 'string' || !SHA256.test(msg.dump_sha256)) throw new Refusal('bad_request', 'dump_sha256');
  return { file: msg.dump_file, bytes, sha256: msg.dump_sha256 };
}

// The stored fields of a request, or { code, detail } for the answer. Nothing here trusts a size the client states, and
// a field the page could not have shown is refused rather than dropped.
export function readIncident(msg) {
  for (const key of Object.keys(msg)) {
    if (!ENVELOPE.has(key) && key !== 'request_id' && !DUMP_KEYS.has(key) && !Object.hasOwn(READERS, key)) {
      return { code: 'bad_request', detail: key };
    }
  }
  if (typeof msg.request_id !== 'string' || !REQUEST_ID.test(msg.request_id)) return { code: 'bad_request', detail: 'request_id' };
  try {
    const incident = {};
    for (const [field, read] of Object.entries(READERS)) incident[field] = read(msg);
    return { incident, dump: readDump(msg, incident.log_file), requestId: msg.request_id };
  } catch (error) {
    if (error instanceof Refusal) return { code: error.code, detail: error.message };
    throw error;
  }
}

// What a repeated request is compared by: the same request id with other contents is refused.
export function incidentDigest(incident, dump) {
  return sha256Hex(JSON.stringify([...INCIDENT_FIELDS.map((field) => incident[field]), dump?.file ?? '', dump?.bytes ?? 0, dump?.sha256 ?? '']));
}

// One report's receipt from a request, or null. Nothing here says whether the report exists.
export function readClaim(entry) {
  if (entry === null || typeof entry !== 'object' || Array.isArray(entry)) return null;
  const { ticket, receipt } = entry;
  return isTicket(ticket) && isReceipt(receipt) ? { ticket, receipt } : null;
}

export function readSingleClaim(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && key !== 'ticket' && key !== 'receipt')) return null;
  return readClaim(msg);
}

// The claims of an `incident.status` request, or null when it is malformed or too long.
export function readClaims(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && key !== 'reports')) return null;
  const { reports } = msg;
  if (!Array.isArray(reports) || reports.length > INCIDENT.statusBatch) return null;
  const claims = reports.map(readClaim);
  return claims.includes(null) ? null : claims;
}

// An admin's change: { change } or { detail }. A fixed version exists only on a Fixed report.
export function readStatusChange(body) {
  if (body === null || typeof body !== 'object' || Array.isArray(body)) return { detail: 'body' };
  for (const key of Object.keys(body)) if (!STATUS_FIELDS.has(key)) return { detail: key };
  const { status, fixed_version: version = '', player_message: message = '' } = body;
  if (!INCIDENT_STATUSES.includes(status)) return { detail: 'status' };
  if (typeof version !== 'string' || (version && (status !== 'fixed' || !VERSION.test(version)))) return { detail: 'fixed_version' };
  if (typeof message !== 'string' || HAS_FORBIDDEN.test(message) || message.includes('\r')) return { detail: 'player_message' };
  if (Array.from(message).length > INCIDENT.messageChars) return { detail: 'player_message' };
  return { change: { status, fixed_version: version, player_message: message.trim() } };
}

// { feedback } or { detail }. The revision is checked against the open request by IncidentDesk.answer.
export function readFeedback(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && !FEEDBACK_FIELDS.has(key))) return { detail: 'fields' };
  const claim = readClaim(msg);
  if (!claim) return { detail: 'receipt' };
  if (!Number.isSafeInteger(msg.revision) || msg.revision <= 0) return { detail: 'revision' };
  if (!TEST_RESULTS.includes(msg.result)) return { detail: 'result' };
  const launcher = msg.launcher_version ?? '';
  if (typeof launcher !== 'string' || (launcher && !VERSION.test(launcher))) return { detail: 'launcher_version' };
  const build = msg.game_build ?? '';
  if (typeof build !== 'string' || HAS_CONTROL.test(build) || build !== build.trim() || Array.from(build).length > INCIDENT.metadataChars) {
    return { detail: 'game_build' };
  }
  return { feedback: { claim, revision: msg.revision, result: msg.result, launcher_version: launcher, game_build: build } };
}

// '' when no test request is open, else pending, fixed or not_fixed: the same value as feedbackOf.
const LIST_COLUMNS = `incidents.ticket AS ticket, ms, launcher_version, game_build, game_version, title_id, operating_system, log_file,
  substr(description, 1, ${INCIDENT.previewChars}) AS preview, COALESCE(t.status, 'new') AS status,
  COALESCE(t.status_ms, ms) AS status_updated_at,
  CASE WHEN t.status = '${AWAITING_TEST}' THEN CASE WHEN t.feedback_revision = t.status_ms THEN t.feedback ELSE 'pending' END
  ELSE '' END AS player_feedback,
  COALESCE((SELECT CASE complete WHEN 1 THEN 'stored' ELSE 'uploading' END FROM incident_dumps d
    WHERE d.ticket = incidents.ticket), 'none') AS dump_status`;

// An answer belongs to the status time it was given for, so a newer request reads as pending and the old answer stays stored.
const feedbackOf = (row) => {
  if (row.status !== AWAITING_TEST) return '';
  return row.feedback_revision === row.status_ms ? row.feedback : 'pending';
};

const feedbackDetails = (row) => {
  const answer = feedbackOf(row);
  if (answer !== 'fixed' && answer !== 'not_fixed') return {};
  return {
    player_feedback_at: row.feedback_ms,
    player_feedback_launcher_version: row.feedback_launcher_version,
    player_feedback_game_build: row.feedback_game_build,
  };
};

const statusOf = (row) => ({
  status: row.status,
  status_updated_at: row.status_ms,
  fixed_version: row.status === 'fixed' ? row.fixed_version : '',
  player_message: row.player_message,
  player_feedback: feedbackOf(row),
  feedback_request_revision: row.status === AWAITING_TEST ? row.status_ms : 0,
  ...feedbackDetails(row),
});

// Columns added after the first release of a table: older rows read their defaults, so no reset is ever needed.
const TRACKING_COLUMNS = [
  ['feedback', `TEXT NOT NULL DEFAULT 'pending'`],
  ['feedback_revision', 'INTEGER NOT NULL DEFAULT 0'],
  ['feedback_ms', 'INTEGER NOT NULL DEFAULT 0'],
  ['feedback_launcher_version', `TEXT NOT NULL DEFAULT ''`],
  ['feedback_game_build', `TEXT NOT NULL DEFAULT ''`],
];

function xorHex(a, b) {
  let out = '';
  for (let i = 0; i < a.length; i += 2) out += (parseInt(a.slice(i, i + 2), 16) ^ parseInt(b.slice(i, i + 2), 16)).toString(16).padStart(2, '0');
  return out;
}

function sameBytes(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

// The report store. `sql`: { all, get, run, transaction } over the Durable Object's SQLite.
export class IncidentDesk {
  constructor(sql, salt) {
    this.sql = sql;
    this.salt = salt;
    sql.run(`CREATE TABLE IF NOT EXISTS incidents (ticket TEXT PRIMARY KEY, ms INTEGER NOT NULL,
      launcher_version TEXT NOT NULL, game_build TEXT NOT NULL, game_version TEXT NOT NULL, title_id TEXT NOT NULL,
      operating_system TEXT NOT NULL, description TEXT NOT NULL, log_file TEXT NOT NULL, log_clipped TEXT NOT NULL,
      log_text TEXT NOT NULL)`);
    sql.run('CREATE TABLE IF NOT EXISTS incident_quota (address_key TEXT NOT NULL, ms INTEGER NOT NULL)');
    sql.run(`CREATE TABLE IF NOT EXISTS incident_tracking (ticket TEXT PRIMARY KEY, receipt_hash TEXT NOT NULL,
      submitted_ms INTEGER NOT NULL, status TEXT NOT NULL, status_ms INTEGER NOT NULL, fixed_version TEXT NOT NULL,
      player_message TEXT NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_requests (request_key TEXT PRIMARY KEY, ticket TEXT NOT NULL,
      digest TEXT NOT NULL, sealed_receipt TEXT NOT NULL, ms INTEGER NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_dumps (ticket TEXT PRIMARY KEY, file TEXT NOT NULL, bytes INTEGER NOT NULL,
      sha256 TEXT NOT NULL, complete INTEGER NOT NULL, ms INTEGER NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_dump_chunks (ticket TEXT NOT NULL, pos INTEGER NOT NULL, data BLOB NOT NULL,
      PRIMARY KEY (ticket, pos))`);
    const have = new Set(sql.all('PRAGMA table_info(incident_tracking)').map((c) => c.name));
    for (const [column, type] of TRACKING_COLUMNS) {
      if (!have.has(column)) sql.run(`ALTER TABLE incident_tracking ADD COLUMN ${column} ${type}`);
    }
    const requestColumns = new Set(sql.all('PRAGMA table_info(incident_requests)').map((c) => c.name));
    if (!requestColumns.has('gone')) sql.run('ALTER TABLE incident_requests ADD COLUMN gone INTEGER NOT NULL DEFAULT 0');
  }

  key(kind, value) {
    return sha256Hex(`${this.salt}|${kind}|${value}`).slice(0, 32);
  }

  // The answer code that refuses a report now, or null. The windows roll: a report leaves them one hour and one day after
  // it was accepted. The address comes first, shortest window first, because that is the one to wait for.
  refusal(address, now) {
    this.sql.run('DELETE FROM incident_quota WHERE ms <= ?', now - DAY_MS);
    const addressKey = this.key('address', address);
    const used = this.sql.get(`SELECT COUNT(*) AS everyone, COALESCE(SUM(address_key = ?), 0) AS address_day,
      COALESCE(SUM(address_key = ? AND ms > ?), 0) AS address_hour FROM incident_quota`, addressKey, addressKey, now - HOUR_MS);
    if (used.address_hour >= INCIDENT.perAddressPerHour) return 'incident_hourly_limit';
    if (used.address_day >= INCIDENT.perAddressPerDay) return 'incident_daily_limit';
    if (used.everyone >= INCIDENT.perDay) return 'limit';
    return null;
  }

  // The earlier answer to a request sent again, { conflict } for the same id with other contents, or null.
  replay(requestId, digest, now) {
    this.sql.run('DELETE FROM incident_requests WHERE ms <= ?', now - INCIDENT.requestKeptMs);
    const row = this.sql.get('SELECT * FROM incident_requests WHERE request_key = ?', this.key('request', requestId));
    if (!row) return null;
    if (!digestsMatch(row.digest, digest)) return { conflict: true };
    const stored = !row.gone && this.get(row.ticket);
    if (!stored) {
      this.bury(row.ticket);
      return { gone: true };
    }
    const dump = this.dump(row.ticket);
    return { ticket: row.ticket, receipt: xorHex(row.sealed_receipt, this.seal(requestId)), submitted_at: stored.ms, dump };
  }

  // The receipt can be given again only to whoever holds the request id: the stored value is useless without it.
  seal(requestId) {
    return sha256Hex(`${this.salt}|seal|${requestId}`);
  }

  file(incident, ticket, receipt, requestId, digest, address, now, dump = null) {
    this.sql.run(`INSERT INTO incidents (ticket, ms, launcher_version, game_build, game_version, title_id, operating_system,
      description, log_file, log_clipped, log_text) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, ticket, now, incident.launcher_version,
    incident.game_build, incident.game_version, incident.title_id, incident.operating_system, incident.description, incident.log_file,
    incident.log_clipped, incident.log_text);
    this.sql.run('INSERT INTO incident_quota (address_key, ms) VALUES (?, ?)', this.key('address', address), now);
    this.sql.run('INSERT INTO incident_requests (request_key, ticket, digest, sealed_receipt, ms) VALUES (?, ?, ?, ?, ?)',
      this.key('request', requestId), ticket, digest, xorHex(receipt, this.seal(requestId)), now);
    this.sql.run(`DELETE FROM incidents WHERE rowid IN
      (SELECT rowid FROM incidents ORDER BY ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.kept);
    this.sql.run(`UPDATE incident_requests SET gone = 1, ticket = '', sealed_receipt = ''
      WHERE gone = 0 AND ticket NOT IN (SELECT ticket FROM incidents)`);
    if (dump) {
      this.sql.run('INSERT INTO incident_dumps (ticket, file, bytes, sha256, complete, ms) VALUES (?, ?, ?, ?, 0, ?)', ticket, dump.file,
        dump.bytes, dump.sha256, now);
    }
    this.track(ticket, receipt, now);
    this.trimDumps(now);
  }

  // A dump lives with its report, only the newest finished ones are kept, and an upload nobody finished goes after a day.
  trimDumps(now) {
    this.sql.run('DELETE FROM incident_dumps WHERE complete = 0 AND ms <= ?', now - INCIDENT.dumpPendingMs);
    this.sql.run('DELETE FROM incident_dumps WHERE ticket NOT IN (SELECT ticket FROM incidents)');
    this.sql.run(`DELETE FROM incident_dumps WHERE rowid IN
      (SELECT rowid FROM incident_dumps WHERE complete = 1 ORDER BY ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.dumpsKept);
    this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket NOT IN (SELECT ticket FROM incident_dumps)');
  }

  dump(ticket) {
    return this.sql.get('SELECT * FROM incident_dumps WHERE ticket = ?', ticket) ?? null;
  }

  dumpStored(ticket) {
    return this.sql.get('SELECT COALESCE(MAX(pos + LENGTH(data)), 0) AS n FROM incident_dump_chunks WHERE ticket = ?', ticket).n;
  }

  dumpChunk(ticket, pos) {
    const row = this.sql.get('SELECT data FROM incident_dump_chunks WHERE ticket = ? AND pos = ?', ticket, pos);
    return row ? new Uint8Array(row.data) : null;
  }

  // One chunk of an announced dump. Chunks sit at whole multiples of the chunk size, each as long as it can be, so a chunk
  // sent again is compared byte for byte: the same bytes are accepted again, other bytes are a conflict.
  storeChunk(dump, offset, data) {
    const chunk = INCIDENT.dumpChunkBytes;
    if (!Number.isSafeInteger(offset) || offset < 0 || offset % chunk !== 0 || offset >= dump.bytes) return { code: 'bad_offset' };
    if (data.length !== Math.min(chunk, dump.bytes - offset)) return { code: 'bad_chunk' };
    if (dump.complete) {
      const content = this.dumpChunk(dump.ticket, offset);
      return content && sameBytes(content, data) ? { stored: dump.bytes, complete: true } : { code: 'conflict' };
    }
    const stored = this.dumpStored(dump.ticket);
    if (offset > stored) return { code: 'bad_offset', stored };
    if (offset < stored) {
      const content = this.dumpChunk(dump.ticket, offset);
      return content && sameBytes(content, data) ? { stored, complete: false } : { code: 'conflict', stored };
    }
    if (offset === 0 && !isMinidump(data)) return { code: 'not_minidump', stored };
    this.sql.run('INSERT INTO incident_dump_chunks (ticket, pos, data) VALUES (?, ?, ?)', dump.ticket, offset, data);
    return { stored: stored + data.length, complete: false };
  }

  dumpBytes(ticket, bytes) {
    const out = new Uint8Array(bytes);
    let at = 0;
    for (const chunk of this.sql.all('SELECT data FROM incident_dump_chunks WHERE ticket = ? ORDER BY pos', ticket)) {
      const data = new Uint8Array(chunk.data);
      if (at + data.length > bytes) return null;
      out.set(data, at);
      at += data.length;
    }
    return at === bytes ? out : null;
  }

  // { complete } once exactly the announced bytes arrived, begin like a minidump and hash to the announced SHA-256. Bytes
  // that do not are dropped, so a completed dump is never anything but what was announced.
  completeDump(ticket, now) {
    const dump = this.dump(ticket);
    if (!dump) return { code: 'not_found' };
    if (dump.complete) return { complete: true };
    const stored = this.dumpStored(ticket);
    if (stored !== dump.bytes) return { code: 'dump_incomplete', stored };
    const bytes = this.dumpBytes(ticket, dump.bytes);
    if (!bytes || !isMinidump(bytes) || !digestsMatch(toHex(sha256(bytes)), dump.sha256)) {
      this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket = ?', ticket);
      return { code: 'dump_mismatch', stored: 0 };
    }
    this.sql.run('UPDATE incident_dumps SET complete = 1 WHERE ticket = ?', ticket);
    this.trimDumps(now);
    return { complete: true };
  }

  // The stored bytes of a finished upload, or null.
  dumpContent(ticket) {
    const dump = this.dump(ticket);
    return dump?.complete ? this.dumpBytes(ticket, dump.bytes) : null;
  }

  dumpSummary(ticket) {
    const dump = this.dump(ticket);
    return {
      dump_status: dump ? (dump.complete ? 'stored' : 'uploading') : 'none',
      dump_file: dump?.file ?? '',
      dump_bytes: dump?.bytes ?? 0,
      dump_sha256: dump?.sha256 ?? '',
      dump_stored: dump ? (dump.complete ? dump.bytes : this.dumpStored(ticket)) : 0,
    };
  }

  receiptHash(receipt) {
    return sha256Hex(`${this.salt}|receipt|${receipt}`);
  }

  // A status outlives the log it came with, so its table has a longer limit of its own.
  track(ticket, receipt, now) {
    this.sql.run(`INSERT INTO incident_tracking (ticket, receipt_hash, submitted_ms, status, status_ms, fixed_version, player_message)
      VALUES (?, ?, ?, 'new', ?, '', '')`, ticket, this.receiptHash(receipt), now, now);
    this.sql.run(`DELETE FROM incident_tracking WHERE rowid IN
      (SELECT rowid FROM incident_tracking ORDER BY submitted_ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.statusKept);
  }

  // Every claim costs the same hash, so a wrong receipt and an unknown ticket cannot be told apart.
  claimed({ ticket, receipt }) {
    const hash = this.receiptHash(receipt);
    const row = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', ticket);
    return row && digestsMatch(row.receipt_hash, hash) ? row : null;
  }

  // What the launcher may know of the claimed reports; a claim that fails is left out.
  statuses(claims) {
    return claims.map((claim) => this.claimed(claim)).filter(Boolean).map((row) => ({
      ticket: row.ticket,
      status: row.status,
      status_updated_at: row.status_ms,
      ...(row.status === 'fixed' && row.fixed_version ? { fixed_version: row.fixed_version } : {}),
      ...(row.player_message ? { player_message: row.player_message } : {}),
      ...this.testState(row),
    }));
  }

  testState(row) {
    if (row.status !== AWAITING_TEST) return {};
    const feedback = feedbackOf(row);
    return { test_feedback: feedback, ...(feedback === 'pending' ? {} : { test_feedback_at: row.feedback_ms }) };
  }

  // The first answer to a request is final: the same answer again changes nothing, another one is refused.
  answer({ claim, revision, result, launcher_version: launcher, game_build: build }, now) {
    const row = this.claimed(claim);
    if (!row) return { code: 'not_found' };
    if (row.status !== AWAITING_TEST || row.status_ms !== revision) return { code: 'stale_request' };
    const given = feedbackOf(row);
    if (given !== result) {
      if (given !== 'pending') return { code: 'already_answered', state: { ticket: row.ticket, revision, ...this.testState(row) } };
      this.sql.run(`UPDATE incident_tracking SET feedback = ?, feedback_revision = ?, feedback_ms = ?, feedback_launcher_version = ?,
        feedback_game_build = ? WHERE ticket = ?`, result, revision, now, launcher, build, row.ticket);
    }
    const stored = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', row.ticket);
    return { state: { ticket: row.ticket, revision, ...this.testState(stored) } };
  }

  // The stored report for its owner, or null once its log is gone.
  report(claim) {
    const row = this.claimed(claim);
    const stored = row && this.get(row.ticket);
    if (!stored) return null;
    const { ms, ...report } = stored;
    const dump = this.dump(row.ticket);
    return { ...report, submitted_at: ms, ...(dump ? { dump_file: dump.file, dump_bytes: dump.bytes } : {}) };
  }

  status(ticket) {
    const row = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', ticket);
    if (row) return statusOf(row);
    const stored = this.sql.get('SELECT ms FROM incidents WHERE ticket = ?', ticket);
    return stored ? { status: 'new', status_updated_at: stored.ms, fixed_version: '', player_message: '', player_feedback: '',
      feedback_request_revision: 0 } : null;
  }

  // The status after the change, or null for an unknown report. A save that changes nothing keeps its time.
  setStatus(ticket, change, now) {
    const current = this.status(ticket);
    if (!current) return null;
    if (Object.keys(change).every((field) => current[field] === change[field])) return current;
    const submitted = this.sql.get('SELECT ms FROM incidents WHERE ticket = ?', ticket)?.ms ?? current.status_updated_at;
    // A test request is told apart by its time, so one saved in the same millisecond as the previous change still gets its own.
    const changedAt = change.status === AWAITING_TEST ? Math.max(now, current.status_updated_at + 1) : now;
    this.sql.run(`INSERT INTO incident_tracking (ticket, receipt_hash, submitted_ms, status, status_ms, fixed_version, player_message)
      VALUES (?, '', ?, ?, ?, ?, ?) ON CONFLICT(ticket) DO UPDATE SET status = excluded.status, status_ms = excluded.status_ms,
      fixed_version = excluded.fixed_version, player_message = excluded.player_message`, ticket, submitted, change.status, changedAt,
    change.fixed_version, change.player_message);
    return this.status(ticket);
  }

  // The whole report: its fields, log, status, receipt hash, feedback, request and crash dump. The quota rows stay: a
  // deleted report still counted when it was sent.
  remove(ticket) {
    return this.sql.transaction(() => {
      const existed = this.taken(ticket);
      this.sql.run('DELETE FROM incidents WHERE ticket = ?', ticket);
      this.sql.run('DELETE FROM incident_tracking WHERE ticket = ?', ticket);
      this.bury(ticket);
      this.sql.run('DELETE FROM incident_dumps WHERE ticket = ?', ticket);
      this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket = ?', ticket);
      return existed;
    });
  }

  // A request whose report is gone keeps only its hashed key and digest until its 24 hours end, so a launcher asking
  // again learns that, gets no receipt and never makes the report again.
  bury(ticket) {
    if (ticket) this.sql.run(`UPDATE incident_requests SET gone = 1, ticket = '', sealed_receipt = '' WHERE ticket = ?`, ticket);
  }

  taken(ticket) {
    return Boolean(this.sql.get(`SELECT 1 AS x FROM incidents WHERE ticket = ?
      UNION ALL SELECT 1 AS x FROM incident_tracking WHERE ticket = ?`, ticket, ticket));
  }

  list() {
    return {
      incidents: this.sql.all(`SELECT ${LIST_COLUMNS} FROM incidents LEFT JOIN incident_tracking t ON t.ticket = incidents.ticket
        ORDER BY ms DESC, incidents.rowid DESC`),
      kept: INCIDENT.kept,
    };
  }

  get(ticket) {
    return this.sql.get('SELECT * FROM incidents WHERE ticket = ?', ticket) ?? null;
  }
}
