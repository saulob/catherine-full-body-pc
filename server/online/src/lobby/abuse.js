// In-memory abuse limits of the lobby. Nothing here is written to SQL: a limit that cost a write per hit would defeat
// its purpose.
import { TRACKED_KEYS } from '../shared/limits.js';

export { RateLimiter } from '../shared/limits.js';

export const PROTECTION = {
  sessionWindowMs: 10 * 60 * 1000,
  seenRefreshMs: 15 * 60 * 1000,
  rejectWindowMs: 10 * 60 * 1000,
  hello: { burst: 12, perSecond: 1 / 15 },
  roomCreateAccount: { burst: 6, perSecond: 1 / 20 },
  roomCreateAddress: { burst: 20, perSecond: 1 / 6 },
  roomJoinAccount: { burst: 20, perSecond: 1 / 5 },
  publicEndpoint: { burst: 8, perSecond: 1 / 30 },
  roomListAccount: { burst: 6, perSecond: 1 / 5 },
  roomListAddress: { burst: 60, perSecond: 3 },
  roomCodeAccount: { burst: 10, perSecond: 1 / 10 },
  roomCodeAddress: { burst: 30, perSecond: 1 / 5 },
  matchStartAccount: { burst: 6, perSecond: 1 / 30 },
  matchResultAccount: { burst: 12, perSecond: 1 / 10 },
  matchRoundAccount: { burst: 18, perSecond: 1 },
  rankingAccount: { burst: 10, perSecond: 1 / 3 },
  netReportAccount: { burst: 10, perSecond: 1 / 30 },
  lobbyPublishAccount: { burst: 6, perSecond: 1 / 10 },
  lobbyListAccount: { burst: 6, perSecond: 1 / 5 },
  lobbyListAddress: { burst: 60, perSecond: 3 },
  lobbyRequestAccount: { burst: 10, perSecond: 1 / 15 },
  stateWriteAccount: { burst: 40, perSecond: 1 },
  stateWriteAddress: { burst: 160, perSecond: 4 },
  friendWriteAccount: { burst: 20, perSecond: 1 / 3 },
  friendWriteAddress: { burst: 60, perSecond: 1 },
  // El Chavo Kart's invite budgets (eck-lobby abuse.js).
  inviteAccount: { burst: 20, perSecond: 1 / 3 },
  inviteAddress: { burst: 60, perSecond: 1 / 2 },
  refusedRequests: { burst: 30, perSecond: 1 / 2 },
  // The client sends one request before sign-in (hello); "ping" never reaches the lobby.
  preHelloFrames: 4,
  trackedKeys: TRACKED_KEYS,
};
