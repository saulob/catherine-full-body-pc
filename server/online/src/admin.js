// The private dashboard under /admin for both services: one page, one token (CFB_DASHBOARD_TOKEN as a Bearer header on
// every API request). No Cloudflare import, so Node runs it in the tests.
import { ADMIN_CSS, ADMIN_HTML, ADMIN_JS } from './admin_page.js';
import { HISTORY_MAX_DAYS } from './lobby/metrics.js';
import { dumpDownloadName, isTicket, logDownloadName, readStatusChange } from './reports/incidents.js';
import { sha256Hex } from './shared/sha256.js';

export const DEFAULT_HISTORY_DAYS = 30;
export const MIN_TOKEN_CHARS = 16;
const MAX_STATUS_BODY_CHARS = 8 * 1024;
// Far above any real token; a longer header is refused before it is hashed.
const MAX_AUTHORIZATION_CHARS = 1024;

export const SECURITY_HEADERS = {
  'Cache-Control': 'no-store',
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
  'X-Frame-Options': 'DENY',
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Resource-Policy': 'same-origin',
  'Content-Security-Policy': "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self'; " +
    "base-uri 'none'; form-action 'none'; frame-ancestors 'none'",
};

const ASSETS = {
  '/admin': [ADMIN_HTML, 'text/html; charset=utf-8'],
  '/admin/': [ADMIN_HTML, 'text/html; charset=utf-8'],
  '/admin/app.css': [ADMIN_CSS, 'text/css; charset=utf-8'],
  '/admin/app.js': [ADMIN_JS, 'text/javascript; charset=utf-8'],
};

export const isAdminPath = (pathname) => pathname === '/admin' || pathname.startsWith('/admin/');

function reply(body, status, type, extra = {}) {
  return new Response(body, { status, headers: { ...SECURITY_HEADERS, 'Content-Type': type, ...extra } });
}

const json = (value, status = 200, extra = {}) => reply(JSON.stringify(value), status, 'application/json; charset=utf-8', extra);

// Compares digests so the time taken does not depend on where the texts differ.
export function tokenMatches(authorization, token) {
  if (typeof token !== 'string' || token.length < MIN_TOKEN_CHARS) return false;
  if (typeof authorization === 'string' && authorization.length > MAX_AUTHORIZATION_CHARS) return false;
  const given = typeof authorization === 'string' && authorization.startsWith('Bearer ') ? authorization.slice(7) : '';
  const a = sha256Hex(given);
  const b = sha256Hex(token);
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
}

// days=N for 1..HISTORY_MAX_DAYS, else null; no parameter is the default range.
export function historyDays(params) {
  const text = params.get('days');
  if (text === null) return DEFAULT_HISTORY_DAYS;
  if (!/^[1-9][0-9]{0,2}$/.test(text)) return null;
  const days = Number(text);
  return days <= HISTORY_MAX_DAYS ? days : null;
}

const INCIDENTS_PATH = '/admin/api/incidents';
const METHODS = { incident: ['GET', 'DELETE'], incident_status: ['POST'] };

// The dashboard API behind a path, or null: the lobby's metrics and the report store, which share no path. A report id
// is checked after the token, before anything reads it.
export function adminApi(pathname) {
  if (pathname === '/admin/api/summary') return { name: 'summary', service: 'lobby' };
  if (pathname === '/admin/api/history') return { name: 'history', service: 'lobby' };
  if (pathname === INCIDENTS_PATH) return { name: 'incidents', service: 'reports' };
  if (pathname.startsWith(`${INCIDENTS_PATH}/`)) {
    const [ticket, rest, ...more] = pathname.slice(INCIDENTS_PATH.length + 1).split('/');
    if (more.length > 0) return null;
    if (rest === undefined) return { name: 'incident', service: 'reports', ticket };
    if (rest === 'log') return { name: 'incident_log', service: 'reports', ticket };
    if (rest === 'dump') return { name: 'incident_dump', service: 'reports', ticket };
    if (rest === 'status') return { name: 'incident_status', service: 'reports', ticket };
  }
  return null;
}

async function saveIncidentStatus(request, ticket, source) {
  const text = await request.text();
  if (text.length > MAX_STATUS_BODY_CHARS) return json({ error: 'too_large' }, 413);
  let body = null;
  try {
    body = JSON.parse(text);
  } catch {
    return json({ error: 'bad_request', detail: 'invalid JSON' }, 400);
  }
  const { change, detail } = readStatusChange(body);
  if (!change) return json({ error: 'bad_request', detail }, 400);
  const saved = await source.setIncidentStatus(ticket, change);
  return saved ? json(saved) : json({ error: 'not_found' }, 404);
}

async function answerReports(request, api, source) {
  if (api.name === 'incidents') return json(await source.incidents());
  if (api.name === 'incident_status') return saveIncidentStatus(request, api.ticket, source);
  if (request.method === 'DELETE') {
    return await source.deleteIncident(api.ticket) ? json({ deleted: api.ticket }) : json({ error: 'not_found' }, 404);
  }
  const incident = await source.incident(api.ticket);
  if (!incident) return json({ error: 'not_found' }, 404);
  if (api.name === 'incident') return json(incident);
  if (api.name === 'incident_dump') {
    const dump = await source.incidentDump(api.ticket);
    if (!dump) return json({ error: 'not_found' }, 404);
    return reply(dump.bytes, 200, 'application/octet-stream',
      { 'Content-Disposition': `attachment; filename="${dumpDownloadName(incident, dump.file)}"` });
  }
  return reply(incident.log_text, 200, 'text/plain; charset=utf-8',
    { 'Content-Disposition': `attachment; filename="${logDownloadName(incident)}"` });
}

// source: { summary(), history(days) } from the lobby and { incidents(), incident(ticket), incidentDump(ticket),
// setIncidentStatus(ticket, change), deleteIncident(ticket) } from the report store, as promises, used only after the
// token matched.
export async function handleAdmin(request, env, source, log = () => {}) {
  const url = new URL(request.url);
  const api = adminApi(url.pathname);
  const methods = METHODS[api?.name] ?? ['GET'];
  if (!methods.includes(request.method)) return json({ error: 'method_not_allowed' }, 405, { Allow: methods.join(', ') });
  const asset = ASSETS[url.pathname];
  if (asset) return reply(asset[0], 200, asset[1]);
  if (!api) return json({ error: 'not_found' }, 404);
  if (typeof env.CFB_DASHBOARD_TOKEN !== 'string' || env.CFB_DASHBOARD_TOKEN.length < MIN_TOKEN_CHARS) {
    return json({ error: 'not_configured' }, 503);
  }
  if (!tokenMatches(request.headers.get('Authorization'), env.CFB_DASHBOARD_TOKEN)) {
    return json({ error: 'unauthorized' }, 401, { 'WWW-Authenticate': 'Bearer' });
  }
  if (api.ticket !== undefined && !isTicket(api.ticket)) return json({ error: 'bad_request', detail: 'invalid report id' }, 400);
  let days = null;
  if (api.name === 'history') {
    days = historyDays(url.searchParams);
    if (days === null) return json({ error: 'bad_request', detail: `days must be 1 to ${HISTORY_MAX_DAYS}` }, 400);
  }
  try {
    if (api.name === 'summary') return json(await source.summary());
    if (api.name === 'history') return json(await source.history(days));
    return await answerReports(request, api, source);
  } catch (error) {
    log(`admin: ${api.service === 'lobby' ? 'metrics' : 'report store'} unavailable: ${error?.message ?? error}`);
    return json({ error: 'unavailable' }, 502);
  }
}
