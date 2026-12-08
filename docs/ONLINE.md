# Online play

Catherine: Full Body's own online versus code runs unchanged: the port answers the console services it calls (NpManager
"A" sign-in, NetCtl, Matching2 "A" rooms and signaling, the DGRAM_P2P socket of libSceNet and the online NpScore boards).
Players meet through the Catherine online service (`server/online`, Worker `cfb`, which also takes the bug
reports); game traffic goes directly between their
PCs over UDP, and through the lobby's relay only for a pair that cannot reach each other. Nothing in the game executable
is patched for online play, and with Online play off every import keeps its offline behaviour.

The design follows Alienation PC's production online stack (lobby, relay, peer transport, launcher Online page,
dashboard) as a separate service: its own Worker, Durable Objects, rate-limit namespace, dashboard token and game key.
Alienation's and Dragon's Crown's services are never contacted. No PSN service, account or credential is involved.

Status: implemented and tested headlessly (the lobby's protocol tests and the game's own entry points against a loopback
lobby with modelled players), and played manually between two instances on one PC. See "Testing".

## What the game does online (CUSA14836 1.00, addresses in `cvPS4Network` / `cvPS4UdpSocket`)

- **Modes.** Online versus rooms of two players. The room's searchable int attribute 0x4d is the mode: 0 Ranked Match
  (searchable attribute 0x4c carries the rank tier), 1 Casual Match, 2 Friend Match (Make/Search through the friend
  list). Mode 3 exists in the executable but its menu entry is not identified; the port adds no mode. Ranked and Casual
  matchmaking both create a short-lived public room, leave it and search, widening Ranked's tier range by 1, 2, 3, then 9
  (operators 6 ">=" and 4 "<=" on 0x4c, 1 "==" on 0x4d). A friend invitation is a logical matchmaking intent that follows
  those temporary rooms; in Friend Match the host's room is the destination and the invitee joins it directly.
- **Rooms.** CreateJoinRoomA (2 seats, attributes 0x4c, 0x4d, external 0x55 and internal 0x57 with the 0x38-byte room
  description, member 0x59 of 16 bytes), SearchRoom (random order, 20 at most, open and not full), JoinRoomA,
  SetRoomDataInternal (the owner closes the room for play), SetRoomMemberDataInternal, LeaveRoom, KickoutRoomMember.
  The room owner is the session host, the joiner the client.
- **Transport.** One `sceNetSocket("cvPS4UdpSocket", AF_INET, DGRAM_P2P)`, port 3658, vport 12345, read with a one-byte
  `MSG_PEEK|MSG_DONTWAIT` readiness test. Every datagram is 1600 bytes: a header and the last six game messages, each
  stamped, so the game itself tolerates loss and duplicates. libSceRudp is linked but never reached.
- **Synchronization.** Delayed-input lockstep: pad records (buttons and the player's cell) stamped with process time, an
  input delay of one record per 33.3 ms of round trip (from SignalingGetConnectionInfoA), a fatal error at 300 ms, a
  position check against the remote player's records, barrier messages for the script's `PZL_*_SYNC` points, 90 s
  without traffic or 60 s at a barrier as errors. There is no version field.
- **Results.** A casual or friend round's host records board 505; Ranked records its final points on board 600 + tier and
  board 610 (overall). The port starts a lobby match at the native battle start, counts each 505 as a completed round,
  and keeps the finished match for a bounded time because Ranked's 600/610 boards can arrive seconds after the room has
  closed. The native result call site is hooked (only after byte verification) so the winner and the point total are
  correlated with that retained match. Casual and Friend matches complete from their completed rounds when the players
  return to the room or leave normally; Ranked completes from its final board. The game keeps asking for the match's state
  until the lobby reports a terminal one. A disconnect abandons the match, and completed rounds stay recorded. No result
  state is written and no result is invented.

## How the port answers it

| Game call | Port |
|---|---|
| sceNpGetState / GetNpId / GetAccountIdA / CheckNpAvailabilityA / GetParentalControlInfoA / CheckPlus | the initial user signed in as the profile's online name and account; no restriction; Plus granted (`src/runtime_np.c`) |
| NetCtl | connected, IP obtained |
| Matching2 context, worlds, rooms, search, member data, kick | the lobby (`src/runtime_matching2.cpp`); callbacks only from `sceNpCheckCallback` |
| SignalingGetConnectionStatus | pending until the member's peer link is connected, then active at the member's own virtual address `127.67.70.<member id>`, port 3658 |
| SignalingGetConnectionInfoA (round trip) | the peer link's measured round trip |
| sceNet socket, bind, sendto, recvfrom (`MSG_PEEK`, `MSG_DONTWAIT`), close | `net::PeerSocket` (`src/runtime_p2p.cpp`): each datagram one authenticated, ordered message, unchanged |
| NpScore RecordScore(Async) | Ranked boards 600-610 are stored by the lobby and end the running match ("complete"); other boards are accepted, not stored |
| NpScore ranking reads | the stored Ranked boards by range, account or friends; an unpopulated board is a valid empty result. Replay data has no upload service |
| GetUserInfoListA (a friend's room) | the picked friends, with the room each can be joined in |
| Friend List dialog | the launcher's friends (**Join a Friend's Room**) |
| Invitation dialog | unavailable; the port's own invite picker is used |

The game tells peers apart by IPv4 address alone, so each member has its own virtual address; a real address never
reaches the game.

## Who plays together

Players meet only when the lobby's compatibility key is identical: game build, gameplay rate and DLC setting
(`net::compat_key`, for example `cusa14836-1-00-30-base`), plus the online protocol (`net::kOnlineProtocolVersion`).

- **Build.** USA 1.00, EU 1.00 and EU 1.01 share the patched executable family, but their eboots differ and the game
  carries no version in its traffic, so each build meets only itself until a cross-region match is verified.
- **Gameplay rate.** Online multiplayer is 30 FPS (Original) only in 0.1.0: the pad records follow the engine tick and
  online synchronization is validated at 30 FPS alone. With a higher Frame rate `runtime_online_configure` leaves online
  play off before the game's imports are bound (the game sees an offline PSN), the log and the launcher's Online page
  say that online requires 30 FPS, and PLAY needs no Connection test. The compatibility key still carries the engine
  rate (`-30-`, `-60-`, ...): the lobby refuses `room.create`, `room.search`, `room.join` and the other room requests
  from a game whose key names another rate (`frame_rate`), and never pairs or lists such keys. The launcher's link,
  friends and Bug Report are not affected. Single player keeps every Frame rate.
- **DLC.** Enable DLC Content changes which characters and content the game can choose, so both players must have the
  same setting; nothing is ever enabled on the other player's PC.
- Language, controller prompts, render resolution and the other display settings never matter.

## Lobby, rooms and matches

`server/online/README.md` has the protocol. In short: one WebSocket per process, rooms of at most two seats, public rooms
searchable by the game's own filters, endpoints exchanged inside a room, a relay for pairs without a direct path. The
lobby match starts at the native battle start; rounds come from board 505, and a Ranked result comes from boards 600/610
plus the native result hook. A casual or friend session completes from its rounds when the players return to the room or
leave normally, and a disconnect or a room lost during play abandons it. A completed Ranked match with agreeing win/loss
reports changes the rating. Ranked scores are stored per board and account (the newest verified submission for that
board) and read back by the game's own ranking calls, including global, friends and account views; an empty board is a
valid empty result, not a signed-out error. Invited Ranked matches count as completed gameplay, are rated when both
reports agree, and publish the score the game itself recorded.

## Playing online

1. In the launcher's **Online** page, turn **Online play** on and choose an **Online name**.
2. Run the **Connection test** (PLAY waits for one while Online play is on).
3. Press **Play** and use the game's own online versus menus.

### The launcher's Online page

**Online play** is an On/Off switch saved in `cfb.ini` (`online_enabled`). Off, the page shows only the switch, the
launcher closes its link to the online service (no presence, no friends, no Lobby) and the game it starts makes no
online connections. On, three tabs follow:

- **Settings**: Online name, friend code, Connection test and connection status.
- **Friends**: requests to accept or decline, adding a friend by code, outgoing requests, your friends with their status
  (online, in a room, platform, version, and Incompatible when they run another build family or online protocol).
- **Lobby**: a list of players, not rooms, for meeting players and making friends. **Show me in Lobby**
  (`show_in_lobby`, off by default) lists you under your Online name while the launcher or the game is online; only a
  player shown in the Lobby sees **Players in Lobby**. Each row shows a name, the version (Version unknown when the
  client did not say) and, when the service says, the platform and Incompatible; Other version marks another port
  version. Requests to answer come first (Accept / Decline), then requests you sent (Request sent), friends (Friend) and
  everyone else (Send friend request). **Refresh lobby** reads the list again (at most every 5 s; otherwise every 5
  min, and at once after a friend change) and Updated ... min ago says when it was read. The list says when it is empty
  or when the Lobby is not available. Rows carry an opaque listing handle (`lobby.publish` / `lobby.list`), never an
  account id, an address or a friend code; the service drops a listing within 75 s of its socket going quiet.

Public matchmaking is the game's own: the launcher has no match codes and no room list.

While the launcher is shown, its switch decides for the launcher and the game: an inherited `CFB_ONLINE` is removed from
the launcher's process (logged as `CFB_ONLINE ignored`), so the game started by Play uses the saved value. `CFB_ONLINE`
stays a developer override for launches without the launcher (`show_launcher = 0`).

### Make, Search and inviting a friend

In this game the room menu's **Search** is a friend search: it opens the friend list and joins the room of the friend you
pick. The port answers that native flow with your launcher friends (`sceNpFriendListDialogOpenA`, then
`sceNpMatching2GetUserInfoListA` with the friend's room, `GetRoomDataExternalList` and the game's own `JoinRoomA`).

1. One player chooses **Make**: the game opens a room and shows its room screen (Puzzle / Character / Stage Select, OK,
   "Waiting for player 2 to join").
2. The other player chooses **Search**: a **Join a Friend's Room** list shows your friends; those waiting in a room you
   can join are selectable. A joins, B goes back (nothing is requested). The game then joins that room itself.

The **Invite Friend** shortcut follows the launcher's **Text Language** setting. It appears to the left of Confirm and Return,
with the yellow Xbox **Y** sprite or the original PlayStation Triangle sprite before the label. On a keyboard, use the
key bound to Triangle. It is offered while Ranked Match or Casual Match is
highlighted in the Online menu, throughout that mode's **Waiting for opponent** screen, including the switches between
its temporary host and search rooms, and while the host is alone on the final Friend Match room screen (Puzzle /
Character / Stage Select, OK). In Friend Match the shortcut is hidden during room creation, loading and the individual
selection screens. It is also hidden during gameplay, during results, for a guest, or when the room is full.
The native Online-menu screen and its highlighted entry are read through a verified hook; without that hook the shortcut
appears once matchmaking has started.

1. In the Online menu, while waiting or alone in your Friend Match room, press Y and choose a friend who is in the game,
   free and on a compatible game (same build, Frame rate, Enable DLC Content and online version). The picker lists every
   accepted friend with its current status; unavailable friends stay visible but cannot be selected. Before the mode has
   started the choice is held until you start the highlighted Ranked/Casual mode; the invitation then uses that mode's
   first temporary room. A Friend Match invitation uses the room already on screen. The friend's free seat is reserved,
   and a Ranked/Casual invitation follows each temporary room the matchmaking cycle creates.
2. Your friend's game shows **Multiplayer Invitation** with **A Accept** and **B Decline** in any safe menu (main menu,
   mode selection, Online menu, Ranked and Casual menus, Options, Ranking and an unused waiting room), not only in the
   Online menu. The popup never appears over gameplay, results, loading, saving or another unsafe transition, and its
   Accept/Decline presses do not reach the menu underneath.
3. After Accept, the port leaves the current safe menu and enters the invited mode. For Ranked or Casual the game's room
   search joins the reserved room. For Friend Match the game enters Friend Match and its native room choice is already
   resolved to the inviter: Make and Search both join the inviter's room, and Search's friend list is preselected. No
   manual friend search is needed. The invitation destination is updated automatically if the host's temporary room was
   replaced. While the host waits, the prompt reads **Waiting for <name> to finish setup**; once the guest is in the
   room it reads **<name> is joining**, and **Preparing...** while the native room setup completes.

An invitation lasts 60 seconds, and an accepted one must be joined within 60 seconds. Declined, expired and cancelled
invitations clear the prompt and any destination. Any request of the game the service does not answer within 60 seconds
ends with Matching2's timeout, so the game leaves its Connecting screen and shows **Connection timed out**; a room waiting
for player 2 never times out. Nothing shows a room, an address or a code.

The game's own room screen can lead to another matchmaking mode without its LeaveRoom call. The port releases that
previous seat first (the lobby keeps one room per player), then sends the game's create or join on the same ordered
link, so the next mode never fails with `in_room` and a late answer for the old room is ignored.

Each room session owns the shared UDP transport in turn. The game may keep the previous P2P socket open after a session
and then create and bind a new one; the new socket takes the transport over, the old descriptor stops receiving, links
and link counters start fresh, and the next session sends and receives normally. A successful invited join is consumed by
the two intended accounts, so it cannot later expire or report that the friend did not answer.

Friend status is published by the game itself and expires if it stops updating: **Available** in the main menu, mode
selection, Online menu, Options, Ranking, while waiting for an opponent and while a Friend Match host is alone in its room;
**Busy** for loading, preparation, saving and results; **Playing** for Story, Babel, Colosseum and online
Ranked/Casual/Friend gameplay (a pause menu does not make a match interruptible); **Offline** when no game session is
present. The lobby re-checks availability when an invitation is sent and accepted, so a friend who starts playing first
is refused rather than interrupted.

## Settings (`cfb.ini`)

| Key | Variable | Default | Meaning |
|---|---|---|---|
| `online_enabled` | `CFB_ONLINE` (launches without the launcher only) | 0 | Online play |
| `show_in_lobby` | - | 0 | Show me in Lobby |
| `online_name` | `CFB_ONLINE_NAME` | `Player` | Online name |
| `online_udp_port` | `CFB_UDP_PORT` | 0 | 0: 3658, or any free port |
| `online_stun` | `CFB_STUN` | Cloudflare and Google STUN | `off` disables |
| - | `CFB_ONLINE_SERVICE_URL` | the build's service | development override of the lobby, for example `http://127.0.0.1:8790` |
| - | `CFB_UPNP` | 1 | `0` leaves the router alone |

The online identity is `online_identity.ini` in the profile: a random account id and a 32-byte secret, made on first use;
the lobby stores only a hash of the secret. With Online play off no link opens, no presence is sent and no request is
made; a lobby that cannot be reached never stops the game from starting.

## Diagnostics and bug reports

For a timing comparison on the USA build, set `CFB_DEV_GAMEPLAY_PROBE=1` before starting both clients. The
`Online timing` line reports the first observed out-of-tolerance position check and the first observed
native fault flag in each round, with both consumed pad-record timestamps and the native input delay in records and
microseconds. It samples after a native battle update.
Use the round and timestamps to compare the two logs. The game can diverge before its position check reaches the
reported tolerance.

The game log names each step (`Online: on as ...`, `Matching2: created room ...`, `Matching2: member 0x20 connected`,
`Online: match started`, `Online: match completed`). An `Online session:` line (service, mode, lobby state, role,
protocol, connection failure, disconnect reason, round trip, datagram counters) is written when a peer connects and at
exit; the Bug Report page sends it as the report's `online` object when the report service supports it, never an
address, code, key or packet.

## Testing

Headless (no game, no window, nothing beyond 127.0.0.1):

```
cd server\online; node --test
tools\test.ps1      # everything, with a loopback lobby for cfb-online-hle-tests
```

`cfb-online-hle-tests` drives the game's entry points as `cvPS4Network` does against a real loopback lobby while other
players use the lobby protocol and their own peer sockets: an unreachable lobby, context start, worlds, a casual room
hosted with the game's attributes, a 60 FPS game refused by the lobby and a DLC player kept apart, a third player refused, signaling to the
member's own address, 1600-byte datagrams both ways with `MSG_PEEK`, member data updates, Ranked and Casual invitations
before matchmaking and while waiting, an invitation following a replaced temporary room, a Friend Match host inviting
from its room and the guest joining it, an invited guest's native Make joining the intended room directly with no
temporary room or public search, a match completed by verified rounds and one abandoned by a disconnect, five and two
completed rounds keeping their counts, board 505 starting a match and never counting a room in preparation, the game
joining a searched room (0xa8-byte results), a room closed for play, Ranked Match's tier and mode attributes with the
filters of its latest logs (operators 6, 4 and 1), a higher tier left out until the bound widens, repeated Ranked
create/leave/search cycles, a room held from another mode released before the next create, malformed calls and shutdown.
These tests prove the protocol and the port's answers, not a real match over the Internet.

### Two instances on one PC

Each instance has its own user folder (settings, saves, caches, online identity, trophies, reports), its own logs and its
own UDP port, and both use the production service:

```
.\tools\online-instance.ps1 -Name a -ForceOnline -OnlineName SauloA -Build CUSA14836-1.00
.\tools\online-instance.ps1 -Name b -ForceOnline -OnlineName SauloB -Build CUSA14836-1.00
```

- Instance `a` uses `user\test-client-a` and `build\logs\test-client-a`, instance `b` the same with `b`. The first start
  copies `cfb.ini` and `savedata` from `user\` (`-CopyFrom` names another folder), so both start with the same Frame
  rate and Enable DLC Content and can meet; later starts keep the instance's own files, and nothing is ever reset or
  copied back. The online identity is made in each instance's folder on first use, so the two are separate players.
- `-Build <title ID>-<version>` (`CUSA14836-1.00`, `CUSA15036-1.00`, `CUSA15036-1.01`) pins the instance to that prepared
  build through `CFB_GAME_BUILD`, set for that instance only: the build must be complete and its boot image made from
  that build's eboot.bin, its launcher and game use it whatever another instance activates, installing is off, and the
  game stops if the loaded image is another build. Without `-Build` an instance follows the active build. The prepared
  folders are shared, never copied.
- `-ForceOnline` writes `online_enabled = 1` into that instance's own `cfb.ini` before the start (only that file; every
  other line, comment and encoding kept), so the instance starts online and its launcher can still turn Online play
  off. The script never passes `CFB_ONLINE` on, so a variable left in the shell cannot undo the launcher's switch.
  `-OnlineName` sets the Online name for that run (`CFB_ONLINE_NAME`). `CFB_ONLINE_SERVICE_URL`, set by the caller,
  still selects a development service.
- The first instance binds UDP 3658; the second gets another port from the system (`P2P: UDP port 3658 is in use`), and
  each maps and removes only its own UPnP port. Both share one address, so they connect through their LAN candidates;
  the lobby tells them apart by account, never by address.
- Each launcher and game window shows the instance (`Catherine: Full Body [a]`), and each log starts with
  `Instance: a, user folder ..., logs ...` and `Online: on as SauloA, build CUSA14836-1.00, gameplay ..., DLC ...,
  lobby ..., UDP port ...`, then `Net: P2P socket ... bound ... to UDP <port>`. The game keeps running and exchanging
  traffic while its window is in the background; the keyboard and controllers go to the window that has the focus, so
  click a window before using it.

A match:

1. Run both commands, each in its own terminal; each opens its launcher. Run the Connection test in each, then Play.
2. In `a`: online versus, create a casual room. In `b`: online versus, casual search, join `SauloA`'s room.
3. The dashboard (`https://cfb.saulobenigno.workers.dev/admin`) shows two players online, then one active match.
4. Choose characters and a stage and play the match to its end; the dashboard then counts a completed match.
5. Close either window: the other keeps running and its log shows `Matching2: member 0x.. left`; how its game reacts
   to the partner leaving is the game's own. Close the other when done.
6. Logs: `build\logs\test-client-a\catherine_full_body_NNN.log` and `build\logs\test-client-b\...`. Look for the lines of
   step 6 below.

This checks the production Worker, identities, presence, matchmaking, signaling, the P2P socket and gameplay. It does not
check NAT traversal: that needs two PCs on unrelated Internet connections.

### Manual test on two PCs

1. Deploy the service (below) or run `node server\online\local\server.js --host 0.0.0.0` on a LAN PC and set
   `CFB_ONLINE_SERVICE_URL=http://<that PC>:8790` on both players.
2. On both PCs: same game build, Frame rate 30 FPS (Original), same Enable DLC Content; Online play on; different Online names;
   Connection test.
3. PC A: Play, online versus, create a casual room. PC B: Play, online versus, casual search, join.
4. Choose characters and a stage, play the match to its end, then a rematch, then leave.
5. Repeat with PC B on another Internet connection (NAT, relay fallback).
6. In each log look for: `Online: on as`, `Matching2: signed in to the lobby`, `Matching2: created room` /
   `joined room`, `Net: P2P socket ... bound`, `P2P: link ... connected via`, `Matching2: member 0x.. connected`,
   `Online: match started`, `Online: the game recorded its online result`, `Online: match completed`, and the
   `Online session:` lines. On the dashboard: players online, active matches, matches completed.

## Deploying

One Worker, `cfb` (`server/online`), serves the lobby (`wss://cfb.saulobenigno.workers.dev`), the bug reports
(`https://cfb.saulobenigno.workers.dev/v1/...`) and one dashboard (`/admin`, secret `CFB_DASHBOARD_TOKEN`). It replaces
the `cfb-online` and `cfb-reports` Workers and starts empty: nothing is transferred from them.
`server/online/README.md` has the bindings, the deployment and the deletion of the former Workers. The deployment
commands are:
- `.\tools\worker.ps1 -DryRun`: bundles and checks the Worker, uploads nothing;
- `.\tools\worker.ps1`: the first deployment and every later one; when `cfb` has no `CFB_DASHBOARD_TOKEN` yet, the
  script asks for it (masked, typed twice) and passes it to Wrangler on its standard input;
- `.\tools\worker.ps1 -ConfigureSecret`: only the missing secret, without deploying again.

Builds take the service from CMake's `CFB_ONLINE_SERVICE_URL` (default `https://cfb.saulobenigno.workers.dev`; empty
builds without online play or report sending). A build folder that kept the former default `cfb-online` moves to `cfb`
with a message; one that still holds the retired `CFB_REPORT_SERVICE_URL` drops it with a warning; any other address of
the retired `cfb-online`, `cfb-reports` or `cfb-lobby` Workers stops the configuration. The launcher and the game refuse
those addresses too.

## Known limits

- No real two-PC match over the Internet has been played yet (the one-PC, two-instance case has).
- Ranked results are inferred from the game's native result hook and boards 600/610. The score is the game's own point
  total, not a win count; a board is stored as the newest verified submission for that account and board. Invited Ranked
  matches are rated and published like public ones. A result whose native context cannot be correlated is refused, never
  attached to a later match.
- The native hooks (Online menu, matching, title/mode selection, scene transition, puzzle, battle, options, ranking and
  the Ranked result site) are installed only after their exact bytes match CUSA14836 1.00. Other builds get the
  compatibility fallbacks described above; no USA offset is used unverified.
- CUSA15036 1.00 and 1.01 verify the `puzzleSettingTask` room state before enabling the Friend Match shortcut. If the
  verification fails, Make and Search remain available.
- Automatic joining from Options and Ranking uses the game's own save/exit and ranking branches; if a future build
  changes those objects, acceptance falls back to the previous manual flow instead of forcing a scene change.
- Offline gameplay is advertised as a generic busy state unless the native mode is verified; it is never advertised as
  available. The system Invitation dialog, NpTus data, ranking replay uploads and voice chat (VoiceQoS is a local
  loopback in this game) stay offline.
- Cross-region matches and any game above 30 FPS are refused, not translated.
- The native Online-menu highlight used by Invite Friend before matchmaking is hooked only in CUSA14836 1.00; on the EU
  builds the shortcut appears once Ranked/Casual matchmaking has started. A Ranked invitation still follows the game's
  tier window: friends whose tiers do not overlap meet only if the native search widens enough.
- A lobby match starts at verified native gameplay, not at a connected room or a room closed for preparation. A
  disconnect before gameplay therefore records no match.
- Peer datagrams travel on a reliable, ordered link: a lost packet delays the ones behind it by about one round trip.
