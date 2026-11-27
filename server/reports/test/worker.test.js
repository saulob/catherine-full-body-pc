// The Worker's edge and its Durable Object over HTTP Requests: the report routes, the address the desk sees, the private
// dashboard's authentication, headers and downloads, and the dashboard's own script. Synthetic data, nothing leaves Node.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test as nodeTest } from 'node:test';

import { allowWorkerImport, objectBinding, workerLoadable } from '../local/host.js';
import { ADMIN_CSS, ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';
import { INCIDENT } from '../src/incidents.js';
import { digestOf, frame, minidump, report } from './harness.js';

const test = (name, run) => nodeTest(name, { skip: workerLoadable ? false : 'needs Node.js 22.15 or later (module.registerHooks)' }, run);

allowWorkerImport();
const worker = workerLoadable ? await import('../src/worker.js') : null;

const TOKEN = 'cfb-test-token-0123456789';
const BASE = 'https://cfb-reports.example.workers.dev';

function service(env = { CFB_DASHBOARD_TOKEN: TOKEN }) {
  const { binding, object } = objectBinding(worker.CfbReportsObject, env);
  env.REPORTS = binding;
  const fetch = (path, init = {}) => worker.routeRequest(new Request(`${BASE}${path}`, init), env, () => {});
  const post = (body, ip = '203.0.113.7', headers = {}) => fetch('/v1/incident', {
    method: 'POST', body: JSON.stringify(body), headers: { 'Content-Type': 'application/json', 'CF-Connecting-IP': ip, ...headers } });
  const chunk = (bytes, ip = '203.0.113.7') => fetch('/v1/incident/dump', {
    method: 'POST', body: bytes, headers: { 'Content-Type': 'application/octet-stream', 'CF-Connecting-IP': ip } });
  const admin = (path, init = {}, token = TOKEN) => fetch(path, { ...init, headers: { ...(token ? { Authorization: `Bearer ${token}` } : {}), ...(init.headers ?? {}) } });
  return { env, object, fetch, post, chunk, admin };
}

test('the service answers its name and protocol, and nothing else outside its routes', async () => {
  const { fetch } = service();
  const root = await fetch('/');
  assert.deepEqual(await root.json(), { code: 'ok', service: 'cfb-reports', proto: 1 });
  assert.equal(root.headers.get('Cache-Control'), 'no-store');
  const identity = await fetch('/v1/service');
  assert.deepEqual(await identity.json(), { code: 'ok', service: 'cfb-reports', proto: 1 });
  assert.equal(identity.headers.get('Cache-Control'), 'no-store');
  assert.equal((await fetch('/v1/service', { method: 'POST', body: '{}' })).status, 404);
  assert.equal((await fetch('/internal/incidents')).status, 404);
  assert.equal((await fetch('/incidents')).status, 404);
  assert.equal((await fetch('/v1/incident')).status, 405);
  assert.equal((await fetch('/v1/incident/dump')).status, 405);
});

test('report requests need their content type and size; answers are JSON and never cached', async () => {
  const { fetch, post } = service();
  const ok = await post(report());
  assert.equal(ok.status, 200);
  assert.equal(ok.headers.get('Cache-Control'), 'no-store');
  assert.equal((await ok.json()).code, 'ok');
  const wrongType = await fetch('/v1/incident', { method: 'POST', body: JSON.stringify(report()), headers: { 'Content-Type': 'text/plain' } });
  assert.equal(wrongType.status, 415);
  const huge = await fetch('/v1/incident', { method: 'POST', body: 'x'.repeat(INCIDENT.requestChars * 4 + 1), headers: { 'Content-Type': 'application/json' } });
  assert.equal(huge.status, 413);
  const badUtf8 = await fetch('/v1/incident', { method: 'POST', body: new Uint8Array([0x7b, 0xff, 0x7d]), headers: { 'Content-Type': 'application/json' } });
  assert.equal((await badUtf8.json()).code, 'bad_request');
});

test('the desk sees the edge\'s client address only, whatever the client claims', async () => {
  const { post } = service();
  const spoof = (n) => ({ 'X-CFB-Client-Address': `192.0.2.${n}` });
  assert.equal((await (await post(report(), '203.0.113.9', spoof(1))).json()).code, 'ok');
  assert.equal((await (await post(report(), '203.0.113.9', spoof(2))).json()).code, 'ok');
  assert.equal((await (await post(report(), '203.0.113.9', spoof(3))).json()).code, 'incident_hourly_limit');
});

test('crash dump frames reach the report they name, through the binary route only', async () => {
  const { post, chunk, admin, fetch } = service();
  const dump = minidump(INCIDENT.dumpChunkBytes + 5);
  const filed = await (await post(report({ dump_file: 'catherine_full_body_012.dmp', dump_bytes: dump.length, dump_sha256: digestOf(dump) }))).json();
  assert.equal(filed.dump, 'expected');
  assert.equal((await (await chunk(frame(filed.ticket, filed.receipt, 0, dump.subarray(0, INCIDENT.dumpChunkBytes)))).json()).stored, INCIDENT.dumpChunkBytes);
  assert.equal((await (await chunk(frame(filed.ticket, filed.receipt, INCIDENT.dumpChunkBytes, dump.subarray(INCIDENT.dumpChunkBytes)))).json()).stored, dump.length);
  const tooBig = await chunk(new Uint8Array(INCIDENT.dumpChunkBytes + 200));
  assert.equal(tooBig.status, 413);
  const asJson = await fetch('/v1/incident/dump', { method: 'POST', body: '{}', headers: { 'Content-Type': 'application/json' } });
  assert.equal(asJson.status, 415);
  assert.equal((await (await post({ op: 'incident.dump_end', ticket: filed.ticket, receipt: filed.receipt })).json()).code, 'ok');
  const download = await admin(`/admin/api/incidents/${filed.ticket}/dump`);
  assert.equal(download.status, 200);
  assert.equal(download.headers.get('Content-Type'), 'application/octet-stream');
  assert.equal(download.headers.get('Content-Disposition'), `attachment; filename="${filed.ticket}-catherine_full_body_012.dmp"`);
  assert.equal(download.headers.get('X-Content-Type-Options'), 'nosniff');
  assert.equal(download.headers.get('Cache-Control'), 'no-store');
  assert.deepEqual(new Uint8Array(await download.arrayBuffer()), dump);
  assert.equal((await admin(`/admin/api/incidents/${filed.ticket}/dump`, {}, '')).status, 401);
  assert.equal((await fetch(`/v1/incident/dump?ticket=${filed.ticket}`)).status, 405);
});

test('every dashboard API needs the token; a missing, wrong or unconfigured token is refused before anything is read', async () => {
  const { post, admin } = service();
  const filed = await (await post(report())).json();
  const paths = [['/admin/api/incidents'], [`/admin/api/incidents/${filed.ticket}`], [`/admin/api/incidents/${filed.ticket}/log`],
    [`/admin/api/incidents/${filed.ticket}/dump`], [`/admin/api/incidents/${filed.ticket}/status`, { method: 'POST', body: '{"status":"fixed"}' }],
    [`/admin/api/incidents/${filed.ticket}`, { method: 'DELETE' }]];
  for (const [path, init] of paths) {
    for (const token of ['', 'wrong-token-0123456789', `${TOKEN}x`]) {
      const answer = await admin(path, init, token);
      assert.equal(answer.status, 401, `${path} ${token}`);
      assert.equal(answer.headers.get('Cache-Control'), 'no-store');
      assert.equal(answer.headers.get('WWW-Authenticate'), 'Bearer');
    }
  }
  const basic = await admin('/admin/api/incidents', { headers: { Authorization: `Basic ${TOKEN}` } }, '');
  assert.equal(basic.status, 401);
  assert.equal((await admin(`/admin/api/incidents?token=${TOKEN}`, {}, '')).status, 401);
  assert.equal((await post({ op: 'incident.read', ticket: filed.ticket, receipt: filed.receipt })).status, 200);
  const unconfigured = service({ CFB_DASHBOARD_TOKEN: 'short' });
  assert.equal((await unconfigured.admin('/admin/api/incidents', {}, 'short')).status, 503);
  const missing = service({});
  assert.equal((await missing.admin('/admin/api/incidents', {}, '')).status, 503);
  assert.equal((await admin(`/admin/api/incidents/${filed.ticket}`)).status, 200);
});

test('the dashboard lists, opens, edits status, message and fixed version, filters by feedback and deletes', async () => {
  const { post, admin } = service();
  const a = await (await post(report({ description: '<img src=x onerror=alert(1)> crash' }), '203.0.113.20')).json();
  const b = await (await post(report(), '203.0.113.21')).json();
  const list = await (await admin('/admin/api/incidents')).json();
  assert.equal(list.incidents.length, 2);
  assert.equal(list.incidents.filter((r) => r.status === 'new').length, 2);
  assert.equal(list.incidents.find((r) => r.ticket === a.ticket).preview, '<img src=x onerror=alert(1)> crash');
  const save = (ticket, change) => admin(`/admin/api/incidents/${ticket}/status`, { method: 'POST', body: JSON.stringify(change) });
  assert.equal((await save(a.ticket, { status: 'investigating', fixed_version: '1.0', player_message: '' })).status, 400);
  assert.equal((await save(a.ticket, { status: 'gone' })).status, 400);
  assert.equal((await admin(`/admin/api/incidents/${a.ticket}/status`, { method: 'POST', body: '{' })).status, 400);
  assert.equal((await admin(`/admin/api/incidents/${a.ticket}/status`, { method: 'POST', body: 'x'.repeat(9000) })).status, 413);
  const awaiting = await (await save(a.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.0' })).json();
  assert.equal(awaiting.player_feedback, 'pending');
  await save(b.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.0' });
  const answer = await (await post({ op: 'incident.feedback', ticket: a.ticket, receipt: a.receipt, revision: awaiting.status_updated_at,
    result: 'not_fixed', launcher_version: '0.2.0', game_build: 'CUSA14836 1.00 USA' })).json();
  assert.equal(answer.code, 'ok');
  const detail = await (await admin(`/admin/api/incidents/${a.ticket}`)).json();
  assert.equal(detail.player_feedback, 'not_fixed');
  assert.equal(detail.player_message, 'Try 0.2.0');
  assert.equal(detail.feedback_request_revision, awaiting.status_updated_at);
  assert.equal(detail.player_feedback_launcher_version, '0.2.0');
  assert.equal(detail.dump_status, 'none');
  assert.ok(!JSON.stringify(detail).includes(a.receipt));
  assert.ok(!('receipt_hash' in detail));
  const feedbacks = (await (await admin('/admin/api/incidents')).json()).incidents.map((r) => r.player_feedback).sort();
  assert.deepEqual(feedbacks, ['not_fixed', 'pending']);
  const fixed = await (await save(b.ticket, { status: 'fixed', fixed_version: '0.2.0', player_message: 'Fixed' })).json();
  assert.equal(fixed.fixed_version, '0.2.0');
  assert.equal(fixed.player_feedback, '');
  const log = await admin(`/admin/api/incidents/${a.ticket}/log`);
  assert.equal(log.headers.get('Content-Type'), 'text/plain; charset=utf-8');
  assert.equal(log.headers.get('Content-Disposition'), `attachment; filename="${a.ticket}-catherine_full_body_012.log"`);
  assert.equal(await log.text(), report().log_text);
  assert.equal((await admin('/admin/api/incidents/not-a-ticket')).status, 400);
  assert.equal((await admin('/admin/api/incidents/CFB-ZZZZZZ')).status, 404);
  assert.equal((await admin(`/admin/api/incidents/${a.ticket}`, { method: 'PUT' })).status, 405);
  assert.equal((await admin(`/admin/api/incidents/${a.ticket}`, { method: 'DELETE' })).status, 200);
  assert.equal((await admin(`/admin/api/incidents/${a.ticket}`, { method: 'DELETE' })).status, 404);
  assert.equal((await (await post({ op: 'incident.status', reports: [{ ticket: a.ticket, receipt: a.receipt }] })).json()).reports.length, 0);
  assert.equal((await (await post({ op: 'incident.read', ticket: a.ticket, receipt: a.receipt })).json()).code, 'not_found');
  assert.equal((await (await post(report(), '203.0.113.20')).json()).code, 'ok');
  assert.equal((await (await post(report(), '203.0.113.20')).json()).code, 'incident_hourly_limit');
});

test('players cannot delete or change a report through the public routes', async () => {
  const { post, fetch, admin } = service();
  const filed = await (await post(report())).json();
  for (const op of ['incident.delete', 'incident.set_status', 'admin.delete']) {
    assert.equal((await (await post({ op, ticket: filed.ticket, receipt: filed.receipt })).json()).code, 'unsupported_operation');
  }
  assert.equal((await fetch(`/internal/incidents/${filed.ticket}`, { method: 'DELETE' })).status, 404);
  assert.equal((await fetch(`/internal/incidents/${filed.ticket}/status`, { method: 'POST', body: '{"status":"fixed"}' })).status, 404);
  assert.equal((await (await admin(`/admin/api/incidents/${filed.ticket}`)).json()).status, 'new');
});

test('the dashboard pages are static, same-origin, uncached and framed by a strict CSP', async () => {
  const { fetch } = service();
  for (const path of ['/admin', '/admin/', '/admin/app.js', '/admin/app.css']) {
    const page = await fetch(path);
    assert.equal(page.status, 200, path);
    assert.equal(page.headers.get('Cache-Control'), 'no-store');
    assert.match(page.headers.get('Content-Security-Policy'), /default-src 'none'; script-src 'self'/);
    assert.equal(page.headers.get('X-Frame-Options'), 'DENY');
    assert.ok(!page.headers.has('Set-Cookie'));
  }
  assert.equal((await fetch('/admin', { method: 'POST' })).status, 405);
});

test('the dashboard script renders report content as text and keeps the token out of URLs, cookies and localStorage', () => {
  for (const unsafe of ['innerHTML', 'outerHTML', 'insertAdjacentHTML', 'document.write', 'eval(', 'new Function', 'localStorage',
    'document.cookie', '?token', 'token=']) {
    assert.ok(!ADMIN_JS.includes(unsafe), unsafe);
    assert.ok(!ADMIN_HTML.includes(unsafe), unsafe);
  }
  assert.ok(ADMIN_JS.includes("Authorization: 'Bearer ' + token"));
  assert.ok(ADMIN_JS.includes("credentials: 'omit'"));
  assert.match(ADMIN_JS, /function signOut[\s\S]*token = '';[\s\S]*storeToken\(''\);/);
  assert.match(ADMIN_JS, /sessionStorage\.removeItem\(KEY\)/);
  assert.ok(!/<script>/.test(ADMIN_HTML));
  for (const label of ['Awaiting response', 'Player confirmed fixed', 'Still happening', 'Download minidump', 'Delete report', 'bug-new-count']) {
    assert.ok(ADMIN_HTML.includes(label) || ADMIN_JS.includes(label), label);
  }
  const columns = /BUG_COLUMNS = \[([^\]]+)\]/.exec(ADMIN_JS)[1];
  assert.ok(columns.indexOf("'Status'") < columns.indexOf("'Player feedback'") && columns.indexOf("'Player feedback'") < columns.indexOf("'Submitted'"));
});

test('the Worker configuration is Catherine\'s own: its name, binding, class and migration, no secret', () => {
  const config = readFileSync(new URL('../wrangler.toml', import.meta.url), 'utf8');
  assert.match(config, /^name = "cfb-reports"$/m);
  assert.match(config, /^main = "src\/worker\.js"$/m);
  assert.match(config, /name = "REPORTS"\nclass_name = "CfbReportsObject"/);
  assert.match(config, /tag = "cfb-reports-v1"\nnew_sqlite_classes = \["CfbReportsObject"\]/);
  assert.ok(!/dcp|lobby|LobbyObject|DASHBOARD_TOKEN|account_id|route|zone/i.test(config));
  assert.equal(worker.OBJECT_NAME, 'cfb-reports');
});

test('the development server listens on loopback only and runs the same Worker', async () => {
  const { startReportServer } = await import('../local/server.js');
  await assert.rejects(startReportServer({ host: '0.0.0.0', port: 0 }));
  const { server, url } = await startReportServer({ port: 0, unlimited: true });
  try {
    const send = () => fetch(`${url}/v1/incident`, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(report()) });
    for (let i = 0; i < 4; i++) assert.equal((await (await send()).json()).code, 'ok');
    assert.equal((await fetch(`${url}/admin/api/incidents`)).status, 503);
  } finally {
    server.close();
  }
});

test('the dashboard uses the light design of the other ports\' dashboards, with no dark mode or theme switch', () => {
  assert.match(ADMIN_CSS, /color-scheme: light;/);
  for (const token of ['--surface-0: #f3f3f1', '--surface-1: #fcfcfb', '--border: #dcdbd6', '--text-primary: #0b0b0b', '--accent: #2a78d6',
    '--error: #b42318', 'font: 15px/1.45 system-ui']) {
    assert.ok(ADMIN_CSS.includes(token), token);
  }
  for (const dark of ['prefers-color-scheme', 'data-theme', 'color-scheme: dark', '#0d0b12', '#17131f']) {
    assert.ok(!ADMIN_CSS.includes(dark) && !ADMIN_HTML.includes(dark) && !ADMIN_JS.includes(dark), dark);
  }
  assert.ok(ADMIN_HTML.includes('<h1>Catherine: Full Body PC - Bug Reports</h1>'));
  assert.ok(!ADMIN_HTML.includes('role="tab"') && !ADMIN_JS.includes('tab-bugs'));
  for (const id of ['menu-button', 'session-menu', 'session-state', 'signout', 'login', 'token', 'remember', 'bug-version', 'bug-build',
    'bug-status-filter', 'bug-feedback-filter', 'bug-refresh', 'bug-new-count', 'bug-list', 'bug-detail', 'bug-download',
    'bug-download-dump', 'bug-status', 'bug-fixed', 'bug-message', 'bug-status-save', 'bug-log', 'bug-delete', 'delete-backdrop',
    'delete-confirm', 'delete-cancel']) {
    assert.ok(ADMIN_HTML.includes(`id="${id}"`), id);
  }
  const toolbar = ADMIN_HTML.slice(ADMIN_HTML.indexOf('id="bug-version"'), ADMIN_HTML.indexOf('id="bug-list"'));
  assert.ok(toolbar.includes('id="bug-new-count"'));
  assert.match(ADMIN_JS, /function signOut[\s\S]*setMenu\(false\);/);
  assert.match(ADMIN_JS, /event\.key === 'Escape' && menuOpen/);
  for (const id of new Set([...ADMIN_JS.matchAll(/\$\('([a-z-]+)'\)/g)].map((m) => m[1]))) assert.ok(ADMIN_HTML.includes(`id="${id}"`), id);
});
