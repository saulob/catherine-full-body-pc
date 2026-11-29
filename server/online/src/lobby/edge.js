// The Worker's gate for WebSocket upgrades, before the lobby's Durable Object exists in the request's path, and the
// headers only the edge sets: the country the lobby may count and the upgrades refused here. No Cloudflare import, so
// Node runs it in the tests.
import { countryCode } from './metrics.js';
import { ipGroup } from '../shared/limits.js';

export { ipGroup };

export const COUNTRY_HEADER = 'X-CFB-Edge-Country';
export const LIMITED_HEADER = 'X-CFB-Edge-Limited';
const MAX_LIMITED_COUNT = 1_000_000;
const MAX_PENDING_LIMITED = 1_000_000;
const RETRY_AFTER_SECONDS = '60';

export const edgeCountry = (cf) => countryCode(cf?.country);

// The request the lobby receives: any edge header from the client is replaced by the Worker's.
export function withEdgeCountry(request, cf = request.cf, limited = 0) {
  const headers = new Headers(request.headers);
  headers.set(COUNTRY_HEADER, edgeCountry(cf));
  if (limited > 0) headers.set(LIMITED_HEADER, String(limited));
  else headers.delete(LIMITED_HEADER);
  return new Request(request, { headers });
}

export function limitedCount(headers) {
  const count = Number(headers.get(LIMITED_HEADER));
  return Number.isInteger(count) && count > 0 ? Math.min(count, MAX_LIMITED_COUNT) : 0;
}

// Without the binding (development) or when it fails, upgrades pass: the lobby's own limits still apply.
export async function upgradeAllowed(limiter, ip) {
  if (!limiter || !ip) return true;
  try {
    return (await limiter.limit({ key: `ws:${ipGroup(ip)}` })).success !== false;
  } catch {
    return true;
  }
}

// Upgrades refused here never reach the lobby, so their count rides on the next one this isolate forwards.
let limitedSinceForward = 0;

export async function handleUpgrade(request, env, lobby) {
  if (!(await upgradeAllowed(env.WS_UPGRADE_LIMITER, request.headers.get('CF-Connecting-IP')))) {
    limitedSinceForward = Math.min(limitedSinceForward + 1, MAX_PENDING_LIMITED);
    return new Response('Too many connection attempts', { status: 429, headers: { 'Retry-After': RETRY_AFTER_SECONDS } });
  }
  const limited = limitedSinceForward;
  limitedSinceForward = 0;
  return lobby.fetch(withEdgeCountry(request, request.cf, limited));
}
