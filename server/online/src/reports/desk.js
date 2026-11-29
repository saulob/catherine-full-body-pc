// The report desk: the launcher's operations (incident.*) over HTTPS, answered from the Durable Object's SQLite. Every
// request is handled without awaiting, so two requests never interleave between a read and a write.
import { DurableLimits, PROTECTION, RateLimiter, ipGroup } from './abuse.js';
import {
  DUMP_FRAME, INCIDENT, IncidentDesk, TICKET_ALPHABET, incidentDigest, readClaim, readClaims, readFeedback, readIncident,
  readSingleClaim,
} from './incidents.js';
import { toHex } from '../shared/sha256.js';

export const PROTOCOL = 1;
// Every answer names the service, so a launcher pointed at anything else refuses it.
export const SERVICE = 'cfb-online';
const OPS = ['incident.file', 'incident.status', 'incident.read', 'incident.feedback', 'incident.dump', 'incident.dump_end'];

class Failure extends Error {
  constructor(code, detail = '', extra = {}) {
    super(detail);
    this.code = code;
    this.extra = extra;
  }
}

const fail = (code, detail, extra) => {
  throw new Failure(code, detail, extra);
};

const isObject = (value) => value !== null && typeof value === 'object' && !Array.isArray(value);

// host: { sql: { all, get, run, transaction }, now(), randomBytes(n), log(text) }. options.limits false turns the
// per-address limits and the quota off (the local development server only); options.limitRows bounds the stored buckets.
export class ReportDesk {
  constructor(host, { limits = true, limitRows = PROTECTION.storedRows } = {}) {
    this.host = host;
    this.limits = limits;
    host.sql.run('CREATE TABLE IF NOT EXISTS desk_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)');
    if (!this.meta('salt')) this.setMeta('salt', toHex(host.randomBytes(16)));
    this.incidents = new IncidentDesk(host.sql, this.meta('salt'));
    this.guards = Object.fromEntries(Object.entries(PROTECTION).filter(([, spec]) => typeof spec === 'object')
      .map(([name, spec]) => [name, new RateLimiter(spec)]));
    this.durable = new DurableLimits(host.sql, this.meta('salt'), { rows: limitRows });
  }

  meta(key) {
    return this.host.sql.get('SELECT value FROM desk_meta WHERE key = ?', key)?.value ?? null;
  }

  setMeta(key, value) {
    this.host.sql.run('INSERT INTO desk_meta (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value', key, value);
  }

  // One JSON request; the answer always carries `code` and `proto`.
  call(text, address) {
    try {
      if (typeof text !== 'string' || text.length > INCIDENT.requestChars) fail('too_large');
      let msg;
      try {
        msg = JSON.parse(text);
      } catch {
        fail('bad_request', 'invalid JSON');
      }
      if (!isObject(msg) || typeof msg.op !== 'string') fail('bad_request', 'envelope');
      if (msg.proto !== undefined && msg.proto !== PROTOCOL) fail('unsupported_protocol', 'proto', { supported: PROTOCOL });
      if (!OPS.includes(msg.op)) fail('unsupported_operation', 'op');
      const group = ipGroup(address);
      const body = this[msg.op](msg, group) ?? {};
      return { code: 'ok', proto: PROTOCOL, service: SERVICE, ...body };
    } catch (error) {
      if (!(error instanceof Failure)) {
        this.host.log(`reports: internal error: ${error?.stack ?? error}`);
        return { code: 'internal', proto: PROTOCOL, service: SERVICE };
      }
      return { code: error.code, proto: PROTOCOL, service: SERVICE, ...(error.message ? { detail: error.message } : {}), ...error.extra };
    }
  }

  // One binary request: a chunk of a crash dump, bound to its report by the ticket and receipt inside the frame.
  chunk(bytes, address) {
    try {
      const group = ipGroup(address);
      this.limit('chunk', [['incidentChunkAll', 'all'], ['incidentChunkAddress', group]]);
      const frame = this.readFrame(bytes);
      const dump = this.ownDump(frame.claim);
      const stored = this.host.sql.transaction(() => this.incidents.storeChunk(dump, frame.offset, frame.data));
      if (stored.code) fail(stored.code, 'chunk', stored.stored === undefined ? {} : { stored: stored.stored });
      return { code: 'ok', proto: PROTOCOL, service: SERVICE, bytes: dump.bytes, stored: stored.stored, complete: stored.complete };
    } catch (error) {
      if (!(error instanceof Failure)) {
        this.host.log(`reports: internal error: ${error?.stack ?? error}`);
        return { code: 'internal', proto: PROTOCOL, service: SERVICE };
      }
      return { code: error.code, proto: PROTOCOL, service: SERVICE, ...(error.message ? { detail: error.message } : {}), ...error.extra };
    }
  }

  readFrame(bytes) {
    const H = DUMP_FRAME;
    if (!(bytes instanceof Uint8Array) || bytes.length <= H.headerBytes || bytes.length > H.headerBytes + INCIDENT.dumpChunkBytes) {
      fail('bad_request', 'frame size');
    }
    if (bytes[0] !== H.magic[0] || bytes[1] !== H.magic[1] || bytes[2] !== H.version || bytes[3] !== H.chunk) fail('bad_request', 'frame header');
    const ascii = (from, size) => String.fromCharCode(...bytes.subarray(from, from + size));
    const ticket = ascii(4, H.ticketBytes);
    const receipt = ascii(4 + H.ticketBytes, H.receiptBytes);
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const offset = view.getBigUint64(4 + H.ticketBytes + H.receiptBytes, true);
    const claim = readClaim({ ticket, receipt });
    if (!claim) fail('not_found');
    if (offset > BigInt(INCIDENT.dumpBytes)) fail('bad_offset', 'chunk');
    return { claim, offset: Number(offset), data: bytes.subarray(H.headerBytes) };
  }

  ownDump(claim) {
    if (!claim || this.incidents.claimed(claim) === null) fail('not_found');
    const dump = this.incidents.dump(claim.ticket);
    // An upload left unfinished past its day is gone even before the next trim removes its row.
    const expired = dump && !dump.complete && dump.ms <= this.host.now() - INCIDENT.dumpPendingMs;
    if (!dump || expired) fail('no_dump', 'no crash dump was announced for this report, or its upload expired');
    return dump;
  }

  // In memory, so a flood of refused attempts costs no SQL; the quota is counted in SQL because it has to outlive the
  // object's eviction.
  // The memory buckets refuse a flood without touching storage; the stored ones are what holds across restarts.
  limit(what, guards) {
    if (!this.limits) return;
    const now = this.host.now();
    if (!guards.every(([name, key]) => this.guards[name].allows(key, now))) fail('limit', `too many ${what} requests`);
    if (!this.durable.take(guards, now)) fail('limit', `too many ${what} requests`);
    for (const [name, key] of guards) this.guards[name].take(key, now);
  }

  newTicket() {
    let ticket;
    do {
      ticket = `CFB-${Array.from(this.host.randomBytes(6), (b) => TICKET_ALPHABET[b & 31]).join('')}`;
    } while (this.incidents.taken(ticket));
    return ticket;
  }

  filed(found, replayed) {
    return {
      ticket: found.ticket,
      receipt: found.receipt,
      submitted_at: found.submitted_at,
      ...(found.dump ? { dump: found.dump.complete ? 'stored' : 'expected', dump_chunk_bytes: INCIDENT.dumpChunkBytes } : {}),
      ...(replayed ? { replayed: true } : {}),
    };
  }

  // A report from the launcher's Bug Report page; only the /admin dashboard reads it back. The same request sent again
  // after a lost answer gets the same report, never a second one, and before any limit: it creates nothing. Only the
  // same request id with the same fields gets it, and only within the request's 24 hours.
  'incident.file'(msg, address) {
    const { incident, dump, online, requestId, code, detail } = readIncident(msg);
    if (!incident) {
      this.limit('report', [['incidentAll', 'all'], ['incidentAddress', address]]);
      fail(code, detail);
    }
    const now = this.host.now();
    const digest = incidentDigest(incident, dump, online);
    const repeated = this.host.sql.transaction(() => this.incidents.replay(requestId, digest, now));
    if (repeated) {
      this.limit('repeat', [['incidentLookupAll', 'all'], ['incidentRepeatAddress', address]]);
      if (repeated.conflict) fail('bad_request', 'request_id was used for another report');
      if (repeated.gone) fail('report_deleted', 'this report was deleted and is not made again');
      return this.filed(repeated, true);
    }
    this.limit('report', [['incidentAll', 'all'], ['incidentAddress', address]]);
    const result = this.host.sql.transaction(() => {
      const earlier = this.incidents.replay(requestId, digest, now);
      if (earlier?.conflict) return { conflict: true };
      if (earlier?.gone) return { gone: true };
      if (earlier) return { earlier };
      const limited = this.limits ? this.incidents.refusal(address, now) : null;
      if (limited) return { refusal: limited };
      const ticket = this.newTicket();
      const receipt = toHex(this.host.randomBytes(32));
      this.incidents.file(incident, ticket, receipt, requestId, digest, address, now, dump, online);
      return { filed: { ticket, receipt, submitted_at: now, dump: dump ? { complete: 0 } : null } };
    });
    if (result.conflict) fail('bad_request', 'request_id was used for another report');
    if (result.gone) fail('report_deleted', 'this report was deleted and is not made again');
    if (result.refusal) fail(result.refusal, 'report limit');
    return result.earlier ? this.filed(result.earlier, true) : this.filed(result.filed, false);
  }

  // Starts or resumes the upload of the dump a report announced: where the stored copy ends.
  'incident.dump'(msg, address) {
    this.limit('upload', [['incidentLookupAll', 'all'], ['incidentDumpAddress', address]]);
    const claim = readSingleClaim(msg);
    if (!claim) fail('bad_request', 'receipt');
    this.incidents.trimDumps(this.host.now());
    const dump = this.ownDump(claim);
    const stored = dump.complete ? dump.bytes : this.incidents.dumpStored(claim.ticket);
    return { bytes: dump.bytes, stored, complete: Boolean(dump.complete), chunk_bytes: INCIDENT.dumpChunkBytes };
  }

  'incident.dump_end'(msg, address) {
    this.limit('upload', [['incidentLookupAll', 'all'], ['incidentDumpAddress', address]]);
    const claim = readSingleClaim(msg);
    if (!claim) fail('bad_request', 'receipt');
    const dump = this.ownDump(claim);
    const done = this.host.sql.transaction(() => this.incidents.completeDump(claim.ticket, this.host.now()));
    if (!done.complete) fail(done.code, 'the dump is not complete', done.stored === undefined ? {} : { stored: done.stored });
    return { bytes: dump.bytes, stored: dump.bytes, complete: true };
  }

  // The launcher's My reports: what became of the reports it holds receipts for.
  'incident.status'(msg, address) {
    this.limit('lookup', [['incidentLookupAll', 'all'], ['incidentStatusAddress', address]]);
    const claims = readClaims(msg);
    if (!claims) fail('bad_request', 'reports');
    return { reports: this.incidents.statuses(claims) };
  }

  'incident.read'(msg, address) {
    this.limit('lookup', [['incidentLookupAll', 'all'], ['incidentReadAddress', address]]);
    const claim = readSingleClaim(msg);
    if (!claim) fail('bad_request', 'receipt');
    const report = this.incidents.report(claim);
    if (!report) fail('not_found');
    return { report };
  }

  // The receipt proves the report is the player's; the revision proves the answer is for the request still open.
  'incident.feedback'(msg, address) {
    this.limit('lookup', [['incidentLookupAll', 'all'], ['incidentFeedbackAddress', address]]);
    const { feedback, detail } = readFeedback(msg);
    if (!feedback) fail('bad_request', detail);
    const { state, code } = this.host.sql.transaction(() => this.incidents.answer(feedback, this.host.now()));
    if (code) fail(code, '', state ?? {});
    return state;
  }

  incidentList() {
    return this.incidents.list(this.host.now());
  }

  incidentForAdmin(ticket) {
    const found = this.incidents.forAdmin(ticket);
    return found ? { ...found, ...this.incidents.status(ticket), ...this.incidents.dumpSummary(ticket) } : null;
  }

  incidentDump(ticket) {
    const content = this.incidents.dumpContent(ticket);
    return content ? { file: this.incidents.dump(ticket).file, bytes: content } : null;
  }

  setIncidentStatus(ticket, change) {
    return this.incidents.setStatus(ticket, change, this.host.now());
  }

  deleteIncident(ticket) {
    return this.incidents.remove(ticket);
  }
}
