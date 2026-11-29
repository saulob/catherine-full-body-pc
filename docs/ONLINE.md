# Online play

Catherine: Full Body's own online versus code runs unchanged: the port answers the console services it calls (NpManager
"A" sign-in, NetCtl, Matching2 "A" rooms and signaling, the DGRAM_P2P socket of libSceNet and the online NpScore boards).
Players meet through the Catherine online service (`server/online`, Worker `cfb-online`, which also takes the bug
reports); game traffic goes directly between their
PCs over UDP, and through the lobby's relay only for a pair that cannot reach each other. Nothing in the game executable
is patched for online play, and with Online play off every import keeps its offline behaviour.

The design follows Alienation PC's production online stack (lobby, relay, peer transport, launcher Online page,
dashboard) as a separate service: its own Worker, Durable Objects, rate-limit namespace, dashboard token and game key.
Alienation's and Dragon's Crown's services are never contacted. No PSN service, account or credential is involved.

Status: implemented and tested headlessly (the lobby's protocol tests and the game's own entry points against a loopback
lobby with modelled players), and played manually between two instances on one PC. See "Testing".

## What the game does online (CUSA14836 1.00, addresses in `cvPS4Network` / `cvPS4UdpSocket`)

- **Modes.** Online versus rooms of two players. The room's searchable int attribute 0x4d is the mode: 0 ranked (the
  search widens rank tier 0x4c by 1, 2, 3, then 9), 1 casual, 2 friend/invite rooms (through the Invitation and Friend
  List dialogs), 3 a mode that skips the online checks. Whether Babel co-op is ever played online is not proven; the
  port does not add any mode.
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
- **Results.** After an online match the game records its result on NpScore boards 600 + tier and 610; a casual round's
  host also records board 505. The port counts each board 505 as one finished round and accepts only boards 600-610 as
  the match's completion. A leave, an owner departure or a seat lost before a final board abandons the match. The port
  never writes the game's result state or sends a result of its own.

## How the port answers it

| Game call | Port |
|---|---|
| sceNpGetState / GetNpId / GetAccountIdA / CheckNpAvailabilityA / GetParentalControlInfoA / CheckPlus | the initial user signed in as the profile's online name and account; no restriction; Plus granted (`src/runtime_np.c`) |
| NetCtl | connected, IP obtained |
| Matching2 context, worlds, rooms, search, member data, kick | the lobby (`src/runtime_matching2.cpp`); callbacks only from `sceNpCheckCallback` |
| SignalingGetConnectionStatus | pending until the member's peer link is connected, then active at the member's own virtual address `127.67.70.<member id>`, port 3658 |
| SignalingGetConnectionInfoA (round trip) | the peer link's measured round trip |
| sceNet socket, bind, sendto, recvfrom (`MSG_PEEK`, `MSG_DONTWAIT`), close | `net::PeerSocket` (`src/runtime_p2p.cpp`): each datagram one authenticated, ordered message, unchanged |
| NpScore RecordScore(Async) | accepted, not stored; boards 600-610 end the running match ("complete") |
| NpScore ranking reads | an empty board; reads by account or friends fail cleanly |
| GetUserInfoListA (a friend's room) | an empty list |
| Invitation / Friend List dialogs | unavailable, as offline |

The game tells peers apart by IPv4 address alone, so each member has its own virtual address; a real address never
reaches the game.

## Who plays together

Players meet only when the lobby's compatibility key is identical: game build, gameplay rate and DLC setting
(`net::compat_key`, for example `cusa14836-1-00-60-base`), plus the online protocol (`net::kOnlineProtocolVersion`).

- **Build.** USA 1.00, EU 1.00 and EU 1.01 share the patched executable family, but their eboots differ and the game
  carries no version in its traffic, so each build meets only itself until a cross-region match is verified.
- **Gameplay rate.** The pad records follow the engine tick. 30 FPS (Original) and 60 FPS (Experimental) players never
  meet: the game's room search never finds a room of the other rate. Two players at the same rate keep the validated
  timing (60 Hz engine, 30 Hz character actions).
- **DLC.** Enable DLC Content changes which characters and content the game can choose, so both players must have the
  same setting; nothing is ever enabled on the other player's PC.
- Language, controller prompts, render resolution and the other display settings never matter.

## Lobby, rooms and matches

`server/online/README.md` has the protocol. In short: one WebSocket per process, rooms of at most two seats, public rooms
searchable by the game's own filters, endpoints exchanged inside a room, a relay for pairs without a direct path. The
owner closing the full room for play starts a match on the lobby; a casual round's board 505 starts it too when the
room-closed update was not seen. The game's result boards complete it; a member leaving or losing its seat first
abandons it. Only a completed ranked match with agreeing win/loss reports would change a rating; `match.result` carries
no winner, so ratings stay at their start value.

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

Inviting from the room screen: while you host it alone, **Y Invite Friend** (Triangle with PlayStation prompts, or the
keyboard key bound to Triangle) shows at the bottom right, left of the game's own Confirm and Return. Triangle is taken
only there, and only while you can offer the seat.

1. Press Y and choose a friend who is in the game, free and on a compatible game (same build, Frame rate, Enable DLC
   Content and online version). Your existing room is used: no other room is made, and the free seat is held for that
   friend. The prompt then shows `SauloB invited`, then `SauloB is joining`.
2. Your friend's game shows **Multiplayer Invitation: SauloA invited you to a match** with **A Accept** and
   **B Decline**, only in the Online menu (never over a match); the game's input is held until the buttons are released.
3. After Accept, your friend chooses **Search**: the friend list answers at once with your room, and the game joins it.

An invitation lasts 60 seconds, and an accepted one must be joined within 60 seconds. Declined, expired and refused
invitations show a short notice. Any request of the game the service does not answer within 60 seconds ends with
Matching2's timeout, so the game leaves its Connecting screen and shows **Connection timed out**; a room waiting for
player 2 never times out. Nothing shows a room, an address or a code.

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
hosted with the game's attributes, a 30 FPS and a DLC player kept apart, a third player refused, signaling to the
member's own address, 1600-byte datagrams both ways with `MSG_PEEK`, member data updates, a match completed by the
result board and one abandoned by a leave, board 505 counting one finished round and never a match, the game joining a searched room (0xa8-byte results), a room closed for play,
malformed calls and shutdown. These tests prove the protocol and the port's answers, not a real
match over the Internet.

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
3. The dashboard (`https://cfb-online.saulobenigno.workers.dev/admin`) shows two players online, then one active match.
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
2. On both PCs: same game build, same Frame rate, same Enable DLC Content; Online play on; different Online names;
   Connection test.
3. PC A: Play, online versus, create a casual room. PC B: Play, online versus, casual search, join.
4. Choose characters and a stage, play the match to its end, then a rematch, then leave.
5. Repeat with PC B on another Internet connection (NAT, relay fallback).
6. In each log look for: `Online: on as`, `Matching2: signed in to the lobby`, `Matching2: created room` /
   `joined room`, `Net: P2P socket ... bound`, `P2P: link ... connected via`, `Matching2: member 0x.. connected`,
   `Online: match started`, `Online: the game recorded its online result`, `Online: match completed`, and the
   `Online session:` lines. On the dashboard: players online, active matches, matches completed.

## Deploying

One Worker, `cfb-online` (`server/online`), serves the lobby (`wss://cfb-online.saulobenigno.workers.dev`), the bug
reports (`https://cfb-online.saulobenigno.workers.dev/v1/...`) and one dashboard (`/admin`, secret
`CFB_DASHBOARD_TOKEN`). `server/online/README.md` has the bindings, the manual deployment (`.\tools\worker.ps1 -DryRun`,
then `.\tools\worker.ps1`) and the optional migration of the reports kept by the retired `cfb-reports` Worker.

Builds take the service from CMake's `CFB_ONLINE_SERVICE_URL` (default `https://cfb-online.saulobenigno.workers.dev`;
empty builds without online play or report sending). A build folder that still holds the retired `CFB_REPORT_SERVICE_URL`
drops it with a warning, and an address of the retired `cfb-reports` or `cfb-lobby` Workers stops the configuration; the
launcher and the game refuse those addresses too.

## Known limits

- No real two-PC match over the Internet has been played yet (the one-PC, two-instance case has).
- The winner of a match is not sent to the lobby, so ratings do not change. The port counts the game's own result boards
  for round and match statistics; no winner, loss or historical score is invented. Ranking reads show an empty board.
- Friend rooms (GetUserInfoListA), the Invitation and Friend List dialogs, NpTus data and voice chat (VoiceQoS is a
  local loopback in this game) stay offline.
- Cross-region and mixed 30/60 FPS matches are refused, not translated.
- Peer datagrams travel on a reliable, ordered link: a lost packet delays the ones behind it by about one round trip.
