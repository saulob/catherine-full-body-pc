// The cfb-online Worker (README.md): Catherine: Full Body PC's lobby and its bug report service, one SQLite-backed
// Durable Object each, and one private dashboard for both. Routes:
//   WebSocket upgrade, any path except /admin     -> the lobby object (through the edge's rate limit)
//   /admin, /admin/*                              -> the dashboard (page and API, one token)
//   GET /, /v1/*                                  -> the report routes
//   anything else                                 -> 404
import { handleAdmin, isAdminPath } from './admin.js';
import { handleUpgrade } from './lobby/edge.js';
import { LOBBY_OBJECT_NAME } from './lobby/object.js';
import { notFound, reportSource, routeReports } from './reports/object.js';

export { CfbLobbyObject } from './lobby/object.js';
export { CfbReportsObject, OBJECT_NAME, SERVICE, storageHost } from './reports/object.js';

const lobbyStub = (env) => env.LOBBY.get(env.LOBBY.idFromName(LOBBY_OBJECT_NAME));

// What the dashboard reads through the lobby object, after the token matched.
function lobbySource(env) {
  const internal = (path) => lobbyStub(env).fetch(`https://lobby.internal${path}`).then((r) => {
    if (!r.ok) throw new Error(`lobby answered ${r.status}`);
    return r.json();
  });
  return {
    summary: () => internal('/metrics/summary'),
    history: (days) => internal(`/metrics/history?days=${days}`),
  };
}

export const adminSource = (env) => ({ ...lobbySource(env), ...reportSource(env) });

export function routeKind(request) {
  const { pathname } = new URL(request.url);
  if (isAdminPath(pathname)) return 'admin';
  if (request.headers.get('Upgrade')?.toLowerCase() === 'websocket') return 'lobby';
  if (pathname === '/' || pathname.startsWith('/v1/')) return 'reports';
  return 'none';
}

export async function routeRequest(request, env, log = (text) => console.log(text)) {
  switch (routeKind(request)) {
    case 'admin': return handleAdmin(request, env, adminSource(env), log);
    case 'lobby': return handleUpgrade(request, env, lobbyStub(env));
    case 'reports': return routeReports(request, env);
    default: return notFound();
  }
}

export default {
  fetch: (request, env) => routeRequest(request, env),
};
