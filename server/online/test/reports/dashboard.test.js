// The dashboard script run against the Worker's own routes, over a small stand-in for the DOM: sign-in, statistics,
// search, filters, pages, a report's detail with its online diagnostics, the way back to the list, status and deletion.
import assert from 'node:assert/strict';
import { test as nodeTest } from 'node:test';

import { allowWorkerImport, workerLoadable } from '../../local/host.js';
import { ADMIN_HTML, ADMIN_JS } from '../../src/admin_page.js';
import { CRASH_ENDS, INCIDENT_STATUSES, ONLINE_FIELDS } from '../../src/reports/incidents.js';
import { report } from './harness.js';
import { adminPage, onlineService } from '../support/dashboard.js';

const test = (name, run) => nodeTest(name, { skip: workerLoadable ? false : 'needs Node.js 22.15 or later (module.registerHooks)' }, run);

allowWorkerImport();
const worker = workerLoadable ? await import('../../src/worker.js') : null;

const TOKEN = 'cfb-dashboard-test-token-42';
const ONLINE = { service: 'connected', mode: 'versus_ranked', lobby_state: 'in_match', role: 'client', protocol: 3, rtt_ms: 84,
  packets_sent: 1000, packets_lost: 25, disconnect_reason: 'desync', sync_failure: 'checksum' };

function service() {
  const svc = onlineService(worker, TOKEN);
  const file = (fields = {}) => svc.object.desk.call(JSON.stringify(report(fields)), '203.0.113.5');
  return { ...svc, file };
}

const rows = (page) => page.get('bug-list').find((n) => n.tag === 'tbody')[0]?.children ?? [];
const shown = (page) => rows(page).map((row) => row.children[0].textContent);
const rowOf = (page, ticket) => rows(page).find((row) => row.children[0].textContent === ticket);
const facts = (page, id) => {
  const items = page.get(id).children;
  const out = {};
  for (let i = 0; i + 1 < items.length; i += 2) out[items[i].textContent] = items[i + 1].textContent;
  return out;
};

async function signedIn(svc) {
  const page = await adminPage(svc, { stored: { 'cfb-dashboard-token': TOKEN } });
  assert.equal(page.get('dash').hidden, false);
  page.get('tab-bugs').fire('click');
  await page.settle();
  assert.equal(page.get('view-bugs').hidden, false);
  return page;
}

async function open(page, ticket) {
  rowOf(page, ticket).children[0].children[0].fire('click');
  await page.settle();
}

function setFilter(page, id, value, type = 'change') {
  page.get(id).value = value;
  page.get(id).fire(type);
}

// Sixty reports: three in an online match, two crashes (one with a log only), one Not a bug; newest last.
function seed(svc) {
  const filed = [];
  for (let i = 0; i < 60; i++) {
    const fields = { description: `Report number ${i}`, launcher_version: i % 2 ? '0.2.0' : '0.1.0' };
    if (i % 20 === 5) fields.online = ONLINE;
    if (i === 7) fields.log_text = 'Startup: guest entry\nGPU device lost: first detected in vkQueueSubmit (submit), result -4\n';
    if (i === 8) fields.log_text = 'CRASH REPORT\n====\nAccess violation reading 0x18\n';
    if (i === 9) fields.online = { service: 'off', mode: 'none' };
    const answer = svc.file(fields);
    assert.equal(answer.code, 'ok', JSON.stringify(answer));
    filed.push(answer);
  }
  svc.object.desk.setIncidentStatus(filed[3].ticket, { status: 'not_a_bug', fixed_version: '', player_message: '' });
  return filed;
}

test('dashboard: no token shows the login; a refused token signs out with a message; the right one loads, always as a Bearer header', async () => {
  const svc = service();
  seed(svc);
  const empty = await adminPage(svc);
  assert.equal(empty.get('login').hidden, false);
  assert.equal(empty.requests.length, 0);
  const refused = await adminPage(svc, { stored: { 'cfb-dashboard-token': 'not-the-token-0000000' } });
  assert.equal(refused.get('login').hidden, false);
  assert.equal(refused.get('login-error').textContent, 'The token was not accepted.');
  assert.equal(refused.store.size, 0);
  const page = await signedIn(svc);
  assert.equal(shown(page).length, 50);
  assert.ok(page.requests.length > 0);
  for (const r of page.requests) {
    assert.equal(r.authorization, `Bearer ${TOKEN}`);
    assert.equal(r.credentials, 'omit');
    assert.ok(!r.path.includes(TOKEN));
  }
  const login = await adminPage(svc);
  login.get('token').value = TOKEN;
  login.get('login').fire('submit');
  await login.settle();
  assert.equal(login.get('dash').hidden, false);
  assert.equal(login.store.size, 0, 'not kept unless asked');
  login.get('signout').fire('click');
  assert.equal(login.get('login').hidden, false);
  assert.equal(shown(login).length, 0);
  assert.equal(login.get('bug-stats').children.length, 0);
});

test('dashboard: the statistics show the Worker\'s counts', async () => {
  const svc = service();
  seed(svc);
  const page = await signedIn(svc);
  const cards = Object.fromEntries(page.get('bug-stats').children.map((card) => [card.children[1].textContent, card.children[0].textContent]));
  assert.equal(cards['Reports kept'], '60');
  assert.equal(cards.New, '59');
  assert.equal(cards.Crashed, '2');
  assert.equal(cards['In an online mode'], '3');
  assert.equal(cards['Last 24 hours'], '60');
  assert.ok(page.get('bug-stats-more').textContent.includes('Vulkan device lost'));
  assert.ok(page.get('bug-stats-more').textContent.includes('Versus, ranked'));
});

test('dashboard: search, filters and pages work alone and together, and a filter change returns to the first page', async () => {
  const svc = service();
  const filed = seed(svc);
  const page = await signedIn(svc);
  assert.equal(page.get('bug-page').textContent, 'Page 1 of 2 · 1–50');
  assert.equal(page.get('bug-prev').disabled, true);
  page.get('bug-next').fire('click');
  assert.equal(shown(page).length, 10);
  assert.equal(page.get('bug-page').textContent, 'Page 2 of 2 · 51–60');
  assert.equal(page.get('bug-next').disabled, true);
  setFilter(page, 'bug-search', filed[42].ticket.toLowerCase(), 'input');
  assert.deepEqual(shown(page), [filed[42].ticket]);
  setFilter(page, 'bug-search', 'Report number 1', 'input');
  assert.equal(shown(page).length, 11);
  setFilter(page, 'bug-search', '', 'input');
  setFilter(page, 'bug-crash-filter', 'crash');
  assert.deepEqual(shown(page).sort(), [filed[7].ticket, filed[8].ticket].sort());
  assert.equal(page.get('bug-page').textContent, 'Page 1 of 1 · 1–2');
  const crashCells = rows(page).map((row) => row.children[6].textContent).sort();
  assert.deepEqual(crashCells, ['Native exception', 'Vulkan device lost']);
  setFilter(page, 'bug-crash-filter', 'none');
  assert.equal(shown(page).length, 50);
  setFilter(page, 'bug-crash-filter', '');
  setFilter(page, 'bug-online-filter', 'session');
  assert.deepEqual(shown(page).sort(), [filed[5].ticket, filed[25].ticket, filed[45].ticket].sort());
  assert.ok(rows(page).every((row) => row.children[7].textContent === 'Versus, ranked'));
  setFilter(page, 'bug-online-filter', 'sent');
  assert.equal(shown(page).length, 4);
  setFilter(page, 'bug-online-filter', 'none');
  assert.equal(page.get('bug-count').textContent, '56 of 60 reports');
  setFilter(page, 'bug-online-filter', '');
  setFilter(page, 'bug-status-filter', 'not_a_bug');
  assert.deepEqual(shown(page), [filed[3].ticket]);
  assert.equal(rowOf(page, filed[3].ticket).children[1].children[0].className, 'badge status-badge not_a_bug');
  setFilter(page, 'bug-version', '0.2.0');
  assert.deepEqual(shown(page), [filed[3].ticket]);
  setFilter(page, 'bug-status-filter', '');
  assert.equal(page.get('bug-count').textContent, '30 of 60 reports');
});

test('dashboard: a report shows its online diagnostics and session end; Back returns to its row on its own page', async () => {
  const svc = service();
  const filed = seed(svc);
  const page = await signedIn(svc);
  page.get('bug-next').fire('click');
  const target = filed[5].ticket;
  assert.ok(shown(page).includes(target));
  page.list.scrollTop = 20;
  await open(page, target);
  assert.equal(page.get('bug-detail').hidden, false);
  assert.equal(page.active, page.get('bug-title'));
  assert.equal(page.get('bug-back').href, `#report-${target}`);
  assert.equal(page.get('bug-online').hidden, false);
  const online = facts(page, 'bug-online-facts');
  assert.equal(online.Mode, 'Versus, ranked');
  assert.equal(online['Round trip'], '84 ms');
  assert.equal(online['Sync failure'], 'Checksum');
  assert.equal(online.Loss, '2.50 % of packets sent');
  assert.equal(Object.keys(online).length, Object.keys(ONLINE).length + 1);
  assert.equal(facts(page, 'bug-facts')['Session end'], 'No crash or stop line in the sent log');
  page.get('bug-back').fire('click');
  assert.equal(page.get('bug-detail').hidden, true);
  assert.equal(page.get('bug-page').textContent, 'Page 2 of 2 · 51–60');
  assert.equal(page.active, rowOf(page, target).children[0].children[0]);
  assert.equal(page.list.scrollTop, 20);

  page.get('bug-prev').fire('click');
  await open(page, filed[59].ticket);
  page.get('bug-next').fire('click');
  page.get('bug-close').fire('click');
  assert.equal(page.get('bug-page').textContent, 'Page 1 of 2 · 1–50');
  assert.equal(page.active, rowOf(page, filed[59].ticket).children[0].children[0]);

  page.get('bug-next').fire('click');
  await open(page, filed[8].ticket);
  assert.equal(page.get('bug-online').hidden, true);
  assert.equal(facts(page, 'bug-facts')['Session end'], 'Native exception: Access violation reading 0x18');
});

test('dashboard: saving a status keeps the report open where it is, says Saved and updates its row; delete removes it', async () => {
  const svc = service();
  const filed = seed(svc);
  const page = await signedIn(svc);
  const target = filed[50].ticket;
  await open(page, target);
  const before = svc.object.desk.incidents.status(target).status_updated_at;
  const requests = page.requests.length;
  page.win.scrollTo(0, 1500);
  page.get('bug-status').value = 'awaiting_player_test';
  page.get('bug-message').value = 'Please try 0.2.1';
  page.get('bug-status-save').fire('click');
  page.get('bug-status-save').fire('click');
  await page.settle();
  assert.equal(page.requests.length, requests + 1, 'one save, no reload of the report');
  assert.equal(page.get('bug-status-note').textContent, 'Saved.');
  assert.equal(page.win.scrollY, 1500);
  assert.equal(page.get('bug-feedback-state').textContent, 'Awaiting response');
  assert.ok(svc.object.desk.incidents.status(target).status_updated_at > before);
  assert.equal(rowOf(page, target).children[2].textContent, 'Awaiting response');
  page.get('bug-status').value = 'fixed';
  page.get('bug-fixed').value = 'not a version!';
  page.get('bug-status-save').fire('click');
  await page.settle();
  assert.match(page.get('bug-status-note').textContent, /Could not save/);
  assert.equal(svc.object.desk.incidents.status(target).status, 'awaiting_player_test');

  page.get('bug-delete').fire('click');
  assert.equal(page.get('delete-backdrop').hidden, false);
  page.get('delete-confirm').fire('click');
  await page.settle();
  assert.equal(page.get('bug-detail').hidden, true);
  assert.ok(!shown(page).includes(target));
  assert.match(page.get('bug-count').textContent, new RegExp(`^${target} deleted\\. 59 reports`));
  assert.equal(svc.object.desk.incidents.get(target), null);
});

test('dashboard: the page knows every status, session end and diagnostics field the Worker can send', () => {
  for (const status of INCIDENT_STATUSES) {
    assert.ok(ADMIN_HTML.includes(`<option value="${status}">`), status);
    assert.ok(ADMIN_JS.includes(`${status}: [`), status);
  }
  for (const end of CRASH_ENDS) assert.ok(ADMIN_JS.includes(`'${end}'`), end);
  for (const field of ONLINE_FIELDS) assert.ok(ADMIN_JS.includes(`['${field}', `), field);
  const columns = /BUG_COLUMNS = \[([^\]]+)\]/.exec(ADMIN_JS)[1].split(', ').length;
  assert.equal(/BUG_COLUMN_CLASSES = \[([^\]]+)\]/.exec(ADMIN_JS)[1].split(', ').length, columns);
});

const GAMEPLAY_LOG = [
  'Bug Report session: catherine_full_body_074.log | Last gameplay | build CUSA14836-1.00 | frame rate requested 60 | Engine target: 60 FPS'
    + ' | Effective VSync: off | render 1440p | window Windowed | puzzle capture complete (final section, 4 episodes, 4 episode sections)',
  'Bug Report: left out to stay within 64 KiB: puzzle step records (the encoded capture holds them all)',
  'Launcher: version 0.1.0',
  'PUZZLE CAPTURE START | format 1 | boot image SHA-256 b0a3 | engine 60 FPS | build CUSA14836-1.00',
  '=== CFB PUZZLE CAPTURE BEGIN | episode 1 | format 1 ===',
  'EPISODE 1 | pull (action 3) | actor 1047de72a0 | stage 1 floor 1 difficulty 2 | steps 12 before, 90 after | events 6 (dropped 2)',
  '[... 110 lines left out here to fit the report ...]',
  'PUZZLE PAYLOAD | format 1 | zlib+base64 | text 38000 | fixture 8300 | crc32 0badf00d | encoded 5000 in 53 lines',
  '=== CFB PUZZLE CAPTURE END | episode 1 | text crc32 12345678 ===',
  'TIMING VALIDATION',
  'Requested FPS: 60 | Engine target: 60 FPS | Display refresh: 60.000000 | Effective VSync: off',
  "Block occupancy: 14 push/pull moves | destination committed at the player's completion 13, before it 1 (premature), after it 0",
  'Pulling: TOO FAST | Stage 1/1 | difficulty 2 | action 0x3',
  '  Latest completion: actor 0x1047de72a0',
  'Overall result: TIMING REGRESSION OBSERVED | Confirmed regressions: 1',
  '=== CFB PUZZLE CAPTURE BEGIN | final 1 | format 1 ===',
  'PUZZLE CAPTURE | build CUSA14836-1.00 | episodes 1 (pull 1, push 0)',
  'PUZZLE PAYLOAD | format 1 | zlib+base64 | text 40000 | fixture 8300 | crc32 0badf00d | encoded 192 in 2 lines',
  `PUZZLE DATA ${'A'.repeat(96)}`,
  `PUZZLE DATA ${'B'.repeat(96)}`,
  '=== CFB PUZZLE CAPTURE END | final 1 | text crc32 87654321 ===',
  'PUZZLE CAPTURE: embedded in this log (final section, 1 episodes written as they completed)',
  'Session: log kept (it holds diagnostics)',
  '',
].join('\n');

test('dashboard: a report with gameplay diagnostics shows its summaries, anomalies and capture completeness; others hide the panel', async () => {
  const svc = service();
  const gameplay = svc.file({ log_text: GAMEPLAY_LOG });
  const plain = svc.file({ log_text: 'Launcher: opening\nLauncher: closed\n' });
  assert.equal(gameplay.code, 'ok');
  assert.equal(plain.code, 'ok');
  const page = await signedIn(svc);
  await open(page, gameplay.ticket);
  assert.equal(page.get('bug-gameplay').hidden, false);
  const found = facts(page, 'bug-gameplay-facts');
  assert.equal(found.Session, 'catherine_full_body_074.log');
  assert.equal(found['Session role'], 'Last gameplay');
  assert.equal(found.Build, 'CUSA14836-1.00');
  assert.equal(found['Frame rate'], 'requested 60 | Engine target: 60 FPS | Effective VSync: off');
  assert.equal(found['Render resolution'], '1440p');
  assert.equal(found['Capture completeness'], 'complete (final section, 4 episodes, 4 episode sections)');
  assert.equal(found['Left out by the Bug Report'], 'left out to stay within 64 KiB: puzzle step records (the encoded capture holds them all)');
  assert.equal(found.Episodes, '1 shown · stage 1 floor 1 difficulty 2 · dropped events 2');
  assert.equal(found['Capture sections'], 'episode 1, final 1');
  assert.equal(found['Encoded capture'], 'final 1: 2 of 2 lines, all present');
  const anomalies = page.get('bug-anomalies').textContent;
  assert.equal(page.get('bug-anomalies-title').textContent, 'Detected anomalies (4)');
  for (const part of ['(dropped 2)', 'before it 1 (premature)', 'Pulling: TOO FAST', 'TIMING REGRESSION OBSERVED']) assert.ok(anomalies.includes(part), part);
  assert.ok(page.get('bug-timing').textContent.startsWith('Requested FPS: 60'));
  assert.ok(!page.get('bug-timing').textContent.includes('Latest completion'));
  assert.ok(page.get('bug-occupancy').textContent.startsWith('Block occupancy: 14 push/pull moves'));
  assert.equal(page.get('bug-log').textContent, GAMEPLAY_LOG);
  assert.ok(!page.get('bug-log').textContent.includes('\r'));

  await open(page, plain.ticket);
  assert.equal(page.get('bug-gameplay').hidden, true);
  page.get('bug-close').fire('click');
  assert.equal(page.get('bug-gameplay').hidden, true);
  assert.equal(ADMIN_HTML.match(/role="tab"/g).length, 2);
});
