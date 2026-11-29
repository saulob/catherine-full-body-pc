// The Worker's hosts for Node, for development and tests only: node:sqlite behind the calls the lobby and the Durable
// Object runtime offer, plain objects for the lobby's sockets, and the hook that lets src/worker.js import
// 'cloudflare:workers'. Attachments are copied on every read and write, as a Durable Object's serialized attachments
// are, so code that forgets to store one fails here too.
import nodeModule from 'node:module';
import { DatabaseSync } from 'node:sqlite';

// registerHooks arrived in Node.js 22.15.
export const workerLoadable = typeof nodeModule.registerHooks === 'function';

let hooked = false;
export function allowWorkerImport() {
  if (hooked || !workerLoadable) return;
  hooked = true;
  nodeModule.registerHooks({
    resolve(specifier, context, next) {
      if (specifier === 'cloudflare:workers') return { url: new URL('./cloudflare_workers.js', import.meta.url).href, shortCircuit: true };
      return next(specifier, context);
    },
  });
}

const SCHEMA_CHANGE = /^\s*(ALTER|CREATE|DROP)\b/i;

// The SQL calls the lobby makes, over one database file (or memory).
export function sqliteStore(file = ':memory:') {
  const db = new DatabaseSync(file);
  db.exec('PRAGMA journal_mode = WAL');
  const cache = new Map();
  const prepare = (query) => {
    let statement = cache.get(query);
    if (!statement) {
      statement = db.prepare(query);
      cache.set(query, statement);
    }
    return statement;
  };
  // Node 22's node:sqlite keeps the column list a statement had before a schema change.
  const forgetOnSchemaChange = (query) => {
    if (SCHEMA_CHANGE.test(query)) cache.clear();
  };
  let depth = 0;
  return {
    db,
    all: (query, ...args) => {
      const rows = prepare(query).all(...args).map((row) => ({ ...row }));
      forgetOnSchemaChange(query);
      return rows;
    },
    get: (query, ...args) => {
      const row = prepare(query).get(...args);
      return row ? { ...row } : undefined;
    },
    run: (query, ...args) => {
      prepare(query).run(...args);
      forgetOnSchemaChange(query);
    },
    transaction: (work) => {
      if (depth > 0) return work();
      depth += 1;
      db.exec('BEGIN');
      try {
        const result = work();
        db.exec('COMMIT');
        return result;
      } catch (error) {
        db.exec('ROLLBACK');
        throw error;
      } finally {
        depth -= 1;
      }
    },
    close: () => db.close(),
  };
}

const bindable = (arg) => (arg instanceof ArrayBuffer ? new Uint8Array(arg) : arg);

// A DurableObjectState with ctx.storage.sql and transactionSync, as the runtime gives a SQLite-backed object.
export function sqliteState(file = ':memory:') {
  const store = sqliteStore(file);
  return {
    db: store.db,
    store,
    storage: {
      sql: {
        exec(query, ...args) {
          const rows = store.all(query, ...args.map(bindable));
          return { toArray: () => rows };
        },
      },
      transactionSync: (work) => store.transaction(work),
    },
    blockConcurrencyWhile(work) {
      return work();
    },
  };
}

// The binding a Worker reaches its object through, for one object in this process.
export function objectBinding(ObjectClass, env, state = sqliteState(), adjust = () => {}) {
  const object = new ObjectClass(state, env);
  adjust(object);
  const stub = { fetch: (input, init) => object.fetch(input instanceof Request ? input : new Request(input, init)) };
  return { binding: { idFromName: (name) => name, get: () => stub }, object, state };
}

// The lobby's host: SQL, its sockets, a clock and one alarm.
export class LocalHost {
  constructor(sql, { log = () => {}, now = () => Date.now() } = {}) {
    this.sql = sql;
    this.conns = new Set();
    this.log = log;
    this.now = now;
    this.alarmAt = null;
    this.timer = null;
    this.onAlarm = null;
  }

  sockets() {
    return [...this.conns];
  }

  setAlarm(ms) {
    this.alarmAt = ms;
    if (this.timer) clearTimeout(this.timer);
    if (!this.onAlarm) return;
    this.timer = setTimeout(() => {
      this.timer = null;
      this.alarmAt = null;
      this.onAlarm();
    }, Math.max(0, ms - this.now()));
    this.timer.unref?.();
  }
}

// A socket for the lobby: `transport` sends text and closes the real connection.
export class LocalConn {
  constructor(host, transport) {
    this.host = host;
    this.transport = transport;
    this.stored = null;
    this.pinged = 0;
  }

  attachment() {
    return this.stored ? structuredClone(this.stored) : null;
  }

  setAttachment(value) {
    this.stored = structuredClone(value);
  }

  send(text) {
    this.transport.send(text);
  }

  sendBinary(bytes) {
    this.transport.sendBinary(bytes);
  }

  get bufferedAmount() {
    return this.transport.bufferedAmount ?? 0;
  }

  notePing() {
    this.pinged = this.host.now();
  }

  keepaliveAt() {
    return this.pinged;
  }

  close(code, reason) {
    this.transport.close(code, reason);
  }
}
