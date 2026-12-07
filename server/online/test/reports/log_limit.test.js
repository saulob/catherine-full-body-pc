// The report log limit of 1 MiB through the Worker's edge, the report desk, the Durable Object's SQLite storage and the
// dashboard's detail and download: exact limit, one byte more, multibyte UTF-8, JSON escaping, the request's own bound,
// an encoded puzzle payload with its CRC32, and reports filed under the earlier, smaller limit. Synthetic data only.
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { test as nodeTest } from 'node:test';
import { crc32 } from 'node:zlib';

import { allowWorkerImport, objectBinding, workerLoadable } from '../../local/host.js';
import { INCIDENT } from '../../src/reports/incidents.js';
import { report } from './harness.js';

const test = (name, run) => nodeTest(name, { skip: workerLoadable ? false : 'needs Node.js 22.15 or later (module.registerHooks)' }, run);

allowWorkerImport();
const worker = workerLoadable ? await import('../../src/worker.js') : null;

const TOKEN = 'cfb-test-token-0123456789';
const BASE = 'https://cfb-online.example.workers.dev';
const MIB = 1024 * 1024;
let addresses = 0;

function service() {
  const env = { CFB_DASHBOARD_TOKEN: TOKEN };
  const { binding } = objectBinding(worker.CfbReportsObject, env);
  env.REPORTS = binding;
  const fetch = (path, init = {}) => worker.routeRequest(new Request(`${BASE}${path}`, init), env, () => {});
  const send = (text, ip = `203.0.113.${(++addresses % 200) + 1}`) => fetch('/v1/incident', {
    method: 'POST', body: text, headers: { 'Content-Type': 'application/json', 'CF-Connecting-IP': ip } });
  const post = (fields) => send(JSON.stringify(report(fields)));
  const admin = (path) => fetch(path, { headers: { Authorization: `Bearer ${TOKEN}` } });
  return { post, send, admin };
}

const logOfBytes = (bytes, line = 'Runtime: heartbeat ok\n') => {
  const head = 'Launcher: version 0.1.0\n';
  const lines = line.repeat(Math.floor((bytes - head.length - 1) / line.length));
  const text = head + lines;
  return text + 'x'.repeat(bytes - Buffer.byteLength(text) - 1) + '\n';
};

async function filedAndRead(svc, log) {
  const answer = await (await svc.post({ log_text: log })).json();
  assert.equal(answer.code, 'ok', JSON.stringify(answer).slice(0, 200));
  const detail = await (await svc.admin(`/admin/api/incidents/${answer.ticket}`)).json();
  const download = await svc.admin(`/admin/api/incidents/${answer.ticket}/log`);
  return { answer, detail, download };
}

test('the limits: a log of 1 MiB, a request that holds its worst escaping, and a row well inside SQLite\'s 2 MB', () => {
  assert.equal(INCIDENT.logBytes, 1048576);
  assert.ok(INCIDENT.requestBytes >= 2 * INCIDENT.logBytes + 64 * 1024);
  assert.ok(INCIDENT.requestBytes > INCIDENT.logBytes);
  assert.ok(INCIDENT.logBytes + 16 * 1024 < 2 * 1000 * 1000);
});

test('a log of exactly 1 MiB is stored whole, shown by the dashboard and downloaded byte for byte', async () => {
  const svc = service();
  const log = logOfBytes(MIB);
  assert.equal(Buffer.byteLength(log), MIB);
  const { detail, download } = await filedAndRead(svc, log);
  assert.equal(detail.log_text, log);
  assert.equal(download.status, 200);
  assert.equal(download.headers.get('Content-Type'), 'text/plain; charset=utf-8');
  assert.equal(await download.text(), log);
});

test('a log one byte over 1 MiB is refused and nothing is stored', async () => {
  const svc = service();
  const answer = await (await svc.post({ log_text: logOfBytes(MIB + 1) })).json();
  assert.equal(answer.code, 'too_large');
  assert.equal((await (await svc.admin('/admin/api/incidents')).json()).incidents.length, 0);
});

test('logs of about 64, 256 and 512 KiB are stored whole', async () => {
  const svc = service();
  for (const kib of [64, 256, 512]) {
    const log = logOfBytes(kib * 1024);
    const { detail, download } = await filedAndRead(svc, log);
    assert.equal(detail.log_text, log, `${kib} KiB`);
    assert.equal(await download.text(), log);
  }
});

test('the limit counts UTF-8 bytes: multibyte text at the limit is stored, one byte more is refused', async () => {
  const svc = service();
  const head = 'Launcher: version 0.1.0\n';
  const euros = Math.floor((MIB - head.length - 1) / 3);
  const log = head + '€'.repeat(euros) + 'b'.repeat(MIB - head.length - 1 - 3 * euros) + '\n';
  assert.equal(Buffer.byteLength(log), MIB);
  const { detail, download } = await filedAndRead(svc, log);
  assert.equal(detail.log_text, log);
  assert.equal(await download.text(), log);
  const pair = '\u{1f600}ñ日本 end\n'.repeat(1000);
  const mixed = await filedAndRead(svc, 'Launcher: version 0.1.0\n' + pair);
  assert.equal(mixed.detail.log_text, 'Launcher: version 0.1.0\n' + pair);
  const over = await (await svc.post({ log_text: log + 'c' })).json();
  assert.equal(over.code, 'too_large');
});

test('JSON escaping: a request whose escapes double the log is accepted; the request has its own, larger bound', async () => {
  const svc = service();
  const quoted = '"'.repeat(63) + '\n';
  const log = logOfBytes(MIB, quoted);
  const body = JSON.stringify(report({ log_text: log }));
  assert.ok(body.length > MIB + MIB / 2 && body.length <= INCIDENT.requestBytes, String(body.length));
  const stored = await (await svc.send(body)).json();
  assert.equal(stored.code, 'ok');
  assert.equal((await (await svc.admin(`/admin/api/incidents/${stored.ticket}`)).json()).log_text, log);
  const tooLarge = await svc.send('x'.repeat(INCIDENT.requestBytes + 1));
  assert.equal(tooLarge.status, 413);
  assert.equal((await tooLarge.json()).code, 'too_large');
  const atBound = await svc.send(' '.repeat(INCIDENT.requestBytes));
  assert.equal((await atBound.json()).code, 'bad_request');
});

test('an encoded puzzle payload and its CRC32 come back intact, all episodes recoverable', async () => {
  const svc = service();
  const payload = new Uint8Array(randomBytes(14292));
  const base64 = Buffer.from(payload).toString('base64');
  assert.equal(base64.length, 19056);
  const checksum = crc32(payload).toString(16).padStart(8, '0');
  const sections = [1, 2, 3, 4].map((episode) => `PUZZLE LOG BEGIN | episode ${episode}\nEPISODE ${episode} | pull\n`
    + `PUZZLE PAYLOAD | format 1 | bytes ${payload.length} | crc32 ${checksum}\nPUZZLE DATA ${base64}\nPUZZLE LOG END\n`);
  const log = `Launcher: version 0.1.0\n${'Runtime: line\n'.repeat(20000)}${sections.join('')}Session: ended normally\n`;
  const { detail, download } = await filedAndRead(svc, log);
  assert.equal(detail.log_text, log);
  const returned = await download.text();
  assert.equal(returned, log);
  const lines = returned.split('\n').filter((line) => line.startsWith('PUZZLE DATA '));
  assert.equal(lines.length, 4);
  for (const line of lines) {
    const decoded = new Uint8Array(Buffer.from(line.slice('PUZZLE DATA '.length), 'base64'));
    assert.equal(decoded.length, payload.length);
    assert.equal(crc32(decoded).toString(16).padStart(8, '0'), checksum);
  }
});

test('a report filed under the earlier 64 KiB limit reads and downloads as before, beside a large one', async () => {
  const svc = service();
  const old = logOfBytes(64 * 1024 - 1000);
  const first = await filedAndRead(svc, old);
  const large = await filedAndRead(svc, logOfBytes(900 * 1024));
  assert.equal(first.detail.log_text, old);
  assert.equal(await first.download.text(), old);
  const again = await (await svc.admin(`/admin/api/incidents/${first.answer.ticket}`)).json();
  assert.equal(again.log_text, old);
  const list = await (await svc.admin('/admin/api/incidents')).json();
  assert.equal(list.incidents.length, 2);
  assert.ok(list.incidents.every((row) => row.log_text === undefined));
  assert.equal(large.detail.log_text.length, 900 * 1024);
});
