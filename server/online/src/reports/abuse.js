// Abuse limits of the report desk: token buckets kept in memory, which refuse floods without touching storage, and the
// same buckets in SQL (DurableLimits), which hold across evictions and restarts of the Durable Object.
import { TRACKED_KEYS } from '../shared/limits.js';
import { sha256Hex } from '../shared/sha256.js';

export { RateLimiter, ipGroup } from '../shared/limits.js';

export const PROTECTION = {
  incidentAll: { burst: 40, perSecond: 1 / 3 },
  incidentAddress: { burst: 8, perSecond: 1 / 60 },
  incidentLookupAll: { burst: 200, perSecond: 2 },
  incidentStatusAddress: { burst: 20, perSecond: 1 / 15 },
  incidentReadAddress: { burst: 10, perSecond: 1 / 30 },
  incidentFeedbackAddress: { burst: 10, perSecond: 1 / 30 },
  incidentDumpAddress: { burst: 12, perSecond: 1 / 20 },
  // A whole 8 MiB dump is 128 chunks; a resumed one sends fewer.
  incidentChunkAll: { burst: 2000, perSecond: 40 },
  incidentChunkAddress: { burst: 300, perSecond: 4 },
  // Repeats of a report request after a lost answer: a few are all a launcher needs.
  incidentRepeatAddress: { burst: 20, perSecond: 1 / 30 },
  trackedKeys: TRACKED_KEYS,
  // Rows stored before full_ms existed count as full after this.
  storedIdleMs: 3600 * 1000,
  storedRows: 20000,
  pruneEveryMs: 60 * 1000,
};

// The buckets of PROTECTION in SQL. Keys are salted hashes of the bucket and its subject (an address group or 'all'):
// no address is stored, and a row goes once it is idle. A take is all or nothing across its buckets.
export class DurableLimits {
  constructor(sql, salt, { rows = PROTECTION.storedRows } = {}) {
    this.sql = sql;
    this.salt = salt;
    this.rows = rows;
    this.prunedAt = -Infinity;
    sql.run(`CREATE TABLE IF NOT EXISTS rate_buckets (key TEXT PRIMARY KEY, tokens REAL NOT NULL, ms INTEGER NOT NULL,
      full_ms INTEGER NOT NULL DEFAULT 0)`);
    const columns = new Set(sql.all('PRAGMA table_info(rate_buckets)').map((c) => c.name));
    if (!columns.has('full_ms')) {
      sql.run('ALTER TABLE rate_buckets ADD COLUMN full_ms INTEGER NOT NULL DEFAULT 0');
      sql.run('UPDATE rate_buckets SET full_ms = ms + ?', PROTECTION.storedIdleMs);
    }
    sql.run('CREATE INDEX IF NOT EXISTS rate_buckets_full ON rate_buckets (full_ms)');
  }

  key(name, subject) {
    return `${name}:${sha256Hex(`${this.salt}|limit|${name}|${subject}`).slice(0, 32)}`;
  }

  // guards: [[name, subject]]. False when any bucket is empty, or when a new bucket finds no room once the full ones
  // are gone: an active bucket is never dropped to make room. Nothing is taken then.
  take(guards, now) {
    return this.sql.transaction(() => {
      if (now - this.prunedAt >= PROTECTION.pruneEveryMs) this.prune(now);
      const buckets = guards.map(([name, subject]) => {
        const spec = PROTECTION[name];
        const key = this.key(name, subject);
        const row = this.sql.get('SELECT tokens, ms FROM rate_buckets WHERE key = ?', key);
        const tokens = row ? Math.min(spec.burst, row.tokens + (Math.max(0, now - row.ms) / 1000) * spec.perSecond) : spec.burst;
        return { key, spec, tokens, fresh: !row };
      });
      if (buckets.some((bucket) => bucket.tokens < 1)) return false;
      const fresh = buckets.filter((bucket) => bucket.fresh).length;
      if (fresh > 0 && this.count() + fresh > this.rows) {
        this.prune(now);
        if (this.count() + fresh > this.rows) return false;
      }
      for (const { key, spec, tokens } of buckets) {
        const left = tokens - 1;
        const fullAt = now + Math.ceil(((spec.burst - left) / spec.perSecond) * 1000);
        this.sql.run(`INSERT INTO rate_buckets (key, tokens, ms, full_ms) VALUES (?, ?, ?, ?)
          ON CONFLICT(key) DO UPDATE SET tokens = excluded.tokens, ms = excluded.ms, full_ms = excluded.full_ms`, key, left, now, fullAt);
      }
      return true;
    });
  }

  // A bucket that has refilled is the same as no bucket, so it can go; no other one ever does.
  prune(now) {
    this.prunedAt = now;
    this.sql.run('DELETE FROM rate_buckets WHERE full_ms <= ?', now);
  }

  count() {
    return this.sql.get('SELECT COUNT(*) AS n FROM rate_buckets').n;
  }
}
