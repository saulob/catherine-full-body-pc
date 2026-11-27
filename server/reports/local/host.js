// The Durable Object's storage for Node: node:sqlite behind the same calls the Worker runtime offers, and the hook that
// lets worker.js import 'cloudflare:workers'. Development and tests only.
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

const bindable = (arg) => (arg instanceof ArrayBuffer ? new Uint8Array(arg) : arg);

// A DurableObjectState with ctx.storage.sql and transactionSync, as the runtime gives a SQLite-backed object.
export function sqliteState(file = ':memory:') {
  const db = new DatabaseSync(file);
  const cache = new Map();
  const prepare = (query) => {
    let statement = cache.get(query);
    if (!statement) {
      statement = db.prepare(query);
      cache.set(query, statement);
    }
    return statement;
  };
  let depth = 0;
  return {
    db,
    storage: {
      sql: {
        exec(query, ...args) {
          const rows = prepare(query).all(...args.map(bindable)).map((row) => ({ ...row }));
          return { toArray: () => rows };
        },
      },
      transactionSync(work) {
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
