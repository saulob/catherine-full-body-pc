// Cloudflare Worker + one SQLite-backed Durable Object holding Catherine: Full Body PC's bug reports (README.md). Only
// the launcher's report operations and the authenticated /admin dashboard are served.
import { DurableObject } from 'cloudflare:workers';

import { SECURITY_HEADERS, handleAdmin, internalIncidentRoute, isAdminPath } from './admin.js';
import { DUMP_FRAME, INCIDENT } from './incidents.js';
import { PROTOCOL, ReportDesk, SERVICE } from './desk.js';

export { SERVICE };
export const OBJECT_NAME = 'cfb-reports';
export const ADDRESS_HEADER = 'X-CFB-Client-Address';
export const INCIDENT_PATH = '/v1/incident';
export const DUMP_PATH = '/v1/incident/dump';
export const SERVICE_PATH = '/v1/service';
const DUMP_REQUEST_BYTES = DUMP_FRAME.headerBytes + INCIDENT.dumpChunkBytes;

const API_HEADERS = { 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff' };

const answer = (value, status = 200) => Response.json(value, { status, headers: API_HEADERS });

// The SQL host the desk expects, over the Durable Object's storage.
export function storageHost(ctx) {
  const sql = ctx.storage.sql;
  // Dump chunks are bytes; the runtime binds an ArrayBuffer, not a view.
  const bind = (args) => args.map((arg) => (arg instanceof Uint8Array ? arg.buffer.slice(arg.byteOffset, arg.byteOffset + arg.byteLength) : arg));
  return {
    sql: {
      all: (query, ...args) => sql.exec(query, ...bind(args)).toArray(),
      get: (query, ...args) => sql.exec(query, ...bind(args)).toArray()[0],
      run: (query, ...args) => {
        sql.exec(query, ...bind(args));
      },
      transaction: (work) => ctx.storage.transactionSync(work),
    },
    now: () => Date.now(),
    randomBytes: (n) => crypto.getRandomValues(new Uint8Array(n)),
    log: (text) => console.log(text),
  };
}

// The body of a request, or null when it is larger than `most` bytes.
async function boundedBody(request, most) {
  const declared = Number(request.headers.get('Content-Length'));
  if (Number.isFinite(declared) && declared > most) return null;
  const bytes = new Uint8Array(await request.arrayBuffer());
  return bytes.length > most ? null : bytes;
}

const typeOf = (request) => (request.headers.get('Content-Type') ?? '').split(';')[0].trim().toLowerCase();

export class CfbReportsObject extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.blockConcurrencyWhile(async () => {
      this.desk = new ReportDesk(storageHost(ctx));
    });
  }

  async fetch(request) {
    const { pathname } = new URL(request.url);
    const address = request.headers.get(ADDRESS_HEADER) ?? '';
    if (request.method === 'POST' && pathname === INCIDENT_PATH) {
      const bytes = await boundedBody(request, INCIDENT.requestChars * 4);
      if (!bytes) return answer({ code: 'too_large', proto: PROTOCOL, service: SERVICE }, 413);
      let text;
      try {
        text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
      } catch {
        return answer({ code: 'bad_request', proto: PROTOCOL, service: SERVICE, detail: 'encoding' });
      }
      return answer(this.desk.call(text, address));
    }
    if (request.method === 'POST' && pathname === DUMP_PATH) {
      const bytes = await boundedBody(request, DUMP_REQUEST_BYTES);
      if (!bytes) return answer({ code: 'too_large', proto: PROTOCOL, service: SERVICE }, 413);
      return answer(this.desk.chunk(bytes, address));
    }
    const route = internalIncidentRoute(request);
    if (route?.kind === 'list') return Response.json(this.desk.incidentList());
    if (route?.kind === 'delete') return this.desk.deleteIncident(route.ticket) ? Response.json({ deleted: route.ticket }) : new Response('Not found', { status: 404 });
    if (route?.kind === 'one') {
      const found = this.desk.incidentForAdmin(route.ticket);
      return found ? Response.json(found) : new Response('Not found', { status: 404 });
    }
    if (route?.kind === 'dump') {
      const dump = this.desk.incidentDump(route.ticket);
      return dump ? new Response(dump.bytes, { headers: { 'Content-Type': 'application/octet-stream', 'X-Dump-File': dump.file } })
        : new Response('Not found', { status: 404 });
    }
    if (route?.kind === 'status') {
      const saved = this.desk.setIncidentStatus(route.ticket, await request.json());
      return saved ? Response.json(saved) : new Response('Not found', { status: 404 });
    }
    return new Response('Not found', { status: 404 });
  }
}

// What reaches the object: only the two report operations, with the client's address set by the edge alone.
function forward(request, stub, path, body, type) {
  const headers = new Headers({ 'Content-Type': type });
  headers.set(ADDRESS_HEADER, request.headers.get('CF-Connecting-IP') ?? '');
  return stub.fetch(`https://reports.internal${path}`, { method: 'POST', headers, body });
}

export async function routeRequest(request, env, log = (text) => console.log(text)) {
  const url = new URL(request.url);
  const stub = env.REPORTS.get(env.REPORTS.idFromName(OBJECT_NAME));
  if (isAdminPath(url.pathname)) {
    const internal = (path, init, read = (r) => r.json()) => stub.fetch(`https://reports.internal${path}`, init).then((r) => {
      if (r.status === 404) return null;
      if (!r.ok) throw new Error(`report store answered ${r.status}`);
      return read(r);
    });
    return handleAdmin(request, env, {
      incidents: () => internal('/internal/incidents'),
      incident: (ticket) => internal(`/internal/incidents/${ticket}`),
      setIncidentStatus: (ticket, change) => internal(`/internal/incidents/${ticket}/status`, { method: 'POST', body: JSON.stringify(change) }),
      deleteIncident: (ticket) => internal(`/internal/incidents/${ticket}`, { method: 'DELETE' }),
      incidentDump: (ticket) => internal(`/internal/incidents/${ticket}/dump`, undefined,
        async (r) => ({ file: r.headers.get('X-Dump-File') ?? '', bytes: new Uint8Array(await r.arrayBuffer()) })),
    }, log);
  }
  if (url.pathname === INCIDENT_PATH || url.pathname === DUMP_PATH) {
    if (request.method !== 'POST') return new Response('Method not allowed', { status: 405, headers: { ...API_HEADERS, Allow: 'POST' } });
    const dump = url.pathname === DUMP_PATH;
    const wanted = dump ? 'application/octet-stream' : 'application/json';
    if (typeOf(request) !== wanted) return answer({ code: 'bad_request', proto: PROTOCOL, service: SERVICE, detail: 'content type' }, 415);
    const body = await boundedBody(request, dump ? DUMP_REQUEST_BYTES : INCIDENT.requestChars * 4);
    if (!body) return answer({ code: 'too_large', proto: PROTOCOL, service: SERVICE }, 413);
    return forward(request, stub, url.pathname, body, wanted);
  }
  // The launcher asks this before it sends anything private; it holds nothing and touches no storage.
  if ((url.pathname === SERVICE_PATH || url.pathname === '/') && request.method === 'GET') {
    return answer({ code: 'ok', service: SERVICE, proto: PROTOCOL });
  }
  return new Response('Not found', { status: 404, headers: { ...SECURITY_HEADERS, 'Content-Type': 'text/plain; charset=utf-8' } });
}

export default {
  fetch: (request, env) => routeRequest(request, env),
};
