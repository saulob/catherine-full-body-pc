// The development server as the C++ tests start it: its command line, the first line it prints, every service on one
// port, and how it stops. Loopback only.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createServer } from 'node:net';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

import { report } from './reports/harness.js';

const SCRIPT = fileURLToPath(new URL('../local/server.js', import.meta.url));
const TOKEN = 'cfb-report-tests-admin-token-0123456789';

function start(args, { env = {}, stdin = 'pipe' } = {}) {
  const child = spawn(process.execPath, [SCRIPT, ...args], {
    env: { ...process.env, CFB_DASHBOARD_TOKEN: '', CFB_TEST_ADMIN_TOKEN: '', ...env }, stdio: [stdin, 'pipe', 'pipe'] });
  let out = '';
  const exited = new Promise((resolve) => child.on('exit', (code) => resolve(code)));
  const firstLine = new Promise((resolve, reject) => {
    child.stdout.on('data', (chunk) => {
      out += chunk;
      if (out.includes('\n')) resolve(out.slice(0, out.indexOf('\n')));
    });
    child.on('exit', () => reject(new Error(`exited before printing: ${out}`)));
  });
  return { child, firstLine, exited, output: () => out };
}

const freePort = () => new Promise((resolve) => {
  const probe = createServer().listen(0, '127.0.0.1', () => {
    const { port } = probe.address();
    probe.close(() => resolve(port));
  });
});

async function hello(url) {
  const ws = new WebSocket(url);
  await new Promise((resolve, reject) => {
    ws.addEventListener('open', resolve, { once: true });
    ws.addEventListener('error', reject, { once: true });
  });
  const answer = new Promise((resolve) => ws.addEventListener('message', (e) => resolve(JSON.parse(e.data)), { once: true }));
  ws.send(JSON.stringify({ op: 'hello', seq: 1, proto: 1, game: 'CatherineFullBody', build: 'CUSA15036-1.01', account: '5151',
    secret: 'ab'.repeat(32), name: 'Probe' }));
  const reply = await answer;
  ws.close();
  return reply;
}

test('as the report tests start it: --port 0 --unlimited, the address on the first line, reports, the dashboard and the lobby', async () => {
  const server = start(['--port', '0', '--unlimited'], { env: { CFB_DASHBOARD_TOKEN: TOKEN } });
  try {
    const line = await server.firstLine;
    assert.match(line, /^listening http:\/\/127\.0\.0\.1:[1-9][0-9]*$/);
    const url = line.slice('listening '.length);
    const port = Number(url.slice(url.lastIndexOf(':') + 1));
    assert.deepEqual(await (await fetch(`${url}/v1/service`)).json(), { code: 'ok', service: 'cfb-online', proto: 1, features: ['online'] });
    for (let i = 0; i < 4; i++) {
      const filed = await (await fetch(`${url}/v1/incident`, { method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(report()) })).json();
      assert.equal(filed.code, 'ok', 'no report limit with --unlimited');
    }
    const list = await fetch(`${url}/admin/api/incidents`, { headers: { Authorization: `Bearer ${TOKEN}` } });
    assert.equal(list.status, 200);
    assert.equal((await list.json()).incidents.length, 4);
    assert.equal((await fetch(`${url}/admin/api/summary`, { headers: { Authorization: `Bearer ${TOKEN}` } })).status, 200);
    assert.equal((await hello(`ws://127.0.0.1:${port}/`)).code, 'ok');
    server.child.stdin.end();
    assert.equal(await server.exited, 0, 'closing stdin stops it');
    assert.ok(!server.output().includes(TOKEN));
  } finally {
    server.child.kill();
  }
});

test('as tools\\test.ps1 starts it: --host 127.0.0.1 --port <p> --db :memory:, a WebSocket lobby at ws://127.0.0.1:<p>/', async () => {
  const port = await freePort();
  const server = start(['--host', '127.0.0.1', '--port', String(port), '--db', ':memory:'], { stdin: 'ignore' });
  try {
    assert.equal(await server.firstLine, `listening http://127.0.0.1:${port}`);
    const reply = await hello(`ws://127.0.0.1:${port}/`);
    assert.equal(reply.code, 'ok');
    assert.equal(reply.ip, '127.0.0.1');
    assert.equal((await fetch(`http://127.0.0.1:${port}/admin/api/summary`)).status, 503, 'no token, no dashboard API');
    const stillUp = await Promise.race([server.exited.then(() => false), new Promise((resolve) => setTimeout(() => resolve(true), 300))]);
    assert.ok(stillUp, 'a stdin that is not a pipe does not stop it');
  } finally {
    server.child.kill();
    await server.exited;
  }
});

test('--test-admin takes its token from CFB_TEST_ADMIN_TOKEN, refuses a short one, and nothing comes before the address line', async () => {
  const short = start(['--port', '0', '--test-admin'], { env: { CFB_TEST_ADMIN_TOKEN: 'short' } });
  await assert.rejects(short.firstLine);
  assert.notEqual(await short.exited, 0);
  const token = 'local-test-admin-token-0123';
  const server = start(['--port', '0', '--test-admin', '--verbose'], { env: { CFB_TEST_ADMIN_TOKEN: token, CFB_DASHBOARD_TOKEN: TOKEN } });
  try {
    const url = (await server.firstLine).slice('listening '.length);
    assert.equal((await fetch(`${url}/admin/api/incidents`, { headers: { Authorization: `Bearer ${token}` } })).status, 200);
    assert.equal((await fetch(`${url}/admin/api/incidents`, { headers: { Authorization: `Bearer ${TOKEN}` } })).status, 401);
  } finally {
    server.child.stdin.end();
    await server.exited;
  }
});
