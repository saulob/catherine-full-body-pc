// The lobby's SQLite-backed Durable Object (README.md). WebSockets use the Hibernation API: "ping" is answered by the
// runtime without waking the object, and every socket's state is its attachment.
import { DurableObject } from 'cloudflare:workers';

import { COUNTRY_HEADER, limitedCount } from './edge.js';
import { answerMetrics } from './internal.js';
import { LIMITS, Lobby } from './lobby.js';

export const LOBBY_OBJECT_NAME = 'global';

class WorkerConn {
  constructor(ws, ctx) {
    this.ws = ws;
    this.ctx = ctx;
  }

  attachment() {
    return this.ws.deserializeAttachment() ?? null;
  }

  setAttachment(value) {
    try {
      this.ws.serializeAttachment(value);
    } catch {
      // A socket that already closed keeps no state.
    }
  }

  send(text) {
    this.ws.send(text);
  }

  sendBinary(bytes) {
    this.ws.send(bytes);
  }

  get bufferedAmount() {
    return this.ws.bufferedAmount;
  }

  // The runtime answers "ping" by itself and only remembers when.
  keepaliveAt() {
    return this.ctx.getWebSocketAutoResponseTimestamp(this.ws)?.getTime() ?? 0;
  }

  close(code, reason) {
    this.ws.close(code, reason);
  }
}

export class CfbLobbyObject extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('ping', 'pong'));
    const sql = ctx.storage.sql;
    // Every wake builds the lobby again; knowing the stored alarm keeps it from being written again each time.
    ctx.blockConcurrencyWhile(async () => {
      this.lobby = new Lobby({
        sql: {
          all: (query, ...args) => sql.exec(query, ...args).toArray(),
          get: (query, ...args) => sql.exec(query, ...args).toArray()[0],
          run: (query, ...args) => {
            sql.exec(query, ...args);
          },
          transaction: (work) => ctx.storage.transactionSync(work),
        },
        sockets: () => ctx.getWebSockets().map((ws) => new WorkerConn(ws, ctx)),
        now: () => Date.now(),
        setAlarm: (ms) => ctx.storage.setAlarm(ms),
        log: (text) => console.log(text),
      }, { alarmAt: await ctx.storage.getAlarm() });
    });
  }

  async fetch(request) {
    const metrics = answerMetrics(this.lobby, request);
    if (metrics) return metrics;
    if (request.headers.get('Upgrade')?.toLowerCase() !== 'websocket') return new Response('Not found', { status: 404 });
    const ip = request.headers.get('CF-Connecting-IP') ?? '';
    this.lobby.edgeLimited(limitedCount(request.headers));
    const first = this.lobby.admit(ip, request.headers.get(COUNTRY_HEADER));
    if (!first) return new Response('Too many connections from this address', { status: 429 });
    const [client, server] = Object.values(new WebSocketPair());
    this.ctx.acceptWebSocket(server);
    server.serializeAttachment(first);
    return new Response(null, { status: 101, webSocket: client });
  }

  webSocketMessage(ws, message) {
    if (message instanceof ArrayBuffer) {
      this.lobby.binary(new WorkerConn(ws, this.ctx), new Uint8Array(message));
      return;
    }
    if (typeof message !== 'string' || message.length > LIMITS.frameBytes) {
      ws.close(1009, 'text frames up to the size limit only');
      return;
    }
    this.lobby.message(new WorkerConn(ws, this.ctx), message);
  }

  webSocketClose(ws, code) {
    this.lobby.closed(new WorkerConn(ws, this.ctx));
    try {
      ws.close(code === 1005 ? 1000 : code, 'closed');
    } catch {
      // Already closed.
    }
  }

  webSocketError(ws) {
    this.lobby.closed(new WorkerConn(ws, this.ctx));
  }

  alarm() {
    this.lobby.alarm();
  }
}
