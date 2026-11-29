// The report desk on node:sqlite with a clock and random bytes the test controls: no sockets, no Cloudflare.
import { randomBytes } from 'node:crypto';

import { ReportDesk } from '../../src/reports/desk.js';
import { DUMP_FRAME, INCIDENT } from '../../src/reports/incidents.js';
import { sha256, toHex } from '../../src/shared/sha256.js';
import { sqliteState } from '../../local/host.js';

export const START_MS = 1_700_000_000_000;

export function deskHost(state = sqliteState(), clock = { now: START_MS }, logs = []) {
  const sql = state.storage.sql;
  return {
    sql: {
      all: (query, ...args) => sql.exec(query, ...args).toArray(),
      get: (query, ...args) => sql.exec(query, ...args).toArray()[0],
      run: (query, ...args) => {
        sql.exec(query, ...args);
      },
      transaction: (work) => state.storage.transactionSync(work),
    },
    now: () => clock.now,
    randomBytes: (n) => new Uint8Array(randomBytes(n)),
    log: (text) => logs.push(text),
  };
}

export function makeDesk(options = {}) {
  const state = sqliteState();
  const clock = { now: START_MS };
  const logs = [];
  const host = deskHost(state, clock, logs);
  const desk = new ReportDesk(host, options);
  return {
    desk,
    state,
    clock,
    logs,
    host,
    advance(ms) {
      clock.now += ms;
    },
    // A new object over the same storage, as after an eviction: in-memory limits start over, SQL stays.
    reopen() {
      return new ReportDesk(host, options);
    },
  };
}

let requests = 0;
export const requestId = () => (++requests).toString(16).padStart(32, '0');

export function report(fields = {}) {
  return {
    op: 'incident.file',
    proto: 1,
    request_id: requestId(),
    description: 'The game stops responding on stage 3',
    launcher_version: '0.1.0',
    game_build: 'CUSA14836 1.00 USA',
    game_version: 'APP_VER 1.00 · VERSION 1.00',
    title_id: 'CUSA14836',
    operating_system: 'Windows 11 (build 26200)',
    log_file: 'catherine_full_body_012.log',
    log_clipped: 'no',
    log_text: 'Launcher: opening\nRuntime: guest thread started\n',
    ...fields,
  };
}

export const call = (desk, msg, address = '203.0.113.7') => desk.call(JSON.stringify(msg), address);

// A synthetic minidump: the MDMP signature, then deterministic bytes.
export function minidump(bytes, seed = 1) {
  const out = new Uint8Array(bytes);
  out.set([0x4d, 0x44, 0x4d, 0x50, 0x93, 0xa7, 0, 0]);
  let x = seed;
  for (let i = 8; i < bytes; i++) {
    x = (x * 1103515245 + 12345) >>> 0;
    out[i] = x >>> 24;
  }
  return out;
}

export const digestOf = (bytes) => toHex(sha256(bytes));

export function withDump(fields, dump, file = 'catherine_full_body_012.dmp') {
  return report({ ...fields, dump_file: file, dump_bytes: dump.length, dump_sha256: digestOf(dump) });
}

export function frame(ticket, receipt, offset, data, header = [0x44, 0x49, DUMP_FRAME.version, DUMP_FRAME.chunk]) {
  const out = new Uint8Array(DUMP_FRAME.headerBytes + data.length);
  out.set(header);
  out.set(new TextEncoder().encode(ticket.padEnd(DUMP_FRAME.ticketBytes, ' ').slice(0, DUMP_FRAME.ticketBytes)), 4);
  out.set(new TextEncoder().encode(receipt.padEnd(DUMP_FRAME.receiptBytes, '0').slice(0, DUMP_FRAME.receiptBytes)), 4 + DUMP_FRAME.ticketBytes);
  new DataView(out.buffer).setBigUint64(4 + DUMP_FRAME.ticketBytes + DUMP_FRAME.receiptBytes, BigInt(offset), true);
  out.set(data, DUMP_FRAME.headerBytes);
  return out;
}

// Every chunk of `dump` from `from` in order; the answers.
export function upload(desk, filed, dump, from = 0, address = '203.0.113.7') {
  const answers = [];
  for (let at = from; at < dump.length; at += INCIDENT.dumpChunkBytes) {
    answers.push(desk.chunk(frame(filed.ticket, filed.receipt, at, dump.subarray(at, at + INCIDENT.dumpChunkBytes)), address));
  }
  return answers;
}
