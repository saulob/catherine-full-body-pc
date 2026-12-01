# Catherine: Full Body online service (cfb-online)

One Cloudflare Worker, `cfb-online`, serves everything online for the Catherine: Full Body PC port:

- **the lobby**: accounts, friend codes, friends, presence, two-seat rooms (lobbies), private rooms, invitations, the
  exchange of UDP endpoints, match results and the ranking. Game traffic goes directly between the two players; only a
  pair that cannot reach each other uses the lobby's relay (`src/lobby/relay.js`, binary WebSocket messages). The game
  side is in [docs/ONLINE.md](../../docs/ONLINE.md).
- **bug reports**: the launcher's Bug Reports, answered to their owners through private receipts, with optional crash
  dumps. It has no accounts: the receipt of a report is the only proof of ownership.
- **one private dashboard** at `/admin` for both, behind one token.

Each service keeps its own SQLite-backed Durable Object: `CfbLobbyObject` (binding `LOBBY`, object named `global`) and
`CfbReportsObject` (binding `REPORTS`, object named `cfb-reports`). Neither reads the other's storage. This replaces the two
former Workers `cfb-lobby` (`server/lobby`) and `cfb-reports` (`server/reports`).

No dependencies are installed for either the tests or the local server.

## Production

| what | address |
| --- | --- |
| HTTPS endpoint (bug reports) | `https://cfb-online.saulobenigno.workers.dev` |
| WebSocket lobby | `wss://cfb-online.saulobenigno.workers.dev` |
| Dashboard | `https://cfb-online.saulobenigno.workers.dev/admin` |

Players and the launcher reach the lobby at `net::kDefaultLobbyUrl` (`src/net/online_config.h`) and the report service at
the launcher's `CFB_REPORT_SERVICE_URL` (a CMake cache value). Both must name `cfb-online` for builds made after this
change; launchers built for the old addresses keep using the old Workers (below).

## Routes

| request | goes to |
| --- | --- |
| `/admin`, `/admin/*` (any method, with or without `Upgrade`) | the dashboard: page, stylesheet, script and API |
| a WebSocket upgrade on any other path | the lobby object, through the edge's rate limit |
| `GET /`, `GET /v1/service` | the report service's identity (touches no storage) |
| `POST /v1/incident`, `POST /v1/incident/dump` | the report object (other methods: 405) |
| anything else, including `/v1/<other>`, the objects' internal `/metrics/*` and `/internal/*` routes | 404 |

The two services share no path: the lobby has no HTTP route of its own (its metrics are internal to its object and read
only through the dashboard API), and the dashboard's lobby API (`/admin/api/summary`, `/admin/api/history`) and report API
(`/admin/api/incidents...`) are disjoint. `test/routing.test.js` checks this.

## Code

```
src/worker.js          the router; exports both Durable Object classes
src/admin.js           the dashboard API and its protections, for both services
src/admin_page.js      the dashboard page, stylesheet and script
src/shared/            sha256.js (synchronous SHA-256), limits.js (in-memory token buckets, IPv6 /64 grouping)
src/lobby/             lobby.js (the whole lobby), metrics.js, relay.js, abuse.js (limits), edge.js (upgrade gate, edge
                       headers), internal.js (metrics routes), object.js (CfbLobbyObject)
src/reports/           desk.js (the report operations), incidents.js (reports, receipts, dumps), abuse.js (SQL-backed
                       limits), object.js (CfbReportsObject and the /v1 routes)
local/                 server.js (development server), host.js (node:sqlite hosts), ws.js (RFC 6455), cloudflare_workers.js
test/                  *.test.js (routing, dashboard, admin, storage, server), lobby/, reports/ (with reports/legacy/v1),
                       support/
```

`src/lobby/lobby.js` and `src/reports/desk.js` run unchanged in two hosts: the Worker's Durable Objects and the Node.js
development server.

## Lobby protocol

One WebSocket per process. Requests are JSON `{op, seq, ...}`, answered by `{re: seq, code, ...}` (`code` is `ok` or the
reason of a refusal); events are `{ev, ...}`; the keepalive is the text `ping`, answered `pong` by the runtime without
waking the object. Everything before the first `hello` is refused (`no_session`), and the fifth frame before it closes the
socket (1008). The lobby refuses any client whose `hello` names another game (`wrong_game`).

`hello`: `proto` (1), `game` (`CatherineFullBody`), `account`, `secret` (64 hex digits; stored salted and hashed),
`name`, `presence`, `client` (`game` or `launcher`, default `launcher`), `online_protocol` (the gameplay protocol), `version`, `platform`, `build`, `compat`, `dlc`, `relay`,
`lobby`. The answer carries `account`, `name`, `friend_code`, `ip`, `time`, `capabilities` and `backend`. The protocol is
unchanged by the move to `cfb-online`.

### Builds and compatibility

- `build` is one of `CUSA14836-1.00`, `CUSA15036-1.00`, `CUSA15036-1.01`; any other is refused (`bad_request`). Room
  operations need a build; a launcher session without an installed game has none.
- `compat` (optional, `[a-z0-9-]{1,32}`, for example `cfb-western-1`) names builds that play together. Two clients meet
  when their game, `compat` (the build when absent) and `online_protocol` match: searches leave other rooms out (counted
  in `incompatible`; rooms the game's own predicates or visibility excluded are counted in `filtered`, and rooms without
  a free seat in `full`), a join is refused with `incompatible` and the room's `build`, `compat` and `online_protocol`, and
  the relay never routes between two keys.
- `dlc` (boolean) is carried per member (`room.members`, room members, `room.member_joined`), in search rows and in
  `rooms.list` rows. The lobby never refuses a join over it; the game decides.

### Rooms

Two seats (member ids `0x10` and `0x20`): `room.create` with `slots` above 2 is `bad_request`, a third join is `full`.
Rooms keep the classic Matching2 shape (`world`, `flags`, `ints`, `bin_int`, `bin_ext`, `member_bin`) and the operations
`room.create`, `room.search`, `room.join`, `room.leave`, `room.resume`, `room.set_internal`, `room.set_external`,
`room.kick`, `room.external`, `room.members`, `worlds`, `udp`, `chat`, and `room.set_member {room, member_bin}`
(SetRoomMemberDataInternal: a member merges its own member attributes only, under the same limits; the other member gets
`room.member_updated {room, member}` with the whole member, and an unchanged update writes nothing). A public room has a
six-letter room code (`room.join {code}`); `room.create` may also name an optional `mode` (below), shown in `rooms.list`.

**Private rooms.** `room.create {private: true, code?: "XXXX-XXXX"}`. The code uses the friend-code alphabet; both players
type the same one into the launcher. Without `code`, the lobby makes one with a CSPRNG and returns it to the creator only,
as `private_code` in the answer. Only a salted SHA-256 of the code is stored. A private room never appears in
`room.search` (without a code), `rooms.list`, `room.external`, `room.members` for outsiders, a friend's row or the
dashboard; its six-letter room code is never shown (`code: ""`, `private: true`). It is entered:

- with `room.search {code}`: only the compatible, open private rooms of that code; finding one lets that connection join it
  by id for two minutes;
- with `room.join {code}` (optionally with `room`) or `room.join_code {code}`;
- by invitation (below).

Anything else reads as `not_found`. Every attempt with a private code spends a small budget of the connection (6, then
1 per 10 s), the account (10, then 1 per 10 s) and the address (30, then 1 per 5 s), found or not.

### Invitations

El Chavo Kart's invitation semantics (`eck-lobby`), adapted to two seats. One transaction at a time:

1. The sender creates its hidden session, `room.create {..., slots: 2, invite_only: true}`: a private room with no code
   at all (no `private_code` in the answer, `code` refused), never listed, searched or shown to anyone not invited. Or
   it invites from a public room it already owns (the game's in-room "Invite Friend"): the room stays public.
2. Once that seat is confirmed, `invite.send {room, to: [account], message?}` → `{sent: 1, invitation, gen, expires}`.
   A Ranked/Casual invitation from matchmaking also carries `intent: true, mode: versus_ranked|versus_casual`; a Friend
   Match room invitation carries `intent: true, mode: versus_private` and its existing room. A Ranked/Casual intent is a
   logical intent rather than a room's short life and follows the sender's temporary rooms (step 5). Refusals:
   `not_found` (not the owner of an `invite_only` or public room), `bad_request` (own account, empty `to`, bad `mode`),
   `not_friends`, `offline`, `not_in_game` (only a launcher is online), `version_mismatch` (game, `compat` or
   `online_protocol` differ), `already_in_room`, `busy` (unsafe or stale game activity, a full room or an active match), `room_full`, `invite_limit`
   (another friend already holds the remote seat, or more than one account in `to`), `limit`.
3. The invitation reserves the remote seat for its recipient until it is answered, cancelled or expires (60 s, ECK's
   value). A second invitation to the same friend replaces the first (`invite.cancelled {reason: "replaced"}`); to
   another friend it is `invite_limit`.
4. `invite.answer {invitation, accept}`: only the recipient. Accepting checks that both games are compatible and still
   available. It answers `{room, joinable, build, mode, gen, invitation}` and restarts the 60 s join window. An intent
   whose destination is temporarily unavailable answers `{waiting: true, mode, gen, invitation}`. Native matchmaking
   can carry `invitation` in `room.search`, `room.create` and `room.join`. The lobby restricts those operations to the
   intended counterpart and mode. Either participant can host the match. The invitee must accept before using the
   invitation in its matchmaking requests.
   In a public room the recipient may also join by id without answering (the Search path); while held, the seat counts
   as taken for everyone else (`room.join` → `full`, `room.search` skips the room, `rooms.list` and friend rows show it
   not joinable).
   Declining answers `{}`.
5. `invite.retarget {invitation, room}` by the sender moves a matchmaking intent's reserved seat to its next temporary
   room, keeping the invitation's identity, recipient and `mode`; the recipient hears `invite.destination`. An intent
   survives the sender's normal `room.leave` (the temporary room is replaced) but not a disconnect, `invite.cancel` or
   expiry. `invite.cancel {invitation}` by the sender → `{}` (unknown is also `{}`). `invite.list` → pending invitations
   `{invitation, gen, state, room, account, name, mode, build, players, slots, expires, joinable}` for an available game.
   Joining the exact players in the intended mode consumes the invitation, including when they meet with reversed roles
   or through public matchmaking before the recipient answers.

Events:

- `invite.received {invitation, gen, room, account, name, display_name?, mode?, build, players, slots, expires, message}` → available recipient game
- `invite.destination {invitation, gen, room, mode, account, name, joinable}` → recipient after `invite.retarget`
- `invite.answered {invitation, gen, room, mode?, account, name, accept}` → sender (accept or decline)
- `invite.cancelled {invitation, gen, reason}` → recipient; `reason`: `cancelled`, `replaced`, `host_left` (the sender
  left its room), `room_closed` (its seat timed out or the room ended)
- `invite.expired {invitation, gen}` → recipient; `{invitation, gen, room, account}` → sender
- `invite.used {invitation, gen, room, mode, account}` → both players, with `account` identifying the other participant.
  Once consumed, the invitation cannot expire or receive an answer.

`gen` is a lobby-wide counter (meta `invite_gen`) that only grows, one per invitation: a client keeps the newest `gen`
it holds and drops any event with a smaller one. A room's invitation dies with the room and with the sender's seat; a
matchmaking intent outlives both until it is cancelled, declined, expired, accepted into a match, or its sender
disconnects. The alarm ends expired ones.

**Friend rows** (`friends.list`, `friend.added`): `account, name, display_name?, online, in_game, available, activity,
availability_reason` and, while
online, `game, online_protocol, build, compat, dlc, version, platform`, a room's decimal `room` id and `joinable` (a
public room, or a private one only to its invited viewer; never a room code or address), `data`/`status`. `joinable`:
same game, `compat` and `online_protocol` as the viewer, not closed, no active match, and a seat free after seats
reserved for other players. This is the game's Search path: the guest picks the friend, reads `room` (GetUserInfoListA),
`room.external {rooms: [room]}` (a compatible friend of a member reads a friend's public room even when not listed) and
`room.join {room}`. `in_game`: a socket greeted with `client: "game"` is online
(hello `client` is `"game"` or `"launcher"`, default `"launcher"`). `available` is relative to the viewer: in game, same
game, `compat` and `online_protocol`, with fresh activity from a safe menu or unused waiting room and no active match.
The game publishes `presence.game {state}` when its verified activity changes and refreshes it every 5 seconds.
The lease lasts 15 seconds. Unknown and stale activity block invitations. `friend.status {account, in_game, activity?}`
lets an open picker refresh the friend list when a known game state changes.

### Matches and the ranking

- `match.start {room, mode}` is sent when native gameplay begins. Either connected participant can start the match when
  both seats are occupied. `mode` is `versus_ranked`, `versus_casual`, `versus_private` or `coop`. Another start for the
  same paired room returns the same `{match, state}`. The other member gets `match.started {room, match, mode}`.
- `match.round {match, rounds}` carries the native cumulative completed round count from either participant. The lobby
  counts increases once per match. Completed rounds remain in the totals if a later round is abandoned.
- `match.result {match, outcome: win|loss|draw|complete|abandon, rounds?}` from each member, once: repeating it answers the
  current `state`, changing it is `already_reported`, and anyone else gets `not_found`. A result of `complete` confirms
  gameplay completion. Complementary outcomes confirm a decision and mismatched reports dispute an unresolved match.
  A member leaving makes the match inactive for the dashboard and starts a 60-second result window. If the match has no
  completion evidence when that window ends, it is abandoned. Both members get `match.ended {match, room, state}` once.
- `score.record {match, board, score}` takes the game's signed decimal point total from an authenticated Ranked match
  participant. Catherine submits the latest native profile total to one point-tier board (600–609) and the overall board
  (610). Tier minimums are 0, 200, 500, 1000, 2000, 4000, 8000, 15000, 30000 and 50000. Each board keeps the latest
  submission from that player's match chronology and sorts totals descending. One verified native write completes the
  match. Its second board, retries and the other participant's writes can publish scores without counting another match.
  The total alone leaves the outcome undecided. Later complementary reports can verify the win and loss once.
- Invited and public Ranked matches share the native boards. The native cumulative total incorporates both kinds of
  matches. The dashboard identifies invited matches separately. The lobby's independent Elo ratings still require
  complementary Ranked results. `ranking.top {limit?: 1..50}` and `ranking.me` read those ratings.
- `score.read {board, scope, from?, count?, accounts?, include_self?}` reads native point boards. `scope` is `global`,
  `friends` or `accounts`. Range starts are one-based. The reply includes `total`, `last` and each stored row's
  `account`, `name`, `score`, `recorded`, `rank` and `serial`. Rank is shared for equal totals. Serial order breaks ties
  by date then account. An unpopulated board returns a successful empty page.

### Connection reports

`net.report {kind, reason}`: `connect_failed` (`timeout`, `nat`, `relay_unavailable`, `refused`, `incompatible`,
`unknown`), `disconnect` (`timeout`, `peer_left`, `network_lost`, `relay_closed`, `kicked`, `unknown`) or `desync`
(`state_mismatch`, `input_mismatch`, `timeout`, `unknown`). Counted per day for the dashboard, never stored per player;
10, then 1 per 30 s per account.

### The launcher

- `rooms.list {rev?}`: the public rooms of the reader's compatibility key (host, players, slots, joinable, `ints`, host
  version, `dlc`, `mode` when known, minutes open), at most 50, with `stats {players_online, public_rooms,
  active_matches}` and `rev` for an unchanged list.
- `lobby.publish` and `lobby.list`: the opt-in Public Lobby of players.
- `friends.list`, `.requests`, `.add` (friend code or Public Lobby handle), `.accept`, `.decline`, `.remove`,
  `presence.set`; a friend's row carries `build`, `compat`, `online_protocol`, `dlc`, and a room only when the reader may
  join it.

### Signaling, NAT traversal and the relay

`udp {port, lan?, public_ip?}` reports a client's UDP endpoint; members of the same room get `peer` events with the
observed address (or the advertised public IPv4 of an IPv6 client), LAN candidates only behind the same observed address,
and `peer.gone` when a member leaves. Relay frames are binary: `"DR"`, version, type, room token, member, sequence,
length, payload (1200 bytes at most); the lobby writes the sender's own member before forwarding.

The Worker uses `CF-Connecting-IP` as each player's address and `request.cf.country` for the country statistics.

## Report protocol (version 1)

`GET /v1/service` answers `{ "code": "ok", "service": "cfb-online", "proto": 1, "features": ["online"] }` and holds nothing
private (`GET /` answers the same). `features` lists what this service takes beyond the first release of protocol 1; a
launcher that finds no `features`, or no `online` in it, must not send `online`. The launcher asks it first and sends
nothing private to an origin that has not answered so; it never follows a redirect. This guards against a wrong address,
not a hostile server: the trust boundary is HTTPS to the configured endpoint.

`POST /v1/incident` with `Content-Type: application/json` and `{ "op": ..., "proto": 1, ... }`. Every answer is HTTP 200
with `{ "code", "proto": 1, "service": "cfb-online", ... }`.

| op | proof | answer |
| --- | --- | --- |
| `incident.file` | none; `request_id` (32 hex) names the request | `ticket` (`CFB-XXXXXX`), `receipt` (64 hex), `submitted_at`; `dump: "expected"` when a dump was announced. The same `request_id` with the same fields gives the same report back (`replayed`) for 24 hours, without charging the quota (repeats have a limit of their own: 20 burst, 1 per 30 s per address); other fields under it are refused. A report deleted from the dashboard or gone through retention answers its repeats `report_deleted`, with no receipt, until the 24 hours end: only the hashed request id and digest stay for that, and the report is never made again. The service keeps only a salted hash of the request id and the receipt sealed with another hash of it, so its storage alone never yields a receipt, and the request id opens nothing else. |
| `incident.status` | `reports: [{ticket, receipt}]`, at most 50 | the status, message, fixed version and test answer of each report whose receipt matches; others are left out |
| `incident.read` | `ticket`, `receipt` | the stored report (with `online` when it was sent), or `not_found` |
| `incident.feedback` | `ticket`, `receipt`, `revision` (the request's `status_updated_at`), `result` (`fixed` or `not_fixed`) | `stale_request`, `already_answered` or `not_found`; the first answer to a request is final |
| `incident.dump` | `ticket`, `receipt` | `bytes`, `stored` (the confirmed offset), `complete` |
| `incident.dump_end` | `ticket`, `receipt` | `complete`, or `dump_incomplete` / `dump_mismatch` (size, `MDMP` and SHA-256 checked) |

Statuses: `new`, `investigating`, `awaiting_player_test`, `fixed`, `cannot_reproduce`, `duplicate`, `not_a_bug`, `closed`.
Only `fixed` carries a `fixed_version`; the developer message (`player_message`) is kept apart from the status and
survives a status change. `status_updated_at` moves forward on every change, even two in one millisecond, and is the
`revision` a test answer must name: an answer to an older request is `stale_request`, a different second answer
`already_answered`, the same answer again a safe repeat.

`incident.file` may carry an optional `online` object of multiplayer diagnostics. Every member is optional; any other
member, or any other value, is refused as `bad_request` with `detail` naming it (`online.<member>`, or `online` when it is
not an object), and nothing is stored:

| member | values |
| --- | --- |
| `service` | `off`, `connecting`, `connected`, `unavailable` |
| `mode` | `none`, `versus_ranked`, `versus_casual`, `versus_private`, `coop`, `local` |
| `lobby_state` | `none`, `browsing`, `waiting`, `ready`, `in_match`, `finished` |
| `role` | `none`, `host`, `client` |
| `protocol` | integer 0 to 65535 |
| `connect_failure` | `none`, `lobby_unreachable`, `signaling_timeout`, `nat`, `relay_unavailable`, `incompatible`, `full`, `other` |
| `disconnect_reason` | `none`, `leave`, `timeout`, `peer_left`, `lobby_lost`, `desync`, `error` |
| `rtt_ms`, `jitter_ms` | integer 0 to 60000 |
| `packets_sent`, `packets_received`, `packets_lost`, `retransmits` | integer 0 to 1000000000 |
| `sync_failure` | `none`, `checksum`, `timeout`, `version` |

Only enums and bounded counters exist, so no packet, address, room or lobby code, name or credential can be stored. The
diagnostics take part in the repeat check: the same `request_id` must carry the same `online` (member order does not
matter). A request without `online` has exactly the digest it had before, so pending requests of older launchers replay.

Dump bytes go to `POST /v1/incident/dump` (`application/octet-stream`): `"DI"`, version 2, type 1, the ticket (10 bytes),
the receipt (64 bytes), the offset (u64, little-endian), then at most 64 KiB, each chunk at a multiple of 64 KiB.

### What changed for the launcher

Only the identity: the `service` member of every report answer (`/v1/service`, `/`, and every `/v1/incident` and
`/v1/incident/dump` answer) is now `"cfb-online"` instead of `"cfb-reports"`. `proto` stays `1`, `features` stays
`["online"]`, and the paths, request and answer shapes, the dump frame, the ticket format (`CFB-` and six characters) and
the receipt hashing are unchanged, so every receipt a launcher holds keeps working wherever its report is stored. The
launcher's expected service name (`kReportService`, `launcher/incident_report.h`) and its tests must say `cfb-online`.
The lobby's `hello` answer is unchanged. The lobby's old plain-HTTP answer on any path
(`{"service":"cfb-lobby","proto":1,"backend":...}`) is gone: `GET /` now answers the report identity above and other
paths 404; no client read it (the backend version is in the `hello` answer and on the dashboard).

## Limits, retention and abuse protection

Every protection is invisible to a client that behaves.

**Lobby** (limits in memory, `src/lobby/abuse.js`, cost no write):

- **Edge** (`src/lobby/edge.js`): 30 WebSocket upgrades per address group per 60 s (IPv6 per /64) before the Durable
  Object, through the `WS_UPGRADE_LIMITER` rate limit.
- **Connections**: 16 sockets and 20 new accounts per day per address group; text frames of 32 KB.
- **Sign-in**: per account 12 then 1 per 15 s, counted after the secret matched (nobody can lock another account out);
  an unknown lobby protocol (`proto`) or game (`wrong_game`) is refused and counted once per address per 10 minutes.
- **Requests**: 60 burst then 20/s per socket; room operations 30 then 1/s; `room.create` 6 then 1 per 20 s per account
  (20 then 1 per 6 s per address); `room.join` 20 then 1 per 5 s per account; private codes as above; `rooms.list` 6
  then 1 per 5 s per account (60 then 3/s per address); `match.start` 6 then 1 per 30 s; `match.round` 18 then 1/s;
  `match.result` and `score.record` share 12 then 1 per 10 s; ranking reads share 10 then 1 per 3 s;
  `net.report` 10 then 1 per 30 s; `invite.send` 20 then 1 per 3 s per
  account (60 then 1 per 2 s per address, El Chavo Kart's budgets).
- **Writes**: unchanged `udp`, `room.set_internal`, `room.set_external` and `invite.answer` write nothing. A change spends
  a budget of the socket, the account and the address (room data and endpoints 40 then 1/s; friend changes 20 then 1 per
  3 s).
- **Public endpoints**: each new advertised IPv4 of an IPv6 client costs a token of its address (8 then 1 per 30 s).
- **Signaling hygiene**: LAN candidates reach only members behind the same observed address; only private, loopback and
  link-local IPv4 candidates are accepted; a client on IPv4 cannot advertise another address; endpoints go only to
  members of the same room.
- **Relay**: per connection 400 frames/s and 128 KB/s, per room 800 frames/s and 256 KB/s, 1200-byte payloads, a 16-byte
  header whose room token only members know. Past 256 frames over its own budget a sender's relay is off in that room
  (`relay.closed`); 16 malformed frames or 200 stale ones close the connection (1008).
- **Refusals**: more than 30 refused, malformed or unknown-operation requests on one socket, refilled 1 per 2 s, close it
  (1008). Per-socket counts live in the socket's attachment, so a hibernated object does not reset them.

**Reports** (`src/reports/abuse.js`; no separate edge rate limit, so no second rate-limit namespace is needed):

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
  unfinished uploads take no more chunks after 24 hours (`no_dump`) and go at the next trim; a dump goes with its report.
  No address is stored with a report.

## Dashboard

`/admin` is one page for both services, with one sign-in: the token in `CFB_DASHBOARD_TOKEN` (16 characters or more)
sent as `Authorization: Bearer` on every API request. The page keeps it in memory, or in the tab's sessionStorage when
asked; never in a URL, a cookie or localStorage. Every API answers 503 while the secret is missing or shorter than 16
characters, 401 for any other token (compared through SHA-256 digests in constant time), and refuses an `Authorization`
header over 1024 characters unhashed. Pages and answers are `no-store`, same-origin, under a strict Content Security Policy
with no inline script or style. The design is Alienation's dashboard (light, with dark following the system), with
Catherine's branding.

Tabs (all but Bug reports follow the Range selector; days in America/Sao_Paulo):

| tab | shows |
| --- | --- |
| Overview | players online, waiting in a lobby, in matches, active/public/private lobbies, active matches, peak today; connection failures, disconnects and desyncs; period comparison; usage over time and by day; daily totals; abuse counters |
| Online players | players online now (waiting, in matches, relay-capable, peak today); platforms and countries now and by session |
| Active lobbies | open lobbies (public, private: counted only), rooms by players/seats; room lifecycle, failed joins by reason, platforms in multiplayer lobbies; relay usage |
| Active matches | active matches now and the 20 most recent matches (mode, state, start, length) |
| Player statistics | registered identities, unique players today, 7 and 30 days, peak concurrent players; friends and invitations |
| Match statistics | matches started, completed, abandoned, disputed, competitive and co-op; by mode; started by day |
| Client versions | sessions, the online protocol and backend version; players per online protocol; port versions |
| Regional builds | players and rooms per game build, compatibility keys, DLC, builds seen, refused joins and sign-ins by reason |
| Connection failures | connection failures by reason; connection health (rooms with a guest, relay, direct-only) |
| Disconnects | disconnects by reason |
| Desyncs | desyncs by reason |
| Bug reports | statistics of the kept reports (status, player feedback, session end, online mode, launcher version, last 24 hours and 7 days, crashes, minidumps); the list with search, filters (launcher version, game build, date, status, player feedback, crash, online), 50 per page; a report's facts, session end, online diagnostics, test request and answers, status form, log (Copy, Download), minidump download and deletion |

Only collected data is shown: a metric with nothing recorded shows zero or "No data yet". No tab shows a name, Friend Code,
account, address, room or private code, endpoint, match id, receipt or token.

API (all `GET` unless stated):

| path | answer |
| --- | --- |
| `/admin/api/summary` | the lobby's live numbers and today |
| `/admin/api/history?days=1..365` (default 30) | the lobby's daily counts, dimensions, samples and period comparison |
| `/admin/api/incidents` | `{ incidents, kept, stats }`; each row has `online_mode` (`''` without diagnostics) and `session_end` |
| `/admin/api/incidents/<ticket>` (`GET`, `DELETE`) | a report with `online` (object or `null`), `session_end`, `session_end_line`, `player_feedback_last`; or its deletion |
| `/admin/api/incidents/<ticket>/log` | the sanitized log as a download |
| `/admin/api/incidents/<ticket>/dump` | the minidump as a download |
| `/admin/api/incidents/<ticket>/status` (`POST`) | `{ status, fixed_version, player_message }` saved; answers the saved status |

```
curl -H "Authorization: Bearer <token>" https://cfb-online.saulobenigno.workers.dev/admin/api/summary
curl -H "Authorization: Bearer <token>" "https://cfb-online.saulobenigno.workers.dev/admin/api/history?days=90"
curl -H "Authorization: Bearer <token>" https://cfb-online.saulobenigno.workers.dev/admin/api/incidents
```

The lobby's statistics (`src/lobby/metrics.js`) are anonymous aggregate counts: sessions (per platform, version, build and
country), rooms created (and private ones), joins, peaks, closed rooms with their occupancy and lifetime, rooms the relay
carried, matches by state and mode, and the connection reports. Refused joins, relay traffic, friend and invitation
activity, connection reports and the abuse diagnostics are counted in memory and written with the 15-minute diagnostics.

## Bindings, storage and secret

`wrangler.toml`:

- `name = "cfb-online"`, `main = "src/worker.js"`, `compatibility_date = "2025-09-01"`.
- Durable Objects: `LOBBY` -> `CfbLobbyObject`, `REPORTS` -> `CfbReportsObject`, both SQLite-backed, created by the one
  migration `cfb-online-v1` (`new_sqlite_classes = ["CfbLobbyObject", "CfbReportsObject"]`). `cfb-online` is a new Worker
  script, so its migrations start here.
- Rate limit: `WS_UPGRADE_LIMITER`, `namespace_id = "2801"`, 30 per 60 s. The namespace id must be unique among the rate
  limits of the Cloudflare account; Alienation's lobby uses 2701. The report routes need no rate-limit binding.
- Secret: `CFB_DASHBOARD_TOKEN` (required for the dashboard API; nothing else reads it).

Storage: the lobby object holds `accounts`, `registrations`, `friends`, `friend_requests`, `invitations`, `rooms`,
`members`, `matches`, `match_results`, `ratings`, `meta` and the `metrics_*` tables; the report object holds `incidents`,
`incident_tracking`, `incident_requests`, `incident_quota`, `incident_dumps`, `incident_dump_chunks`, `rate_buckets` and
`desk_meta`. Each object creates its own tables when it starts on fresh storage and checks every later change against
`PRAGMA table_info`, so starting again changes nothing (`test/storage.test.js`).

## Schema changes

Every change is made by the object itself when it starts, checked against `PRAGMA table_info` first, so it runs once and
does nothing on later starts. No table is dropped or recreated, no class name changes, and the salt, receipt hashes,
request keys and sealed receipts are untouched, so every receipt and pending request keeps working.

| release | change | old rows |
| --- | --- | --- |
| first (`cfb-reports-v1`) | tables `incidents`, `incident_tracking` (with the `feedback*` columns), `incident_requests` (with `gone`), `incident_quota`, `incident_dumps`, `incident_dump_chunks`, `rate_buckets`, `desk_meta` | – |
| second | `ALTER TABLE incidents ADD COLUMN online TEXT NOT NULL DEFAULT ''` | no diagnostics |
| second | `ALTER TABLE incidents ADD COLUMN session_end TEXT NOT NULL DEFAULT ''` | filled once from each row's own log (`none` when nothing is found), never `''` afterwards |
| `cfb-online` | none: the same tables under the new Worker; its migration tag is `cfb-online-v1` | – |
| lobby, invitations | `ALTER TABLE invitations ADD COLUMN gen INTEGER NOT NULL DEFAULT 0` (lobby object, meta `schema` = 1); meta `invite_gen` | `gen` 0; old rows end at the next sweep, silently unless still pending or accepted |

`test/reports/compat.test.js` files reports, dumps, statuses, answers and a deletion through the code of the first release
(`test/reports/legacy/v1`, copied unchanged from commit 7b22c68), then opens the same storage with this code several
times. Going back to the first release keeps working, except that its `incident.read` would also return the two new
columns as text, and its answers name `cfb-reports`.

## Local development

Node.js 22.15 or later; no Cloudflare account. One process serves everything on one port:

```
node local/server.js                         # ws://127.0.0.1:8790/ lobby, http://127.0.0.1:8790/v1/... and /admin, in memory
node local/server.js --db online.sqlite      # keeps accounts, friends, ratings and reports (rooms are removed at start)
cd server\online; node --test "test/**/*.test.js"
```

Options: `--host <address>` (default `127.0.0.1`), `--port <n>` (default 8790; `0` picks a free one), `--db <file>|:memory:`
(default `:memory:`; one file holds both objects' tables, whose names never collide), `--unlimited` (the report desk
without its limits), `--verbose` (lobby messages, never a secret or code), `--seed-friends <identity.ini>` twice,
`--test-observed-address` (a loopback client may connect to `/?observed=<address>` and be treated as coming from it),
`--test-admin` (the dashboard token comes from `CFB_TEST_ADMIN_TOKEN`, 16 characters or more).

- The first line on stdout is `listening http://<host>:<port>`, printed once everything accepts requests; timestamped log
  lines follow. The C++ report tests read the address from it.
- The dashboard token comes from `CFB_DASHBOARD_TOKEN` (or, with `--test-admin`, `CFB_TEST_ADMIN_TOKEN`), never from
  the command line; without one the dashboard API answers 503. The production Worker never reads `CFB_TEST_ADMIN_TOKEN`.
- Only loopback clients reach `/v1` and `/admin` (others get 403), whatever `--host` is: a non-loopback host such as
  `0.0.0.0` is for LAN lobby clients only. Loopback clients are exempt from the lobby's per-address limits.
- When stdin is a pipe, its end stops the server, so a parent process that closes it stops it; a console or a null stdin
  does not.

How the repository's tests start it:

```
node server/online/local/server.js --port 0 --unlimited                            # tests/report_tests.cpp, CFB_DASHBOARD_TOKEN set
node server/online/local/server.js --host 127.0.0.1 --port <p> --db :memory:       # tools\test.ps1, then ws://127.0.0.1:<p>/
```

## Cloudflare deployment (manual)

Nothing in the repository logs in, stores a token or deploys by itself.

1. Node.js 22.15 or later and Wrangler installed (`npm install -g wrangler`), then `npx wrangler login` once.
2. Check `wrangler.toml` (above): name `cfb-online`, both Durable Objects with the `cfb-online-v1` migration, and
   `WS_UPGRADE_LIMITER` with `namespace_id` 2801.
3. From the repository root: `.\tools\worker.ps1 -DryRun` runs `npx --no-install wrangler deploy --dry-run` in this folder
   (bundles and checks, uploads nothing); `.\tools\worker.ps1` deploys. The script checks `wrangler.toml` (name
   `cfb-online`, the `main` entry point inside this folder), uses the Wrangler already installed (`--no-install` never
   downloads one), never logs in and keeps Wrangler's exit code. `tests\worker_script_tests.ps1` checks it with a
   recording npx. Here, the same by hand: `npx wrangler deploy --dry-run`, then `npx wrangler deploy`.
4. Here: `npx wrangler secret put CFB_DASHBOARD_TOKEN` and paste a long random token, for example from
   `[Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))`. Secrets belong to one Worker:
   the old Workers' tokens do not carry over.
5. Check it: `Invoke-RestMethod https://cfb-online.saulobenigno.workers.dev/v1/service` shows `service: cfb-online`, and the
   dashboard opens at https://cfb-online.saulobenigno.workers.dev/admin.
6. Point the clients at it: `kDefaultLobbyUrl` = `wss://cfb-online.saulobenigno.workers.dev` (players must not need an
   override), and the launcher's report endpoint, once per build folder (the value stays in that folder's
   `CMakeCache.txt`; `-Clean` or a deleted folder forgets it, and `-Release` builds in a folder of its own):
   - development: `cmake -B build\cmake\clang64 -DCFB_REPORT_SERVICE_URL=https://cfb-online.saulobenigno.workers.dev`,
     then `.\tools\build.ps1`;
   - release: `.\tools\build.ps1 -Release` once, then `cmake -B build\cmake\clang64-release
     -DCFB_REPORT_SERVICE_URL=https://cfb-online.saulobenigno.workers.dev`, then `.\tools\build.ps1 -Release` again.
   Before packaging, `cmake -L -N build\cmake\clang64-release | Select-String CFB_REPORT_SERVICE_URL` shows it. Only an
   `https://` origin with nothing after it is taken.

Later versions keep the `cfb-online-v1` migration and add tables and columns only, so deployed data is never reset.

## Migrating from the old cfb-reports Worker (optional)

Durable Object storage belongs to the Worker script that defines the class. `cfb-online` is a new script, so it starts with
**empty** report storage (and an empty lobby). Deploying it changes nothing in the old Workers: `cfb-reports` and its data
stay untouched and readable at its own dashboard (its workers.dev address with `/admin`, presumably
`https://cfb-reports.saulobenigno.workers.dev/admin`) with its own token, and `cfb-lobby` keeps running too. Launchers built for the old addresses keep using the old Workers until they are
rebuilt for `cfb-online`; a report filed on the old Worker stays there, and its receipt works only there.

Moving the old reports into `cfb-online` is possible with a Cloudflare transfer migration, applied by hand, once:

```toml
[[migrations]]
tag = "cfb-online-v2"
transferred_classes = [{ from = "CfbReportsObject", from_script = "cfb-reports", to = "CfbReportsObject" }]
```

What it does and what to know before using it:

- It **moves** the class and every object stored under it out of `cfb-reports` into `cfb-online`. Afterwards the old
  Worker's `REPORTS` binding no longer has a class behind it: the old `/v1` routes and the old `/admin` stop working, and
  the reports are read only through `cfb-online`. Old launchers that still point at `cfb-reports` can no longer send or
  look up reports. It cannot be undone by deleting the migration.
- The objects keep their ids: `cfb-online` still opens its report object by the name `cfb-reports` (`OBJECT_NAME`), so a
  transferred object is the one the Worker uses, and every receipt keeps working (receipt hashing and the salt live in
  that storage).
- **Order matters.** Cloudflare's documentation says the destination class of a rename or transfer migration must not
  exist yet: the migration creates it. The default `wrangler.toml` creates `CfbReportsObject` in `cfb-online-v1`, so once
  that configuration has been deployed, a transfer into `CfbReportsObject` is expected to be refused as a conflict with the
  existing class, whether or not a report was written. To transfer, do it on the **first** deployment of `cfb-online`,
  before any report is written to it: in `cfb-online-v1` keep `new_sqlite_classes = ["CfbLobbyObject"]` only, add the
  `cfb-online-v2` block above, run `.\tools\worker.ps1 -DryRun`, then deploy. If `cfb-online` was already deployed with the
  default configuration, do not try to force it (deleting the new class would destroy whatever it holds); keep reading old
  reports on the old Worker. This was not tried against a live account here: Wrangler's local dry run does not apply
  migrations, so check the current Cloudflare documentation on Durable Object migrations (and whether transfers of
  SQLite-backed classes are supported for your account) before running it, ideally with a throwaway pair of Workers first.
- Secrets do not transfer: run `npx wrangler secret put CFB_DASHBOARD_TOKEN` for `cfb-online` in any case.
- The lobby has nothing to migrate in this sense: accounts, friends and ratings of `cfb-lobby` stay there; a similar
  `transferred_classes` entry for `CfbLobbyObject` (`from_script = "cfb-lobby"`) would follow the same rules.
