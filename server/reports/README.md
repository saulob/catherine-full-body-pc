# Catherine: Full Body PC bug report service

A Cloudflare Worker with one SQLite-backed Durable Object (`CfbReportsObject`, named `cfb-reports`). It takes the
launcher's Bug Reports, answers their owners through private receipts, stores optional crash dumps and serves a private
dashboard at `/admin`. It has no accounts and no Online Play: the receipt of a report is the only proof of ownership.

## Protocol (version 1)

`GET /v1/service` answers `{ "code": "ok", "service": "cfb-reports", "proto": 1 }` and holds nothing private. The launcher
asks it first and sends nothing private to an origin that has not answered so; it never follows a redirect. This guards
against a wrong address, not a hostile server: the trust boundary is HTTPS to the configured endpoint.

`POST /v1/incident` with `Content-Type: application/json` and `{ "op": ..., "proto": 1, ... }`. Every answer is HTTP 200
with `{ "code", "proto": 1, "service": "cfb-reports", ... }`.

| op | proof | answer |
| --- | --- | --- |
| `incident.file` | none; `request_id` (32 hex) names the request | `ticket` (`CFB-XXXXXX`), `receipt` (64 hex), `submitted_at`; `dump: "expected"` when a dump was announced. The same `request_id` with the same fields gives the same report back (`replayed`) for 24 hours, without charging the quota (repeats have a limit of their own: 20 burst, 1 per 30 s per address); other fields under it are refused. A report deleted from the dashboard or gone through retention answers its repeats `report_deleted`, with no receipt, until the 24 hours end: only the hashed request id and digest stay for that, and the report is never made again. The service keeps only a salted hash of the request id and the receipt sealed with another hash of it, so its storage alone never yields a receipt, and the request id opens nothing else. |
| `incident.status` | `reports: [{ticket, receipt}]`, at most 50 | the status, message, fixed version and test answer of each report whose receipt matches; others are left out |
| `incident.read` | `ticket`, `receipt` | the stored report, or `not_found` |
| `incident.feedback` | `ticket`, `receipt`, `revision` (the request's `status_updated_at`), `result` (`fixed` or `not_fixed`) | `stale_request`, `already_answered` or `not_found`; the first answer to a request is final |
| `incident.dump` | `ticket`, `receipt` | `bytes`, `stored` (the confirmed offset), `complete` |
| `incident.dump_end` | `ticket`, `receipt` | `complete`, or `dump_incomplete` / `dump_mismatch` (size, `MDMP` and SHA-256 checked) |

Dump bytes go to `POST /v1/incident/dump` (`application/octet-stream`): `"DI"`, version 2, type 1, the ticket (10 bytes),
the receipt (64 bytes), the offset (u64, little-endian), then at most 64 KiB, each chunk at a multiple of 64 KiB.

## Limits and retention

- Reports: 2 per hour and 10 per day from one address (an IPv6 /64), 300 per day in all. The quota rows hold salted
  hashes only and go after a day; deleting a report never gives its quota back.
- Request rates, as token buckets: report attempts 40 burst / 1 per 3 s overall and 8 burst / 1 per minute per address;
  lookups 200 burst / 2 per s overall, status 20 / 1 per 15 s, read 10 / 1 per 30 s, feedback 10 / 1 per 30 s per
  address; dump starts 12 / 1 per 20 s and dump chunks 2000 / 40 per s overall and 300 / 4 per s per address. Each is kept
  in SQL (`rate_buckets`, keyed by salted hashes, taken atomically), so an evicted or restarted object keeps them; the same
  buckets in memory turn floods away before storage is touched. A row goes only once its bucket has refilled, which is the
  same as having none. At most 20000 rows: when they are all active, a new address is refused rather than an active bucket
  dropped. The daily report quota is counted apart and kept a full day.
- Sizes: description 500 characters, log 64 KiB, metadata 64 characters, message 500 characters, request 160 K
  characters, dumps 32 B to 8 MiB.
- Kept: the newest 500 reports and 5000 statuses (a status outlives its report), the newest 100 finished dumps;
  unfinished uploads go after 24 hours; a dump goes with its report. No address is stored with a report.

## Dashboard

`/admin`, with the token in `CFB_DASHBOARD_TOKEN` (16 characters or more) sent as `Authorization: Bearer`. The page keeps
it in memory, or in the tab's sessionStorage when asked; never in a URL, a cookie or localStorage.

## Develop and test

    node local/server.js --port 8791          # the Worker on loopback, in-memory storage
    node --test test/*.test.js                # or tools\test.ps1 from the repository root

## Deploy (manual, by the maintainer only)

Nothing in this repository holds an account, a secret or an address; `wrangler.toml` alone decides where it goes.

1. Node.js 22.15 or later, then `npx wrangler login` once, in this folder.
2. From the repository root: `.\tools\worker.ps1 -DryRun`, then `.\tools\worker.ps1`. Note the `https://` address it
   prints.
3. Here: `npx wrangler secret put CFB_DASHBOARD_TOKEN` and paste a long random token, for example from
   `[Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))`.
4. Check it answers as this service: `Invoke-RestMethod https://<address>/v1/service` shows `service: cfb-reports`.
5. Point the launcher at it, once per build folder. The value stays in that folder's `CMakeCache.txt` through every later
   `.\tools\build.ps1`; `-Clean` or a deleted folder forgets it, and `-Release` builds in a folder of its own:
   - development: `cmake -B build\cmake\clang64 -DCFB_REPORT_SERVICE_URL=https://<address>`, then `.\tools\build.ps1`;
   - release: `.\tools\build.ps1 -Release` once, then `cmake -B build\cmake\clang64-release
     -DCFB_REPORT_SERVICE_URL=https://<address>`, then `.\tools\build.ps1 -Release` again.
   Before packaging, `cmake -L -N build\cmake\clang64-release | Select-String CFB_REPORT_SERVICE_URL` shows it, and the
   launcher's log says "bug reports: report service configured". Only an `https://` origin with nothing after it is
   taken; anything else, or nothing, leaves the launcher preparing and previewing reports without ever sending one.

Later versions keep the `cfb-reports-v1` migration and add tables and columns only, so deployed data is never reset.
