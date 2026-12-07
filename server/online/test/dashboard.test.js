// The one dashboard of both services, run against the unified Worker's routes over a stand-in for the DOM: one sign-in
// loads the lobby's metrics and the bug reports, two tabs (Dashboard and Bugs) show the real numbers (zero when nothing
// happened), the report area keeps working, and nothing private is ever shown.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { allowWorkerImport } from '../local/host.js';
import { ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';
import { adminPage, onlineService } from './support/dashboard.js';
import { Client } from './lobby/harness.js';
import { report } from './reports/harness.js';

allowWorkerImport();
const worker = await import('../src/worker.js');

const TOKEN = 'cfb-unified-dashboard-token-0123';
const VIEWS = ['dashboard', 'bugs'];
const SECTIONS = ['Period comparison', 'Historical activity', 'Online players', 'Active lobbies', 'Active matches', 'Player statistics',
  'Match statistics', 'Client versions', 'Regional builds', 'Connection failures', 'Disconnects', 'Desyncs'];
const PRIVATE_CODE = 'WXYZ-WXYZ';

function service() {
  const clock = { now: 1_700_000_000_000 };
  const svc = onlineService(worker, TOKEN, { now: () => clock.now });
  const advance = (ms) => {
    clock.now += ms;
    if (svc.host.alarmAt !== null && svc.host.alarmAt <= clock.now) {
      svc.host.alarmAt = null;
      svc.lobby.alarm();
    }
  };
  const connect = (ip) => new Client(svc.lobby, svc.host, ip);
  const file = (fields = {}) => svc.object.desk.call(JSON.stringify(report(fields)), '203.0.113.5');
  return { ...svc, clock, advance, connect, file };
}

// Four players, a ranked match both sides agree on, an open co-op match, a private lobby, two connection reports and two
// bug reports.
function busy() {
  const svc = service();
  const [a, b, c, d] = [1, 2, 3, 4].map((i) => {
    const player = svc.connect(`198.51.100.${i}`);
    assert.equal(player.hello({ online_protocol: 1 }).code, 'ok');
    return player;
  });
  const room = a.call('room.create', { world: 1, slots: 2 }).room.id;
  b.call('room.join', { room });
  const { match } = a.call('match.start', { room, mode: 'versus_ranked' });
  a.call('match.result', { match, outcome: 'win' });
  b.call('match.result', { match, outcome: 'loss' });
  assert.equal(c.call('room.create', { world: 1, slots: 2, private: true, code: PRIVATE_CODE }).code, 'ok');
  assert.equal(b.call('room.leave', { room }).code, 'ok');
  assert.equal(b.call('room.join', { room }).code, 'ok');
  assert.equal(a.call('match.start', { room, mode: 'coop' }).code, 'ok');
  a.call('net.report', { kind: 'connect_failed', reason: 'nat' });
  b.call('net.report', { kind: 'desync', reason: 'input_mismatch' });
  svc.advance(15 * 60 * 1000);
  const filed = [svc.file({ description: 'Stutter in the third night' }), svc.file({ log_text: 'CRASH REPORT\n==\nAccess violation\n' })];
  for (const f of filed) assert.equal(f.code, 'ok');
  return { svc, players: [a, b, c, d], match, filed };
}

const signedIn = (svc, stored = {}) => adminPage(svc, { stored: { 'cfb-dashboard-token': TOKEN, ...stored } });
const everyText = (page) => [...page.ids.values()].map((n) => n.textContent).join('\n');
const cardsIn = (page, id) => Object.fromEntries(page.get(id).find((n) => n.hasClass('card'))
  .map((c) => [c.children[0].textContent, c.children[1].textContent]));
const rowsIn = (page, id) => page.get(id).find((n) => n.hasClass('row')).map((r) => [r.find((n) => n.hasClass('name'))[0].textContent,
  r.find((n) => n.hasClass('count'))[0].textContent]);
const visible = (page) => VIEWS.filter((v) => !page.get(`view-${v}`).hidden);

async function openTab(page, view) {
  page.get(`tab-${view}`).fire('click');
  await page.settle();
}

test('one sign-in loads both areas with one Bearer token, and opens on the Dashboard', async () => {
  const { svc } = busy();
  const page = await signedIn(svc);
  assert.equal(page.get('dash').hidden, false);
  assert.deepEqual(visible(page), ['dashboard']);
  assert.equal(page.get('tab-dashboard').attrs['aria-selected'], 'true');
  assert.equal(page.get('tab-bugs').attrs['aria-selected'], 'false');
  assert.equal(page.get('metrics-toolbar').hidden, false);
  assert.deepEqual(page.requests.map((r) => r.path).sort(), ['/admin/api/history?days=30', '/admin/api/incidents', '/admin/api/summary']);
  for (const r of page.requests) {
    assert.equal(r.authorization, `Bearer ${TOKEN}`);
    assert.equal(r.credentials, 'omit');
    assert.ok(!r.path.includes(TOKEN));
  }
  assert.deepEqual(['c-online', 'c-waiting', 'c-in-matches', 'c-rooms', 'c-public', 'c-private', 'c-matches']
    .map((id) => page.get(id).textContent), ['4', '1', '2', '2', '1', '1', '1']);
  const summary = await (await svc.fetch('/admin/api/summary', { headers: { Authorization: `Bearer ${TOKEN}` } })).json();
  assert.deepEqual(['c-sessions-today', 'c-matches-today', 'c-joins-today', 'c-peak-range'].map((id) => page.get(id).textContent),
    [String(summary.today.sessions), '2', String(summary.today.room_joins), '4']);
  assert.ok(summary.today.sessions > 0 && summary.today.room_joins > 0);
  assert.deepEqual(cardsIn(page, 'net-cards'), { 'Connection failures': '1', Disconnects: '0', Desyncs: '1' });
  assert.equal(page.get('bug-new-count').textContent, '2');
  assert.equal(page.get('bug-new-count').className, 'tab-count active');
  assert.equal(page.timers.length, 1);
  assert.ok(!/NaN|Infinity|undefined|\[object/.test(everyText(page)));
});

test('exactly two tabs, Dashboard and Bugs: each shows only its own panel and reads only its own data', async () => {
  const { svc } = busy();
  const page = await signedIn(svc);
  for (const view of [...VIEWS, 'dashboard']) {
    const before = page.requests.length;
    await openTab(page, view);
    assert.deepEqual(visible(page), [view]);
    for (const other of VIEWS) assert.equal(page.get(`tab-${other}`).attrs['aria-selected'], String(other === view), `${view} ${other}`);
    const paths = page.requests.slice(before).map((r) => r.path).sort();
    assert.deepEqual(paths, view === 'bugs' ? ['/admin/api/incidents'] : ['/admin/api/history?days=30', '/admin/api/summary'], view);
    assert.equal(page.get('main').className, view === 'bugs' ? 'wide' : '');
  }
  assert.equal(ADMIN_HTML.match(/role="tab"/g).length, 2);
  assert.equal(ADMIN_HTML.match(/role="tabpanel"/g).length, 2);
  assert.ok(ADMIN_HTML.includes('role="tablist"'));
  for (const view of VIEWS) {
    assert.ok(ADMIN_HTML.includes(`id="tab-${view}" type="button" role="tab"`), view);
    assert.ok(ADMIN_HTML.includes(`id="view-${view}" role="tabpanel" aria-labelledby="tab-${view}"`), view);
  }
  const tab = (id) => ADMIN_HTML.slice(ADMIN_HTML.indexOf(`id="${id}"`), ADMIN_HTML.indexOf('</button>', ADMIN_HTML.indexOf(`id="${id}"`)));
  assert.ok(tab('tab-dashboard').endsWith('>Dashboard'));
  assert.ok(tab('tab-bugs').includes('>Bugs <span id="bug-new-count"'));
  assert.ok(ADMIN_HTML.includes('<title>Catherine: Full Body PC · Online Admin</title>'));
  assert.ok(ADMIN_HTML.includes('<h1>Catherine: Full Body PC · Online Admin</h1>'));
});

test('the Dashboard is one page: cards, then every section in order, each heading once, the toolbar inside it', () => {
  const start = ADMIN_HTML.indexOf('id="view-dashboard"');
  const end = ADMIN_HTML.indexOf('id="view-bugs"');
  const dashboard = ADMIN_HTML.slice(start, end);
  const at = (text) => dashboard.indexOf(text);
  assert.ok(at('id="metrics-toolbar"') > 0 && at('id="metrics-toolbar"') < at('id="c-online"'));
  assert.ok(at('id="c-peak-range"') < at('<h2 class="section">Period comparison</h2>'));
  let last = -1;
  for (const section of SECTIONS) {
    const here = at(`<h2 class="section">${section}</h2>`);
    assert.ok(here > last, section);
    last = here;
  }
  const headings = [...dashboard.matchAll(/<h2 class="section">([^<]+)<\/h2>/g)].map((m) => m[1]);
  assert.equal(new Set(headings).size, headings.length, headings.join(', '));
  for (const id of ['online-cards', 'lobby-live-cards', 'active-match-cards', 'players-cards', 'matches-cards', 'd-version', 'd-build',
    'net-connect', 'net-disconnect', 'net-desync', 'compare', 'usage', 'daily', 'abuse']) {
    assert.ok(at(`id="${id}"`) > 0, id);
  }
  assert.equal(ADMIN_HTML.match(/<h1>/g).length, 1);
});

test('the range selector reloads the Dashboard for that range, and a second click while loading sends no duplicate', async () => {
  const { svc } = busy();
  const page = await signedIn(svc);
  let before = page.requests.length;
  page.get('range').value = '7';
  page.get('range').fire('change');
  await page.settle();
  assert.deepEqual(page.requests.slice(before).map((r) => r.path).sort(), ['/admin/api/history?days=7', '/admin/api/summary']);
  before = page.requests.length;
  page.get('refresh').fire('click');
  page.get('refresh').fire('click');
  page.get('refresh').fire('click');
  await page.settle();
  const paths = page.requests.slice(before).map((r) => r.path);
  assert.ok(paths.length === 2 || paths.length === 4, paths.join(', '));
  assert.equal(paths.filter((p) => p === '/admin/api/summary').length, paths.length / 2);
});

test('a refresh that fails keeps the last numbers and says so; a refused token signs out', async () => {
  const { svc } = busy();
  const page = await signedIn(svc);
  const shown = page.get('c-online').textContent;
  const real = svc.fetch;
  svc.fetch = async () => new Response(JSON.stringify({ error: 'unavailable' }), { status: 502, headers: { 'Content-Type': 'application/json' } });
  page.get('refresh').fire('click');
  await page.settle();
  assert.equal(page.get('c-online').textContent, shown);
  assert.ok(page.get('status').textContent.includes('The numbers shown are from the last load.'));
  assert.equal(page.get('dash').hidden, false);
  svc.fetch = async () => new Response(JSON.stringify({ error: 'unauthorized' }), { status: 401, headers: { 'Content-Type': 'application/json' } });
  page.get('refresh').fire('click');
  await page.settle();
  assert.equal(page.get('login').hidden, false);
  assert.equal(page.get('login-error').textContent, 'The token was not accepted.');
  svc.fetch = real;
});

test('the Dashboard sections show the real numbers: players, lobbies, matches, statistics, versions, builds and connection reports', async () => {
  const { svc } = busy();
  const page = await signedIn(svc);
  assert.deepEqual(cardsIn(page, 'online-cards'), { 'Online now': '4', 'Waiting in a lobby': '1', 'In matches': '2', 'Relay-capable players': '0',
    'Peak today': '4' });
  assert.deepEqual(cardsIn(page, 'lobby-live-cards'), { 'Active lobbies': '2', 'Public lobbies': '1', 'Private lobbies': '1' });
  assert.deepEqual(cardsIn(page, 'active-match-cards'), { 'Active matches': '1', 'Players in matches': '2' });
  const recent = page.get('recent').textContent;
  assert.ok(recent.includes('Ranked Match') && recent.includes('Completed') && recent.includes('Co-op') && recent.includes('Active'));
  assert.equal(cardsIn(page, 'players-cards')['Registered identities'], '4');
  const matches = cardsIn(page, 'matches-cards');
  assert.deepEqual([matches['Matches started'], matches.Completed, matches['Public matches'], matches['Invited matches'],
    matches['Verified wins'], matches['Verified losses']], ['2', '1 · 50%', '2', '0', '1', '1']);
  assert.equal(cardsIn(page, 'lobby-cards')['Backend version'], '1.0.0');
  assert.deepEqual(rowsIn(page, 'd-protocol'), [['Protocol 1', '4 · 100%']]);
  assert.deepEqual(rowsIn(page, 'd-build').slice(0, 1), [['CUSA15036-1.01', '4 · 100%']]);
  assert.equal(cardsIn(page, 'net-connect')['Connection failures, last 30 days'], '1');
  assert.deepEqual(rowsIn(page, 'net-connect')[1], ['NAT traversal', '1 · 100%']);
  assert.equal(cardsIn(page, 'net-desync')['Desyncs, last 30 days'], '1');
  assert.deepEqual(rowsIn(page, 'net-desync')[1], ['Input mismatch', '1 · 100%']);
  assert.equal(cardsIn(page, 'net-disconnect')['Disconnects, last 30 days'], '0');
  assert.ok(page.get('net-disconnect').textContent.includes('No data yet'));
});

test('with nothing collected every section shows zero or No data yet, never a made-up number', async () => {
  const svc = service();
  const page = await signedIn(svc);
  assert.deepEqual(['c-online', 'c-waiting', 'c-in-matches', 'c-rooms', 'c-public', 'c-private', 'c-matches', 'c-peak', 'c-sessions-today',
    'c-matches-today', 'c-joins-today', 'c-peak-range'].map((id) => page.get(id).textContent), Array(12).fill('0'));
  for (const id of ['online-cards', 'lobby-live-cards', 'active-match-cards', 'net-cards']) {
    assert.ok(Object.values(cardsIn(page, id)).every((v) => v === '0'), id);
  }
  for (const id of ['net-connect', 'net-disconnect', 'net-desync', 'd-build', 'd-protocol', 'd-match-mode']) {
    assert.ok(page.get(id).textContent.includes('No data yet'), id);
  }
  assert.ok(page.get('recent').textContent.includes('No matches yet.'));
  assert.equal(page.get('bug-new-count').textContent, '0');
  assert.equal(page.get('bug-count').textContent, 'No reports yet.');
  assert.ok(!/NaN|Infinity|undefined|\[object/.test(everyText(page)));
});

test('the Bugs tab keeps the report workflow: list, statistics, detail and status, under the same sign-in', async () => {
  const { svc, filed } = busy();
  const page = await signedIn(svc);
  await openTab(page, 'bugs');
  const tickets = page.get('bug-list').find((n) => n.tag === 'tbody')[0].children.map((row) => row.children[0].textContent);
  assert.deepEqual(tickets.sort(), filed.map((f) => f.ticket).sort());
  const stats = Object.fromEntries(page.get('bug-stats').children.map((c) => [c.children[1].textContent, c.children[0].textContent]));
  assert.equal(stats['Reports kept'], '2');
  assert.equal(stats.Crashed, '1');
  const row = page.get('bug-list').find((n) => n.tag === 'tbody')[0].children.find((r) => r.children[0].textContent === filed[1].ticket);
  row.children[0].children[0].fire('click');
  await page.settle();
  assert.equal(page.get('bug-detail').hidden, false);
  page.get('bug-status').value = 'investigating';
  page.get('bug-status-save').fire('click');
  await page.settle();
  assert.equal(page.get('bug-status-note').textContent, 'Saved.');
  assert.equal(svc.object.desk.incidents.status(filed[1].ticket).status, 'investigating');
  assert.equal(page.get('bug-new-count').textContent, '1');
});

test('nothing private reaches the page: no address, account, match id, private code, receipt or token', async () => {
  const { svc, players, match, filed } = busy();
  const page = await signedIn(svc);
  for (const view of VIEWS) await openTab(page, view);
  const text = everyText(page);
  for (const secret of [TOKEN, match, PRIVATE_CODE, ...players.map((p) => p.account), ...filed.map((f) => f.receipt)]) {
    assert.ok(!text.includes(secret), secret);
  }
  assert.ok(!/198\.51\.100\.|203\.0\.113\./.test(text));
  assert.ok(!/innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\(|localStorage|document\.cookie/.test(ADMIN_JS));
});

test('the chosen tab is remembered only with the token kept for this tab, and signing out forgets both areas', async () => {
  const { svc } = busy();
  const kept = await signedIn(svc);
  await openTab(kept, 'bugs');
  assert.equal(kept.store.get('cfb-dashboard-view'), 'bugs');
  const again = await signedIn(svc, { 'cfb-dashboard-view': 'bugs' });
  assert.deepEqual(visible(again), ['bugs']);
  // A tab an older dashboard remembered, or anything else, opens the Dashboard.
  for (const old of ['matches', 'overview', 'nowhere']) {
    const odd = await signedIn(svc, { 'cfb-dashboard-view': old });
    assert.deepEqual(visible(odd), ['dashboard'], old);
  }
  await openTab(kept, 'dashboard');
  assert.ok(!kept.store.get('cfb-dashboard-view'));

  const login = await adminPage(svc);
  login.get('token').value = TOKEN;
  login.get('login').fire('submit');
  await login.settle();
  await openTab(login, 'bugs');
  assert.equal(login.store.size, 0, 'neither the token nor the tab is kept unless asked');

  kept.get('signout').fire('click');
  assert.equal(kept.get('login').hidden, false);
  assert.equal(kept.get('dash').hidden, true);
  assert.equal(kept.store.size, 0);
  assert.deepEqual(visible(kept), ['dashboard']);
  assert.equal(kept.get('bug-new-count').textContent, '–');
  assert.equal(kept.get('bug-list').children.length, 0);
  assert.equal(kept.get('bug-stats').children.length, 0);
});

test('a token refused by either service signs out with one message', async () => {
  const { svc } = busy();
  const page = await adminPage(svc, { stored: { 'cfb-dashboard-token': 'not-the-token-000000000' } });
  assert.equal(page.get('login').hidden, false);
  assert.equal(page.get('login-error').textContent, 'The token was not accepted.');
  assert.equal(page.store.size, 0);
});
