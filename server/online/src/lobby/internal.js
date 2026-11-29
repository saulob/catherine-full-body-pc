// The lobby object's internal metrics routes, which the Worker calls only after the dashboard token matched. No Cloudflare
// import: the local server answers them from its own lobby with the same code.
import { historyDays } from '../admin.js';

// A WebSocket upgrade is never one of them, whatever its path.
export function internalMetricsRoute(request) {
  if (request.headers.get('Upgrade')?.toLowerCase() === 'websocket') return null;
  const url = new URL(request.url);
  if (url.pathname === '/metrics/summary') return { kind: 'summary' };
  if (url.pathname === '/metrics/history') {
    const days = historyDays(url.searchParams);
    return days === null ? { kind: 'bad_request' } : { kind: 'history', days };
  }
  return null;
}

// The answer to an internal route, or null when the request is not one.
export function answerMetrics(lobby, request) {
  const route = internalMetricsRoute(request);
  if (route?.kind === 'summary') return Response.json(lobby.metricsSummary());
  if (route?.kind === 'history') return Response.json(lobby.metricsHistory(route.days));
  if (route) return new Response('Bad request', { status: 400 });
  return null;
}
