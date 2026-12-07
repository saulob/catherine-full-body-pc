// The private dashboard (/admin) of both services: a static shell, its stylesheet and script, served same-origin under a
// strict CSP. The script keeps the token in memory, in this tab's sessionStorage only when asked, and sends it as a Bearer
// header. Everything a report or a metric holds is shown with textContent, never as markup.
export const ADMIN_HTML = String.raw`<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="referrer" content="no-referrer">
<meta name="robots" content="noindex, nofollow">
<title>Catherine: Full Body PC · Online Admin</title>
<link rel="stylesheet" href="/admin/app.css">
</head>
<body>
<header id="top" class="top">
  <div class="top-bar">
    <h1>Catherine: Full Body PC · Online Admin</h1>
    <div id="session" class="session" hidden>
      <button id="menu-button" type="button" class="icon-button" aria-label="Dashboard session menu" aria-haspopup="true" aria-expanded="false" aria-controls="session-menu"><span class="bars" aria-hidden="true"></span></button>
      <div id="session-menu" class="menu" role="menu" aria-label="Dashboard session" hidden>
        <p class="menu-title">Dashboard session</p>
        <p id="session-state" class="muted"></p>
        <button id="signout" type="button" role="menuitem" class="quiet">Sign out</button>
      </div>
    </div>
  </div>
  <p class="muted">Online: anonymous aggregate statistics of the lobby, days in America/Sao_Paulo. Bug reports: what players sent from the launcher.</p>
</header>
<main id="main">
  <form id="login" class="panel login" autocomplete="off">
    <label for="token">Dashboard token</label>
    <input id="token" type="password" autocomplete="off" spellcheck="false" required>
    <label class="check"><input id="remember" type="checkbox"> Keep for this tab</label>
    <button type="submit">Open dashboard</button>
    <p id="login-error" class="error" role="alert"></p>
  </form>
  <section id="dash" hidden>
    <nav class="tabs" role="tablist" aria-label="Admin sections">
      <button id="tab-dashboard" type="button" role="tab" aria-selected="true" aria-controls="view-dashboard">Dashboard</button>
      <button id="tab-bugs" type="button" role="tab" aria-selected="false" aria-controls="view-bugs">Bugs <span id="bug-new-count" class="tab-count" title="Reports with status New">–</span></button>
    </nav>
    <div id="view-dashboard" role="tabpanel" aria-labelledby="tab-dashboard">
    <div id="metrics-toolbar" class="toolbar">
      <label for="range">Range</label>
      <select id="range">
        <option value="7">7 days</option>
        <option value="30" selected>30 days</option>
        <option value="90">90 days</option>
        <option value="365">365 days</option>
      </select>
      <button id="refresh" type="button">Refresh</button>
      <span id="status" class="muted" role="status"></span>
    </div>
    <div class="cards">
      <div class="card" tabindex="0" data-help="Players connected to the online service right now, counted once per connected account"><span class="label">Online now</span><span id="c-online" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Players seated in a lobby whose match has not started"><span class="label">Waiting in a lobby</span><span id="c-waiting" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Players seated in a lobby with an active match"><span class="label">In matches</span><span id="c-in-matches" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Lobbies (two-seat rooms) currently open, public and private"><span class="label">Active lobbies</span><span id="c-rooms" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Open lobbies a search can find"><span class="label">Public lobbies</span><span id="c-public" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Open lobbies entered only with their code or an invitation; never listed"><span class="label">Private lobbies</span><span id="c-private" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Matches started and not yet completed, abandoned or disputed"><span class="label">Active matches</span><span id="c-matches" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Highest number of players online at the same time today"><span class="label">Peak today</span><span id="c-peak" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Connections that went online today (America/Sao_Paulo); a reconnect within ten minutes of a counted session is not counted again"><span class="label">Sessions today</span><span id="c-sessions-today" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Matches started today (America/Sao_Paulo), whatever their result"><span class="label">Matches today</span><span id="c-matches-today" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Joins into a lobby that succeeded today (America/Sao_Paulo)"><span class="label">Successful joins today</span><span id="c-joins-today" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Highest number of players online at the same time on any day of the selected range"><span class="label">Peak online, range</span><span id="c-peak-range" class="value">–</span></div>
    </div>
    <h2 class="section">Period comparison</h2>
    <div class="panel">
      <p id="compare-note" class="muted"></p>
      <div class="scroll"><table id="compare"></table></div>
    </div>
    <h2 class="section">Historical activity</h2>
    <div class="panel">
      <h2>Usage over time</h2>
      <p class="muted">Highest value in each 15-minute interval; kept for 90 days.</p>
      <div id="usage" class="chart"></div>
    </div>
    <div>
      <div class="panel"><h2>Sessions by day</h2><div id="h-sessions" class="chart"></div></div>
      <div class="panel"><h2>Rooms created by day</h2><div id="h-rooms" class="chart"></div></div>
      <div class="panel"><h2>Successful joins by day</h2><div id="h-joins" class="chart"></div></div>
      <div class="panel"><h2>Peak online by day</h2><div id="h-peak-online" class="chart"></div></div>
      <div class="panel"><h2>Peak in rooms by day</h2><div id="h-peak-rooms" class="chart"></div></div>
    </div>
    <div class="panel">
      <h2>Daily totals</h2>
      <div class="scroll"><table id="daily"></table></div>
    </div>
    <section id="section-players" class="dash-group" aria-label="Online players">
    <h2 class="section">Online players</h2>
    <div class="panel">
      <p class="muted">Accounts with an open connection right now, counted once each.</p>
      <div class="cards" id="online-cards"></div>
    </div>
    <h2 class="section">Platforms and countries</h2>
    <div class="grid">
      <div class="panel"><h2>Platform</h2><div id="d-platform"></div></div>
      <div class="panel"><h2>Country</h2><div id="d-country"></div></div>
    </div>
    </section>
    <section id="section-lobbies" class="dash-group" aria-label="Active lobbies">
    <h2 class="section">Active lobbies</h2>
    <div class="panel">
      <p class="muted">Two-seat rooms open now. Private lobbies are counted only: never listed, and their codes are never stored or shown.</p>
      <div class="cards" id="lobby-live-cards"></div>
      <div class="grid">
        <div id="d-room-players"></div>
      </div>
    </div>
    <h2 class="section">Room lifecycle</h2>
    <div class="panel">
      <p id="activity-note" class="muted"></p>
      <div class="cards" id="activity"></div>
      <div class="grid">
        <div id="d-occupancy"></div>
        <div id="d-lifetime"></div>
        <div id="d-join-failed"></div>
      </div>
      <h2>Platforms in multiplayer lobbies</h2>
      <p id="platform-note" class="muted"></p>
      <div class="cards" id="platform-cards"></div>
      <div id="d-mix"></div>
    </div>
    <h2 class="section">Relay usage</h2>
    <div class="panel">
      <p id="relay-note" class="muted"></p>
      <div class="cards" id="relay-cards"></div>
    </div>
    </section>
    <section id="section-matches" class="dash-group" aria-label="Active matches">
    <h2 class="section">Active matches</h2>
    <div class="panel">
      <p class="muted">Matches started and not yet completed, abandoned or disputed, and the 20 most recent matches. No player, room or match id is shown.</p>
      <div class="cards" id="active-match-cards"></div>
      <div class="dist"><h3>Recent matches</h3></div>
      <div id="recent" class="scroll"></div>
    </div>
    </section>
    <section id="section-player-stats" class="dash-group" aria-label="Player statistics">
    <h2 class="section">Player statistics</h2>
    <div class="panel">
      <p class="muted">Unique players count accounts, not sessions: an account seen in the window, or connected now.</p>
      <div class="cards" id="players-cards"></div>
    </div>
    <h2 class="section">Friends</h2>
    <div class="panel">
      <p id="friends-note" class="muted"></p>
      <div class="cards" id="friend-cards"></div>
    </div>
    </section>
    <section id="section-match-stats" class="dash-group" aria-label="Match statistics">
    <h2 class="section">Match statistics</h2>
    <div class="panel">
      <p id="matches-note" class="muted"></p>
      <div class="cards" id="matches-cards"></div>
      <div class="grid">
        <div id="d-match-mode"></div>
      </div>
    </div>
    <div class="panel"><h2>Matches started by day</h2><div id="h-matches" class="chart"></div></div>
    </section>
    <section id="section-versions" class="dash-group" aria-label="Client versions">
    <h2 class="section">Client versions</h2>
    <div class="panel"><div id="d-version"></div></div>
    <h2 class="section">Lobby health</h2>
    <div class="panel">
      <p class="muted">Sessions and who is connected now. They describe the service, not players.</p>
      <div class="cards" id="lobby-cards"></div>
      <div class="grid">
        <div id="d-protocol"></div>
      </div>
    </div>
    </section>
    <section id="section-builds" class="dash-group" aria-label="Regional builds">
    <h2 class="section">Regional builds</h2>
    <div class="panel">
      <p class="muted">The regional builds players run (CUSA14836 and CUSA15036), the compatibility keys that let builds meet, and the DLC.</p>
      <div class="grid">
        <div id="d-build"></div>
        <div id="d-compat"></div>
        <div id="d-dlc"></div>
        <div id="d-room-build"></div>
        <div id="d-builds-seen"></div>
      </div>
      <div id="rejects"></div>
    </div>
    </section>
    <h2 class="section">Connection problems</h2>
    <div class="panel">
      <p class="muted">Connection failures, disconnects and desyncs as clients reported them in the selected range; counts only. Their reasons follow in the sections below.</p>
      <div class="cards" id="net-cards"></div>
    </div>
    <section id="section-failures" class="dash-group" aria-label="Connection failures">
    <h2 class="section">Connection failures</h2>
    <div class="panel">
      <p class="muted">Connections between two players that never started, by the reason the client reported; counts only.</p>
      <div id="net-connect"></div>
    </div>
    <h2 class="section">Connection health</h2>
    <div class="panel">
      <p id="health-note" class="muted"></p>
      <div class="cards" id="health"></div>
    </div>
    </section>
    <section id="section-disconnects" class="dash-group" aria-label="Disconnects">
    <h2 class="section">Disconnects</h2>
    <div class="panel">
      <p class="muted">Connections between two players that ended early, by the reason the client reported; counts only.</p>
      <div id="net-disconnect"></div>
    </div>
    </section>
    <section id="section-desyncs" class="dash-group" aria-label="Desyncs">
    <h2 class="section">Desyncs</h2>
    <div class="panel">
      <p class="muted">Matches whose two simulations disagreed, by the reason the client reported; counts only.</p>
      <div id="net-desync"></div>
    </div>
    </section>
    <h2 class="section">Abuse protection</h2>
    <details class="panel">
      <summary>Protection counters</summary>
      <div id="abuse"></div>
    </details>
    <div class="panel notes">
      <h2>How to read this</h2>
      <ul>
        <li>A session is one connection of a launcher or game that went online. A reconnect within ten minutes of a counted
          session does not count again. Unique players are accounts, counted once however many sessions they had.</li>
        <li>A lobby is a two-seat room. Waiting players sit in a lobby without an active match; players in matches sit in a
          lobby whose match the owner started.</li>
        <li>A match is completed only when both players report results that agree (a win against a loss, or a draw both ways);
          results that disagree make it disputed. Leaving or losing the connection past the 30-second grace before
          reporting abandons it, and a match still open after two hours is abandoned.</li>
        <li>Country comes from Cloudflare and is stored only as a daily count. Unknown: Cloudflare did not say.</li>
        <li>A lobby is counted when its last seat is gone; lifetime runs from creation to that moment and includes the seat grace.</li>
        <li>Relay rooms are rooms in which the relay forwarded at least one frame; the lobby cannot see peer-to-peer traffic itself.</li>
        <li>Period comparison sets the selected range (including today so far) against the same number of days before it.
          No percentage is shown when the earlier period has nothing to compare with.</li>
        <li>The statistics store no names, Friend Codes, accounts, addresses, room codes, endpoints or tokens. Bug reports
          hold what a player chose to send, never an address; the newest 500 are kept.</li>
      </ul>
    </div>
    </div>
    <div id="view-bugs" role="tabpanel" aria-labelledby="tab-bugs" hidden>
      <div class="panel">
        <h2>Statistics</h2>
        <div id="bug-stats" class="stats" role="group" aria-label="Report statistics"></div>
        <details class="stats-more">
          <summary>More statistics</summary>
          <div id="bug-stats-more" class="stats-tables"></div>
        </details>
      </div>
      <div class="panel">
        <div class="bug-filters" role="group" aria-label="Report filters">
          <div class="field field-search"><label for="bug-search">Search</label><input id="bug-search" type="search" autocomplete="off" spellcheck="false" placeholder="Report ID, description, build, system"></div>
          <div class="field"><label for="bug-version">Launcher version</label><select id="bug-version"></select></div>
          <div class="field"><label for="bug-build">Game build</label><select id="bug-build"></select></div>
          <div class="field"><label for="bug-day">Date</label><input id="bug-day" type="date"></div>
          <div class="field"><label for="bug-status-filter">Status</label>
          <select id="bug-status-filter">
            <option value="">All statuses</option>
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
          </select></div>
          <div class="field"><label for="bug-feedback-filter">Player feedback</label>
          <select id="bug-feedback-filter">
            <option value="">All</option>
            <option value="pending">Awaiting response</option>
            <option value="fixed">Player confirmed fixed</option>
            <option value="not_fixed">Still happening</option>
          </select></div>
          <div class="field"><label for="bug-crash-filter">Crash</label>
          <select id="bug-crash-filter">
            <option value="">All</option>
            <option value="crash">Crashed</option>
            <option value="dump">Minidump stored</option>
            <option value="none">No crash</option>
          </select></div>
          <div class="field"><label for="bug-online-filter">Online</label>
          <select id="bug-online-filter">
            <option value="">All</option>
            <option value="session">In an online mode</option>
            <option value="sent">Diagnostics sent</option>
            <option value="none">No diagnostics</option>
          </select></div>
          <div class="bug-filter-actions">
            <button id="bug-refresh" type="button">Refresh</button>
            <span id="bug-count" class="bug-count" role="status"></span>
          </div>
        </div>
        <p id="bug-list-note" class="bug-list-note" role="status"></p>
        <div id="bug-list-scroll" class="scroll bug-list" tabindex="0" role="region" aria-label="Bug reports"><table id="bug-list"></table></div>
        <div class="pager" role="group" aria-label="Report pages">
          <button id="bug-prev" type="button" class="quiet">Previous</button>
          <span id="bug-page" class="bug-count"></span>
          <button id="bug-next" type="button" class="quiet">Next</button>
        </div>
      </div>
      <div id="bug-detail" class="panel bug-detail" hidden>
        <a id="bug-back" class="back-link" href="#bug-list-scroll">Back to report list</a>
        <div class="toolbar bug-header">
          <h2 id="bug-title" tabindex="-1"></h2>
          <button id="bug-download" type="button">Download log</button>
          <button id="bug-download-dump" type="button" hidden>Download minidump</button>
          <button id="bug-copy" type="button" class="quiet">Copy log</button>
          <span id="bug-note" class="muted" role="status"></span>
          <button id="bug-close" type="button" class="quiet bug-close">Close report</button>
        </div>
        <p id="bug-text" class="bug-text"></p>
        <dl id="bug-facts" class="bug-facts"></dl>
        <div id="bug-online" class="bug-online" hidden>
          <h3>Online diagnostics</h3>
          <p class="muted">Sent by the launcher with the report: states and counters only, never addresses, codes or packets.</p>
          <dl id="bug-online-facts" class="bug-facts"></dl>
        </div>
        <details id="bug-gameplay" class="bug-gameplay" hidden open>
          <summary>Gameplay diagnostics</summary>
          <p class="muted">Read from the sent log: its session line, puzzle capture sections and TIMING VALIDATION. The encoded capture stays in the downloaded log (scripts/puzzle_capture.py --verify reads it).</p>
          <dl id="bug-gameplay-facts" class="bug-facts"></dl>
          <details id="bug-anomalies-part" class="bug-part"><summary id="bug-anomalies-title">Detected anomalies</summary><pre id="bug-anomalies" class="bug-log"></pre></details>
          <details class="bug-part"><summary>Timing summary</summary><pre id="bug-timing" class="bug-log"></pre></details>
          <details class="bug-part"><summary>Block occupancy</summary><pre id="bug-occupancy" class="bug-log"></pre></details>
        </details>
        <h3>Report status</h3>
        <div class="bug-status-form">
          <label for="bug-status">Status</label>
          <select id="bug-status">
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
          </select>
          <p id="bug-status-meaning" class="muted"></p>
          <div id="bug-feedback" class="bug-feedback" hidden>
            <h3>Player feedback</h3>
            <p id="bug-feedback-state" class="bug-feedback-state"></p>
            <dl id="bug-feedback-facts" class="bug-facts"></dl>
          </div>
          <div id="bug-fixed-field" class="bug-status-field" hidden>
            <label for="bug-fixed">Fixed in version</label>
            <input id="bug-fixed" type="text" maxlength="32" autocomplete="off" placeholder="0.2.0">
          </div>
          <div class="bug-status-field">
            <label for="bug-message">Message to player</label>
            <textarea id="bug-message" rows="3" maxlength="500"></textarea>
          </div>
          <div class="toolbar">
            <button id="bug-status-save" type="button">Save status</button>
            <span id="bug-status-note" class="muted" role="status"></span>
          </div>
        </div>
        <h3>Sanitized log</h3>
        <p class="muted bug-snapshot">The log snapshot the player approved in the launcher's preview, after its privacy filter.</p>
        <pre id="bug-log" class="bug-log" tabindex="0"></pre>
        <a id="bug-back-end" class="back-link bug-back-end" href="#bug-list-scroll">Back to report list</a>
        <div class="bug-danger">
          <h3>Delete report</h3>
          <p class="muted">Permanently removes this report, its log, its status, the developer message, the player's feedback and its crash dump, finished or not. The player's launcher then shows it as no longer available. The report still counts toward the sender's daily limit.</p>
          <button id="bug-delete" type="button" class="danger">Delete report</button>
        </div>
      </div>
    </div>
  </section>
</main>
<div id="delete-backdrop" class="backdrop" hidden>
  <div id="delete-dialog" class="dialog" role="alertdialog" aria-modal="true" aria-labelledby="delete-title" aria-describedby="delete-text">
    <h2 id="delete-title"></h2>
    <p id="delete-text">This removes the stored report, its log and its crash dump. It cannot be undone.</p>
    <p id="delete-error" class="error" role="alert"></p>
    <div class="dialog-actions">
      <button id="delete-cancel" type="button" class="quiet">Cancel</button>
      <button id="delete-confirm" type="button" class="danger">Delete report</button>
    </div>
  </div>
</div>
<div id="tip" class="tip" hidden></div>
<script src="/admin/app.js"></script>
</body>
</html>
`;

export const ADMIN_CSS = String.raw`:root {
  color-scheme: light;
  --surface-0: #f3f3f1;
  --surface-1: #fcfcfb;
  --border: #dcdbd6;
  --grid: #e7e6e2;
  --text-primary: #0b0b0b;
  --text-secondary: #52514e;
  --text-muted: #6d6c67;
  --accent: #2a78d6;
  --series-1: #2a78d6;
  --series-2: #eb6834;
  --series-3: #1baf7a;
  --error: #b42318;
  --tone-warn: #b7791f;
  --tone-wait: #7a5af5;
  --row-hover: #f0efeb;
}
@media (prefers-color-scheme: dark) {
  :root:where(:not([data-theme="light"])) {
    color-scheme: dark;
    --surface-0: #111110;
    --surface-1: #1a1a19;
    --border: #34332f;
    --grid: #2a2a27;
    --text-primary: #f0efec;
    --text-secondary: #c3c2b7;
    --text-muted: #9a998f;
    --accent: #3987e5;
    --series-1: #3987e5;
    --series-2: #d95926;
    --series-3: #199e70;
    --error: #f97066;
    --tone-warn: #d69e2e;
    --tone-wait: #a593f8;
    --row-hover: #222220;
  }
}
:root[data-theme="dark"] {
  color-scheme: dark;
  --surface-0: #111110;
  --surface-1: #1a1a19;
  --border: #34332f;
  --grid: #2a2a27;
  --text-primary: #f0efec;
  --text-secondary: #c3c2b7;
  --text-muted: #9a998f;
  --accent: #3987e5;
  --series-1: #3987e5;
  --series-2: #d95926;
  --series-3: #199e70;
  --error: #f97066;
  --tone-warn: #d69e2e;
  --tone-wait: #a593f8;
  --row-hover: #222220;
}
* { box-sizing: border-box; }
[hidden] { display: none !important; }
html { -webkit-text-size-adjust: 100%; }
body {
  margin: 0;
  background: var(--surface-0);
  color: var(--text-primary);
  font: 15px/1.45 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
}
.top, main { max-width: 1120px; margin: 0 auto; padding: 0 16px; }
.top.wide, main.wide { max-width: 1480px; }
.top { padding-top: 24px; }
.top-bar { display: flex; align-items: flex-start; justify-content: space-between; gap: 12px; }
h1 { font-size: 22px; margin: 0 0 4px; min-width: 0; }
.session { position: relative; flex: none; }
.icon-button { padding: 8px 10px; background: transparent; color: var(--text-secondary); border-color: var(--border); line-height: 0; }
.icon-button[aria-expanded="true"] { color: var(--text-primary); border-color: var(--accent); }
.bars, .bars::before, .bars::after { display: block; width: 18px; height: 2px; border-radius: 1px; background: currentColor; }
.bars { position: relative; }
.bars::before, .bars::after { content: ""; position: absolute; left: 0; }
.bars::before { top: -6px; }
.bars::after { top: 6px; }
.menu { position: absolute; right: 0; top: calc(100% + 6px); z-index: 20; width: 260px; padding: 12px; background: var(--surface-1); border: 1px solid var(--border); border-radius: 10px; box-shadow: 0 6px 20px rgba(0, 0, 0, .18); }
.menu-title { margin: 0 0 4px; font-weight: 600; }
.menu .muted { margin: 0 0 12px; }
.menu button { width: 100%; }
h2 { font-size: 15px; margin: 0 0 8px; }
h2.section { font-size: 17px; margin: 24px 0 10px; }
.up { color: var(--series-3); }
.down { color: var(--error); }
.muted { color: var(--text-muted); margin: 0 0 12px; font-size: 13px; }
.panel {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 16px;
  margin: 0 0 16px;
  min-width: 0;
}
.login { max-width: 420px; display: grid; gap: 10px; }
.check { display: flex; gap: 8px; align-items: center; color: var(--text-secondary); }
input[type="password"], input[type="date"], input[type="search"], select, input[type="text"], textarea {
  font: inherit;
  padding: 8px 10px;
  border: 1px solid var(--border);
  border-radius: 6px;
  background: var(--surface-0);
  color: var(--text-primary);
  width: 100%;
}
select, input[type="date"] { width: auto; }
button {
  font: inherit;
  padding: 8px 14px;
  border-radius: 6px;
  border: 1px solid var(--accent);
  background: var(--accent);
  color: #fff;
  cursor: pointer;
}
button:disabled { opacity: .55; cursor: default; }
button.quiet { background: transparent; color: var(--text-secondary); border-color: var(--border); }
.error { color: var(--error); margin: 0; min-height: 1.2em; }
.toolbar { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; margin: 0 0 16px; }
.toolbar #status { flex: 1; margin: 0; }
.cards { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 12px; margin: 0 0 8px; }
.card {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 14px 16px;
  display: flex;
  flex-direction: column;
}
.card[data-help] { cursor: help; }
.card[data-help]:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.card .label { color: var(--text-secondary); font-size: 13px; }
.card .value { font-size: 30px; font-weight: 600; font-variant-numeric: tabular-nums; overflow-wrap: anywhere; }
.card .delta { color: var(--text-muted); font-size: 12px; }
.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(280px, 1fr)); gap: 16px; }
.grid .panel { margin: 0 0 16px; }
.chart svg { display: block; width: 100%; height: auto; }
.chart .axis { fill: var(--text-muted); font-size: 11px; }
.chart .gridline { stroke: var(--grid); stroke-width: 1; }
.chart .baseline { stroke: var(--border); stroke-width: 1; }
.chart .line { fill: none; stroke-width: 2; stroke-linejoin: round; }
.chart .s1 { stroke: var(--series-1); }
.chart .s2 { stroke: var(--series-2); }
.chart .s3 { stroke: var(--series-3); }
.chart .bar { fill: var(--series-1); }
.chart .bar:hover { opacity: 0.8; }
.chart .value-label { fill: var(--text-secondary); font-size: 10px; font-variant-numeric: tabular-nums; }
.chart .cursor { stroke: var(--text-muted); stroke-width: 1; }
.chart .hit { fill: transparent; }
.legend { display: flex; flex-wrap: wrap; gap: 14px; margin: 0 0 8px; color: var(--text-secondary); font-size: 13px; }
.legend i { display: inline-block; width: 14px; height: 3px; border-radius: 2px; margin-right: 6px; vertical-align: middle; }
.legend .k1 { background: var(--series-1); }
.legend .k2 { background: var(--series-2); }
.legend .k3 { background: var(--series-3); }
.dist h3 { font-size: 12px; font-weight: 600; color: var(--text-secondary); margin: 10px 0 6px; text-transform: uppercase; letter-spacing: .04em; }
.row { display: grid; grid-template-columns: minmax(0, 9em) 1fr auto; gap: 8px; align-items: center; margin: 4px 0; font-size: 13px; }
.row .name { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--text-primary); }
.row .track { height: 8px; border-radius: 4px; background: var(--grid); overflow: hidden; }
.row .fill { display: block; height: 100%; border-radius: 4px; background: var(--series-1); }
.row .count { font-variant-numeric: tabular-nums; color: var(--text-secondary); }
.empty { color: var(--text-muted); font-size: 13px; margin: 4px 0; }
.scroll { overflow-x: auto; }
table { border-collapse: collapse; width: 100%; font-size: 13px; font-variant-numeric: tabular-nums; }
th, td { padding: 6px 8px; text-align: right; border-bottom: 1px solid var(--grid); white-space: nowrap; }
th:first-child, td:first-child { text-align: left; }
th { color: var(--text-secondary); font-weight: 600; }
details summary { cursor: pointer; font-weight: 600; }
.tabs { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; margin: 0 0 16px; border-bottom: 1px solid var(--border); }
.tabs button[role="tab"] { background: transparent; color: var(--text-secondary); border: 0; border-bottom: 3px solid transparent; border-radius: 0; padding: 8px 14px; }
.tabs button[role="tab"][aria-selected="true"] { color: var(--text-primary); border-bottom-color: var(--accent); font-weight: 600; }
.tabs .quiet { margin-left: auto; }
.stats { display: grid; grid-template-columns: repeat(auto-fill, minmax(150px, 1fr)); gap: 10px; margin: 0 0 12px; }
.stat { padding: 10px 12px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 8px; min-width: 0; }
.stat-value { display: block; font-size: 22px; font-weight: 600; font-variant-numeric: tabular-nums; }
.stat-label { display: block; font-size: 12px; color: var(--text-secondary); }
.stat.attention .stat-value { color: var(--error); }
.stats-more summary { cursor: pointer; font-size: 13px; font-weight: 600; color: var(--text-secondary); }
.stats-tables { display: grid; grid-template-columns: repeat(auto-fit, minmax(220px, 1fr)); gap: 16px; margin: 12px 0 0; }
.stats-tables h3 { font-size: 13px; margin: 0 0 4px; }
.tab-count { display: inline-block; min-width: 2.2em; margin-left: 4px; padding: 0 6px; border-radius: 999px; border: 1px solid var(--border); font-size: 12px; line-height: 1.5; text-align: center; font-variant-numeric: tabular-nums; color: var(--text-muted); }
.tab-count.active { background: var(--accent); border-color: var(--accent); color: #fff; font-weight: 600; }
.crash-badge { border-radius: 4px; border-color: var(--error); }
.crash-badge::before { background: var(--error); }
.bug-feedback { margin: 0 0 24px; }
.bug-feedback-state { margin: 0 0 8px; font-weight: 600; }
.bug-feedback .bug-facts { margin: 0; }
.bug-filters { display: flex; flex-wrap: wrap; align-items: flex-end; gap: 10px 14px; margin: 0 0 12px; padding: 12px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 8px; }
.field { display: flex; flex-direction: column; gap: 4px; min-width: 0; }
.field label { font-size: 12px; font-weight: 600; color: var(--text-secondary); }
.field select, .field input { padding: 6px 8px; min-width: 8.5em; max-width: 100%; }
.field-search { flex: 1 1 16em; }
.field-search input { width: 100%; }
.bug-filter-actions { display: flex; align-items: center; gap: 12px; margin-left: auto; }
.bug-filter-actions button { padding: 6px 14px; }
.bug-count { color: var(--text-secondary); font-size: 13px; font-variant-numeric: tabular-nums; white-space: nowrap; }
.bug-list-note { margin: 0 0 8px; font-size: 13px; color: var(--text-secondary); }
.bug-list-note:empty { display: none; }
.pager { display: flex; align-items: center; justify-content: flex-end; gap: 12px; margin: 10px 0 0; }
.pager button { padding: 4px 12px; }
.badge { display: inline-flex; align-items: center; gap: 6px; padding: 0 8px; border: 1px solid var(--border); font-size: 12px; line-height: 18px; white-space: nowrap; color: var(--text-primary); }
.badge::before { content: ""; flex: none; width: 7px; height: 7px; border-radius: 50%; background: var(--text-muted); }
.status-badge { border-radius: 4px; background: var(--surface-0); }
.status-badge.new { border-color: var(--accent); font-weight: 600; }
.status-badge.new::before { background: var(--accent); }
.status-badge.investigating::before { background: var(--tone-warn); }
.status-badge.awaiting_player_test::before { background: var(--tone-wait); }
.status-badge.fixed::before { background: var(--series-3); }
.status-badge.cannot_reproduce, .status-badge.duplicate, .status-badge.not_a_bug, .status-badge.closed { color: var(--text-secondary); }
.feedback-badge { border-radius: 999px; }
.feedback-badge.pending::before { background: var(--tone-wait); }
.feedback-badge.fixed { border-color: var(--series-3); font-weight: 600; }
.feedback-badge.fixed::before { background: var(--series-3); }
.feedback-badge.not_fixed { border-color: var(--error); font-weight: 600; }
.feedback-badge.not_fixed::before { background: var(--error); }
.bug-online { margin: 0 0 24px; }
.bug-gameplay { margin: 0 0 24px; }
.bug-gameplay > summary { font-weight: 600; cursor: pointer; margin: 0 0 8px; }
.bug-gameplay .bug-facts { margin: 0 0 8px; }
.bug-part { margin: 0 0 8px; }
.bug-part > summary { cursor: pointer; color: var(--text-secondary); }
.bug-part .bug-log { max-height: 240px; }
.bug-online .muted { margin: 0 0 8px; }
.bug-online .bug-facts { margin: 0; }
.bug-detail h2 { margin: 0; }
.bug-list { max-height: max(260px, calc(100vh - 220px)); overflow-y: auto; border: 1px solid var(--border); border-radius: 8px; }
.bug-list:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
#bug-list th, #bug-list td { padding: 7px 10px; text-align: left; vertical-align: top; }
#bug-list tr:last-child td { border-bottom: 0; }
#bug-list thead th { position: sticky; top: 0; z-index: 1; background: var(--surface-1); box-shadow: inset 0 -1px 0 var(--border); font-size: 12px; }
#bug-list td.col-id, #bug-list td.col-status, #bug-list td.col-feedback, #bug-list td.col-submitted, #bug-list td.col-launcher, #bug-list td.col-crash, #bug-list td.col-online { width: 1%; }
#bug-list td.col-build, #bug-list td.col-os { white-space: normal; overflow-wrap: anywhere; }
#bug-list td.col-build { min-width: 8em; max-width: 13em; }
#bug-list td.col-os { min-width: 7em; max-width: 11em; }
#bug-list td.col-submitted { color: var(--text-secondary); }
#bug-list td.bug-summary { white-space: normal; overflow-wrap: anywhere; width: 100%; min-width: 16em; color: var(--text-secondary); }
@media (max-width: 1000px) {
  #bug-list .col-os, #bug-list .col-online { display: none; }
}
@media (max-width: 760px) {
  #bug-list .col-launcher, #bug-list .col-crash { display: none; }
  #bug-list td.bug-summary { min-width: 12em; }
}
#bug-list tbody tr:hover td { background: var(--row-hover); }
#bug-list tr.selected td { background: var(--grid); }
#bug-list tr.selected td:first-child { box-shadow: inset 3px 0 0 var(--accent); }
button.ticket { padding: 0; background: transparent; border: 0; border-radius: 2px; color: var(--accent); font-weight: 600; text-decoration: none; font-variant-numeric: tabular-nums; }
button.ticket:hover { text-decoration: underline; }
button.ticket:focus-visible, .back-link:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.back-link { display: inline-block; margin: 0 0 12px; color: var(--accent); font-size: 13px; font-weight: 600; text-decoration: none; }
.back-link::before { content: "\2190\00a0"; }
.back-link:hover { text-decoration: underline; }
.bug-back-end { margin: 16px 0 0; }
#bug-title:focus { outline: none; }
.bug-detail { margin-top: 16px; scroll-margin-top: 12px; }
.bug-header { margin-bottom: 20px; }
.bug-close { margin-left: auto; }
.bug-detail h3 { font-size: 14px; margin: 0 0 4px; }
.bug-text { white-space: pre-wrap; overflow-wrap: anywhere; margin: 0 0 24px; }
.bug-facts { display: grid; grid-template-columns: max-content 1fr; gap: 4px 12px; margin: 0 0 24px; font-size: 13px; }
.bug-snapshot { margin-bottom: 8px; }
.bug-status-form { margin: 0 0 24px; }
.bug-status-form > .muted { margin: 4px 0 12px; }
.bug-status-form .toolbar { margin: 12px 0 0; }
.bug-status-field { display: flex; flex-direction: column; gap: 4px; margin: 0 0 12px; }
.bug-status-field[hidden] { display: none; }
.bug-status-field input { max-width: 200px; }
.bug-status-field textarea { max-width: 640px; font: inherit; }
.bug-facts dt { color: var(--text-secondary); }
.bug-facts dd { margin: 0; overflow-wrap: anywhere; }
.bug-danger { margin: 28px 0 0; padding: 16px 0 0; border-top: 1px solid var(--border); }
.bug-danger .muted { margin: 0 0 10px; }
button.danger { background: var(--error); border-color: var(--error); color: #fff; }
.backdrop { position: fixed; inset: 0; z-index: 30; display: flex; align-items: center; justify-content: center; padding: 16px; background: rgba(0, 0, 0, .5); }
.dialog { width: 100%; max-width: 420px; padding: 20px; background: var(--surface-1); border: 1px solid var(--border); border-radius: 10px; }
.dialog h2 { font-size: 17px; margin: 0 0 8px; overflow-wrap: anywhere; }
.dialog p { margin: 0 0 12px; color: var(--text-secondary); }
.dialog p.error { margin: 0 0 12px; }
.dialog-actions { display: flex; flex-wrap: wrap; justify-content: flex-end; gap: 10px; }
.bug-log { max-height: 480px; overflow: auto; margin: 0; padding: 10px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 6px; font: 12px/1.45 ui-monospace, Consolas, monospace; white-space: pre; }
.notes ul { margin: 0; padding-left: 18px; color: var(--text-secondary); font-size: 13px; }
.notes li { margin: 4px 0; }
.tip {
  position: fixed;
  pointer-events: none;
  background: var(--surface-1);
  color: var(--text-primary);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 6px 8px;
  font-size: 12px;
  box-shadow: 0 2px 8px rgba(0, 0, 0, .15);
  z-index: 10;
  white-space: nowrap;
}
@media (max-width: 600px) {
  .bug-facts { grid-template-columns: 1fr; }
  .bug-facts dd { margin-bottom: 6px; }
  .bug-filter-actions { margin-left: 0; }
}
`;

export const ADMIN_JS = String.raw`(function () {
  'use strict';
  var KEY = 'cfb-dashboard-token';
  var VIEW_KEY = 'cfb-dashboard-view';
  var VIEWS = ['dashboard', 'bugs'];
  var ZONE = 'America/Sao_Paulo';
  var SVG = 'http://www.w3.org/2000/svg';
  var PAGE_SIZE = 50;
  var token = '';
  var kept = false;
  var menuOpen = false;
  var timer = null;
  var deleteTicket = '';
  var deleting = false;
  var view = 'dashboard';
  var $ = function (id) { return document.getElementById(id); };
  var regionNames = null;
  try { regionNames = new Intl.DisplayNames(['en'], { type: 'region' }); } catch (e) { regionNames = null; }
  var timeLabel = new Intl.DateTimeFormat('en-GB', { timeZone: ZONE, day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit' });
  var dayLabel = new Intl.DateTimeFormat('en-GB', { timeZone: 'UTC', day: 'numeric', month: 'short' });
  var ABUSE = {
    ws_upgrade_accepted: 'WebSocket upgrades accepted', ws_upgrade_limited: 'WebSocket upgrades refused at the edge',
    ws_upgrade_ip_cap: 'WebSocket upgrades refused: too many sockets from one address', hello_accepted: 'Sign-ins accepted',
    hello_reconnect_deduped: 'Reconnects not counted as new sessions', hello_limited: 'Sign-ins refused: too many',
    room_create_accepted: 'Rooms created', room_create_limited: 'Room creations refused', room_join_limited: 'Room joins refused',
    relay_abuse_closed: 'Relay connections closed for abuse', room_list_limited: 'Room list reads refused: too many',
    public_endpoint_limited: 'Public IPv4 claims ignored: too many', room_code_limited: 'Private room codes refused: too many tries',
      invite_limited: 'Invitations refused: sent too fast',
    match_start_limited: 'Match starts refused: too many', match_result_limited: 'Match results refused: too many',
    net_report_limited: 'Connection reports refused: too many', public_lobby_limited: 'Public Lobby requests refused: too many',
    write_limited: 'Room and friend changes refused: too many', lobby_abuse_closed: 'Lobby connections closed for repeated refusals',
    ws_text_messages: 'Lobby messages handled', ws_binary_messages: 'Relay frames handled',
    ws_control_limited: 'Lobby messages refused: too many', ws_preauth_closed: 'Connections closed: too many frames before sign-in',
    relay_overrun: 'Relay frames over the sender budget', relay_invalid: 'Relay frames refused as invalid or stale',
    relay_suspended: 'Relay suspended for a sender over its budget'
  };
  var REJECTS = { lobby_protocol: 'Sign-in refused: different lobby protocol', lobby_game: 'Sign-in refused: unsupported game',
    online_protocol: 'Room join refused: different online protocol', compat: 'Room join refused: different compatibility key' };
  var JOIN_FAILED = { not_found: 'Room not found', full: 'Room full', closed: 'Room closed', incompatible: 'Incompatible room',
    name_taken: 'Name already in the room' };
  var MODES = { versus_ranked: 'Ranked Match', versus_casual: 'Casual Match', versus_private: 'Friend Match', coop: 'Co-op' };
  var STATES = { active: 'Active', awaiting_result: 'Awaiting result', completed: 'Completed', abandoned: 'Abandoned',
    disputed: 'Disputed' };
  var NET = {
    connect_failed: ['Connection failures', { timeout: 'Timed out', nat: 'NAT traversal', relay_unavailable: 'Relay unavailable',
      refused: 'Refused', incompatible: 'Incompatible', unknown: 'Unknown' }],
    disconnect: ['Disconnects', { timeout: 'Timed out', peer_left: 'Peer left', network_lost: 'Network lost',
      relay_closed: 'Relay closed', kicked: 'Kicked', unknown: 'Unknown' }],
    desync: ['Desyncs', { state_mismatch: 'State mismatch', input_mismatch: 'Input mismatch', timeout: 'Timed out', unknown: 'Unknown' }]
  };

  function readStored(key) {
    try { return sessionStorage.getItem(key) || ''; } catch (e) { return ''; }
  }
  function writeStored(key, value) {
    try { if (value) sessionStorage.setItem(key, value); else sessionStorage.removeItem(key); } catch (e) { /* storage blocked */ }
  }
  function storeToken(value) {
    writeStored(KEY, value);
    kept = Boolean(value) && readStored(KEY) === value;
    if (!kept) writeStored(VIEW_KEY, '');
  }

  function el(tag, cls, text) {
    var node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
  }
  function svg(tag, attrs) {
    var node = document.createElementNS(SVG, tag);
    for (var k in attrs) node.setAttribute(k, attrs[k]);
    return node;
  }
  function clear(node) { while (node.firstChild) node.removeChild(node.firstChild); }
  function fmt(n) { return Number(n || 0).toLocaleString('en-US'); }
  function dayText(day) { return dayLabel.format(new Date(day + 'T12:00:00Z')); }
  function countryText(code) {
    if (code === 'Unknown' || code === 'Other' || !regionNames) return code;
    try { return code + ' · ' + regionNames.of(code); } catch (e) { return code; }
  }

  function AuthError() {}

  function request(path, body, method) {
    return fetch(path, { method: method || (body ? 'POST' : 'GET'), body: body, headers: { Authorization: 'Bearer ' + token }, cache: 'no-store', credentials: 'omit' })
      .then(function (r) {
        if (r.status === 401) throw new AuthError();
        if (!r.ok) {
          var failure = new Error('The service answered ' + r.status + '.');
          failure.status = r.status;
          throw failure;
        }
        return r;
      });
  }
  function api(path) {
    return request(path).then(function (r) { return r.json(); });
  }

  var tip = $('tip');
  function showTip(event, lines) {
    clear(tip);
    lines.forEach(function (line, i) { tip.appendChild(el('div', i ? '' : 'tip-head', line)); });
    tip.hidden = false;
    var x = event.clientX + 14;
    var y = event.clientY + 14;
    var w = tip.offsetWidth;
    var h = tip.offsetHeight;
    if (x + w > window.innerWidth - 8) x = event.clientX - w - 14;
    if (y + h > window.innerHeight - 8) y = event.clientY - h - 14;
    tip.style.left = Math.max(8, x) + 'px';
    tip.style.top = Math.max(8, y) + 'px';
  }
  function hideTip() { tip.hidden = true; }

  Array.prototype.forEach.call(document.querySelectorAll('.card[data-help]'), function (card) {
    var help = card.getAttribute('data-help');
    card.addEventListener('mousemove', function (event) { showTip(event, [help]); });
    card.addEventListener('mouseleave', hideTip);
    card.addEventListener('focus', function () {
      var box = card.getBoundingClientRect();
      showTip({ clientX: box.left, clientY: box.bottom - 14 }, [help]);
    });
    card.addEventListener('blur', hideTip);
  });

  function niceMax(v) {
    if (v <= 4) return 4;
    var p = Math.pow(10, Math.floor(Math.log10(v)));
    var steps = [1, 2, 2.5, 5, 10];
    for (var i = 0; i < steps.length; i++) if (steps[i] * p >= v) return steps[i] * p;
    return 10 * p;
  }

  function frame(width, height, max, pad) {
    var root = svg('svg', { viewBox: '0 0 ' + width + ' ' + height, role: 'img' });
    for (var i = 0; i <= 4; i++) {
      var y = pad.top + (height - pad.top - pad.bottom) * (1 - i / 4);
      root.appendChild(svg('line', { x1: pad.left, x2: width - pad.right, y1: y, y2: y, 'class': i ? 'gridline' : 'baseline' }));
      var label = svg('text', { x: pad.left - 6, y: y + 4, 'text-anchor': 'end', 'class': 'axis' });
      label.textContent = fmt(Math.round(max * i / 4));
      root.appendChild(label);
    }
    return root;
  }

  var SERIES = [
    { key: 'online', label: 'Online', cls: 's1', key_cls: 'k1' },
    { key: 'in_rooms', label: 'In rooms', cls: 's2', key_cls: 'k2' },
    { key: 'rooms', label: 'Open rooms', cls: 's3', key_cls: 'k3' }
  ];

  function usageChart(node, history) {
    clear(node);
    var samples = history.samples;
    if (!samples.length) { node.appendChild(el('p', 'empty', 'No samples in this range yet.')); return; }
    var step = history.sample_ms;
    var byBucket = {};
    samples.forEach(function (s) { byBucket[s.bucket] = s; });
    var start = samples[0].bucket;
    var end = Math.max(samples[samples.length - 1].bucket, history.generated - (history.generated % step));
    var points = [];
    for (var b = start; b <= end; b += step) points.push(byBucket[b] || { bucket: b, online: 0, in_rooms: 0, rooms: 0 });
    var legend = el('div', 'legend');
    SERIES.forEach(function (s) {
      var item = el('span');
      item.appendChild(el('i', s.key_cls));
      item.appendChild(document.createTextNode(s.label));
      legend.appendChild(item);
    });
    node.appendChild(legend);
    var W = 900, H = 260, pad = { top: 10, right: 12, bottom: 26, left: 44 };
    var max = niceMax(Math.max.apply(null, points.map(function (p) { return Math.max(p.online, p.in_rooms, p.rooms); })));
    var root = frame(W, H, max, pad);
    var plotW = W - pad.left - pad.right;
    var plotH = H - pad.top - pad.bottom;
    var n = points.length;
    var xAt = function (i) { return pad.left + (n === 1 ? plotW / 2 : plotW * i / (n - 1)); };
    var yAt = function (v) { return pad.top + plotH * (1 - v / max); };
    var ticks = Math.min(6, n);
    for (var t = 0; t < ticks; t++) {
      var i = ticks === 1 ? 0 : Math.round((n - 1) * t / (ticks - 1));
      var label = svg('text', { x: xAt(i), y: H - 8, 'text-anchor': t === 0 ? 'start' : t === ticks - 1 ? 'end' : 'middle', 'class': 'axis' });
      label.textContent = timeLabel.format(points[i].bucket);
      root.appendChild(label);
    }
    SERIES.slice().reverse().forEach(function (s) {
      var d = points.map(function (p, i) { return (i ? 'L' : 'M') + xAt(i).toFixed(1) + ' ' + yAt(p[s.key]).toFixed(1); }).join('');
      root.appendChild(svg('path', { d: d, 'class': 'line ' + s.cls }));
    });
    var cursor = svg('line', { y1: pad.top, y2: pad.top + plotH, 'class': 'cursor', visibility: 'hidden' });
    root.appendChild(cursor);
    var hit = svg('rect', { x: pad.left, y: pad.top, width: plotW, height: plotH, 'class': 'hit' });
    root.appendChild(hit);
    hit.addEventListener('mousemove', function (event) {
      var box = root.getBoundingClientRect();
      var x = (event.clientX - box.left) * W / box.width;
      var i = Math.max(0, Math.min(n - 1, Math.round((x - pad.left) / plotW * (n - 1))));
      cursor.setAttribute('x1', xAt(i));
      cursor.setAttribute('x2', xAt(i));
      cursor.setAttribute('visibility', 'visible');
      var p = points[i];
      showTip(event, [timeLabel.format(p.bucket)].concat(SERIES.map(function (s) { return s.label + ': ' + fmt(p[s.key]); })));
    });
    hit.addEventListener('mouseleave', function () { cursor.setAttribute('visibility', 'hidden'); hideTip(); });
    node.appendChild(root);
  }

  function barChart(node, daily, key, metric) {
    clear(node);
    var W = 900, H = 200, pad = { top: 22, right: 12, bottom: 26, left: 44 };
    var labelled = daily.length <= 30;
    var max = niceMax(Math.max.apply(null, daily.map(function (d) { return d[key]; })));
    var root = frame(W, H, max, pad);
    var plotW = W - pad.left - pad.right;
    var plotH = H - pad.top - pad.bottom;
    var slot = plotW / daily.length;
    var gap = Math.min(2, slot * 0.2);
    daily.forEach(function (d, i) {
      var h = plotH * d[key] / max;
      var x = pad.left + slot * i + gap / 2;
      var w = Math.max(1, slot - gap);
      if (h > 0) {
        var r = Math.min(4, w / 2, h);
        var y = pad.top + plotH - h;
        var path = 'M' + x + ' ' + (pad.top + plotH) + 'V' + (y + r) + 'Q' + x + ' ' + y + ' ' + (x + r) + ' ' + y +
          'H' + (x + w - r) + 'Q' + (x + w) + ' ' + y + ' ' + (x + w) + ' ' + (y + r) + 'V' + (pad.top + plotH) + 'Z';
        root.appendChild(svg('path', { d: path, 'class': 'bar' }));
        if (labelled) {
          var value = svg('text', { x: x + w / 2, y: y - 5, 'text-anchor': 'middle', 'class': 'value-label' });
          value.textContent = fmt(d[key]);
          root.appendChild(value);
        }
      }
      var hit = svg('rect', { x: pad.left + slot * i, y: pad.top, width: slot, height: plotH, 'class': 'hit' });
      hit.addEventListener('mousemove', function (event) { showTip(event, [dayText(d.day), metric + ': ' + fmt(d[key])]); });
      hit.addEventListener('mouseleave', hideTip);
      root.appendChild(hit);
    });
    var ticks = Math.min(6, daily.length);
    for (var t = 0; t < ticks; t++) {
      var i = ticks === 1 ? 0 : Math.round((daily.length - 1) * t / (ticks - 1));
      var label = svg('text', { x: pad.left + slot * (i + 0.5), y: H - 8, 'text-anchor': 'middle', 'class': 'axis' });
      label.textContent = dayText(daily[i].day);
      root.appendChild(label);
    }
    node.appendChild(root);
  }

  function rows(node, title, items, name) {
    var box = el('div', 'dist');
    box.appendChild(el('h3', '', title));
    var total = items.reduce(function (a, b) { return a + b.count; }, 0);
    if (!(total > 0)) {
      box.appendChild(el('p', 'empty', 'No data yet'));
      node.appendChild(box);
      return;
    }
    var top = Math.max.apply(null, items.map(function (i) { return i.count; }));
    items.slice(0, 12).forEach(function (item) {
      var row = el('div', 'row');
      var label = name ? name(item.value) : item.value;
      row.appendChild(el('span', 'name', label)).title = label;
      var track = el('span', 'track');
      var fill = el('span', 'fill');
      fill.style.width = (item.count > 0 ? Math.max(2, 100 * item.count / top) : 0) + '%';
      track.appendChild(fill);
      row.appendChild(track);
      row.appendChild(el('span', 'count', fmt(item.count) + ' · ' + Math.round(100 * item.count / total) + '%'));
      box.appendChild(row);
    });
    if (items.length > 12) box.appendChild(el('p', 'empty', (items.length - 12) + ' more not shown'));
    node.appendChild(box);
  }

  function distribution(id, live, range, days, name) {
    var node = $(id);
    clear(node);
    rows(node, 'Now · players online', live, name);
    rows(node, 'Sessions · last ' + days + ' days', range, name);
  }

  // Cells are text, or a finished td; an empty value reads as a dash.
  function table(node, head, body, rowClass, columns) {
    columns = columns || [];
    clear(node);
    var tr = el('tr');
    head.forEach(function (h, i) { tr.appendChild(el('th', columns[i] || '', h)); });
    var thead = el('thead');
    thead.appendChild(tr);
    node.appendChild(thead);
    var tbody = el('tbody');
    body.forEach(function (cells, i) {
      var row = el('tr', rowClass ? rowClass(i) : '');
      cells.forEach(function (cell, c) {
        if (cell !== null && typeof cell === 'object') row.appendChild(cell);
        else row.appendChild(el('td', columns[c] || '', cell === undefined || cell === null || cell === '' ? '–' : String(cell)));
      });
      tbody.appendChild(row);
    });
    node.appendChild(tbody);
    return tbody;
  }


  function changeCell(c) {
    var td = el('td');
    if (c.change === null) { td.textContent = c.current > 0 ? 'new' : '-'; return td; }
    var diff = c.current - c.previous;
    td.className = diff > 0 ? 'up' : diff < 0 ? 'down' : '';
    td.textContent = (diff > 0 ? '+' : '') + fmt(diff) + ' (' + (c.change > 0 ? '+' : '') + c.change + '%)';
    return td;
  }

  var COMPARE = [['sessions', 'Sessions'], ['rooms_created', 'Rooms created'], ['room_joins', 'Successful joins'],
    ['rooms_with_guest', 'Rooms with a guest'], ['rooms_relayed', 'Rooms that used the relay'], ['peak_online', 'Peak online'], ['peak_in_rooms', 'Peak in rooms'],
    ['matches_started', 'Matches started'], ['matches_completed', 'Matches completed']];

  function shiftDay(day, offset) {
    var date = new Date(day + 'T12:00:00Z');
    date.setUTCDate(date.getUTCDate() + offset);
    return date.toISOString().slice(0, 10);
  }

  function comparison(history) {
    $('compare-note').textContent = history.first + ' to ' + history.last + ' compared with ' + shiftDay(history.first, -history.days) +
      ' to ' + shiftDay(history.first, -1) + '.';
    table($('compare'), ['Metric', 'This period', 'Previous period', 'Change'], COMPARE.map(function (m) {
      var c = history.comparison[m[0]];
      return [m[1], fmt(c.current), fmt(c.previous), changeCell(c)];
    }));
  }

  function deltaText(c) {
    if (c.change === null) return 'Previous period ' + fmt(c.previous);
    return 'Previous period ' + fmt(c.previous) + ' · ' + (c.change > 0 ? '+' : '') + c.change + '%';
  }

  function card(label, value, change) {
    var node = el('div', 'card');
    node.appendChild(el('span', 'label', label));
    node.appendChild(el('span', 'value', value));
    if (change) node.appendChild(el('span', 'delta', deltaText(change)));
    return node;
  }

  function bytesText(n) {
    n = Number(n) || 0;
    if (n < 1024) return fmt(n) + ' B';
    var units = ['KB', 'MB', 'GB'];
    var v = n / 1024;
    var i = 0;
    while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
    return v.toFixed(1) + ' ' + units[i];
  }

  function dim(history, name) { return history.dimensions[name] || []; }

  function share(part, whole) { return whole > 0 ? Math.round(100 * part / whole) + '%' : '–'; }
  function sum(items, names) {
    return items.reduce(function (a, i) { return names.indexOf(i.value) >= 0 ? a + i.count : a; }, 0);
  }

  var OCCUPANCY = { '1': '1 player', '2': '2 players' };
  var LIFETIME = { under_1m: 'Under 1 minute', '1_5m': '1 to 5 minutes', '5_15m': '5 to 15 minutes', '15_60m': '15 to 60 minutes',
    over_1h: 'Over 1 hour' };

  function ordered(items, order) {
    return Object.keys(order).map(function (k) {
      var found = items.filter(function (i) { return i.value === k; })[0];
      return { value: k, count: found ? found.count : 0 };
    });
  }

  function activity(history) {
    var t = history.totals;
    var node = $('activity');
    clear(node);
    var without = t.rooms_closed - t.rooms_with_guest;
    var average = t.rooms_closed > 0 ? (t.party_total / t.rooms_closed).toFixed(2) : '–';
    var c = history.comparison;
    var failed = total(dim(history, 'join_failed'));
    node.appendChild(card('Rooms created', fmt(t.rooms_created), c.rooms_created));
    node.appendChild(card('Successful joins', fmt(t.room_joins), c.room_joins));
    node.appendChild(card('Room leaves', fmt(sum(dim(history, 'activity'), ['room_leaves']))));
    node.appendChild(card('Failed joins', fmt(failed)));
    node.appendChild(card('Rooms with a guest', fmt(t.rooms_with_guest) + ' · ' + share(t.rooms_with_guest, t.rooms_closed), c.rooms_with_guest));
    node.appendChild(card('Rooms without a guest', fmt(without) + ' · ' + share(without, t.rooms_closed)));
    node.appendChild(card('Average players per lobby', average));
    var joins = ' Joins are successful room joins, not players: a player entering several rooms counts each time.';
    $('activity-note').textContent = t.rooms_closed > 0
      ? 'Last ' + history.days + ' days. Guest shares and the average count rooms that ended (' + fmt(t.rooms_closed) + ').' + joins
      : 'Room lifecycle statistics begin as rooms end.' + joins;
    var occ = $('d-occupancy');
    var life = $('d-lifetime');
    var refused = $('d-join-failed');
    clear(occ);
    clear(life);
    clear(refused);
    rows(occ, 'Largest party reached', ordered(dim(history, 'occupancy'), OCCUPANCY), function (v) { return OCCUPANCY[v]; });
    rows(life, 'Room lifetime', ordered(dim(history, 'lifetime'), LIFETIME), function (v) { return LIFETIME[v]; });
    rows(refused, 'Failed joins by reason', ordered(dim(history, 'join_failed'), JOIN_FAILED), function (v) { return JOIN_FAILED[v]; });
    platformRooms(history);
  }

  function platformRooms(history) {
    var t = history.totals;
    var mixes = history.dimensions.platform_mix || [];
    var classified = total(mixes);
    var cards = $('platform-cards');
    var mix = $('d-mix');
    clear(cards);
    clear(mix);
    if (classified === 0) {
      $('platform-note').textContent = 'No data yet: platform mixes are counted as multiplayer lobbies end.';
      return;
    }
    $('platform-note').textContent = 'Last ' + history.days + ' days, multiplayer lobbies that ended (' + fmt(classified) + ').';
    cards.appendChild(card('Cross-platform lobbies', fmt(t.rooms_cross_platform) + ' · ' + share(t.rooms_cross_platform, classified)));
    rows(mix, 'Platforms in a lobby', mixes, function (v) { return v.split('+').join(' + '); });
  }

  function total(items) { return items.reduce(function (a, i) { return a + i.count; }, 0); }

  function lobbyHealth(summary, history) {
    var t = history.totals;
    var c = history.comparison;
    var live = summary.live;
    var node = $('lobby-cards');
    clear(node);
    node.appendChild(card('Sessions', fmt(t.sessions), c.sessions));
    node.appendChild(card('Peak online', fmt(t.peak_online), c.peak_online));
    node.appendChild(card('Online now', fmt(live.online)));
    node.appendChild(card('Online protocol', typeof summary.proto === 'number' ? String(summary.proto) : '–'));
    node.appendChild(card('Backend version', summary.backend ? String(summary.backend) : '–'));
    var builds = $('d-build');
    var protocols = $('d-protocol');
    clear(builds);
    clear(protocols);
    rows(builds, 'Now · players per game build', live.build || []);
    rows(protocols, 'Now · players per online protocol', live.protocol || [], function (v) { return 'Protocol ' + v; });
    var roomPlayers = $('d-room-players');
    var roomBuilds = $('d-room-build');
    clear(roomPlayers);
    clear(roomBuilds);
    rows(roomPlayers, 'Now · rooms by players / seats', live.room_players || []);
    rows(roomBuilds, 'Now · rooms per game build', live.room_build || []);
    var compat = $('d-compat');
    var dlc = $('d-dlc');
    var seen = $('d-builds-seen');
    clear(compat);
    clear(dlc);
    clear(seen);
    rows(compat, 'Now · players per compatibility key', live.compat || []);
    rows(dlc, 'Now · players with the DLC', live.dlc || []);
    rows(seen, 'Game builds seen · last ' + history.days + ' days', dim(history, 'build'));
  }

  function directChange(c) {
    var current = Math.max(0, c.rooms_with_guest.current - c.rooms_relayed.current);
    var previous = Math.max(0, c.rooms_with_guest.previous - c.rooms_relayed.previous);
    return { current: current, previous: previous, change: previous > 0 ? Math.round(1000 * (current - previous) / previous) / 10 : null };
  }

  function health(summary, history) {
    var t = history.totals;
    var c = history.comparison;
    var direct = Math.max(0, t.rooms_with_guest - t.rooms_relayed);
    var node = $('health');
    clear(node);
    node.appendChild(card('Rooms with a guest', fmt(t.rooms_with_guest), c.rooms_with_guest));
    node.appendChild(card('Rooms that used the relay', fmt(t.rooms_relayed) + ' · ' + share(t.rooms_relayed, t.rooms_with_guest), c.rooms_relayed));
    node.appendChild(card('Direct-only rooms', fmt(direct) + ' · ' + share(direct, t.rooms_with_guest), directChange(c)));
    node.appendChild(card('Relay-capable players now', fmt(summary.live.relay_capable)));
    node.appendChild(card('Reconnects not counted as sessions', fmt(sum(dim(history, 'abuse'), ['hello_reconnect_deduped']))));
    $('health-note').textContent = 'Last ' + history.days + ' days. Shares are of rooms with a guest; direct-only rooms are rooms with a guest that never used the relay.';
  }

  function relayUsage(history) {
    var relay = dim(history, 'relay');
    var frames = sum(relay, ['frames']);
    var bytes = sum(relay, ['bytes']);
    var node = $('relay-cards');
    clear(node);
    node.appendChild(card('Frames forwarded', fmt(frames)));
    node.appendChild(card('Payload forwarded', bytesText(bytes)));
    node.appendChild(card('Average frame', frames > 0 ? bytesText(bytes / frames) : '–'));
    $('relay-note').textContent = frames + bytes > 0
      ? 'Last ' + history.days + ' days. Frames and payload bytes the relay forwarded; peer-to-peer traffic is not visible to the lobby.'
      : 'No data yet: the relay has not forwarded anything in the last ' + history.days + ' days.';
  }

  function friends(history) {
    var items = dim(history, 'activity');
    var requests = sum(items, ['friend_requests']);
    var made = sum(items, ['friendships']);
    var node = $('friend-cards');
    clear(node);
    node.appendChild(card('Friend requests', fmt(requests)));
    node.appendChild(card('New friendships', fmt(made)));
    node.appendChild(card('Invitations sent', fmt(sum(items, ['invites_sent']))));
    node.appendChild(card('Invitations accepted', fmt(sum(items, ['invites_accepted']))));
    node.appendChild(card('Invitations declined', fmt(sum(items, ['invites_declined']))));
    node.appendChild(card('Invitations expired or cancelled', fmt(sum(items, ['invites_expired', 'invites_cancelled']))));
    $('friends-note').textContent = requests + made > 0 ? 'Last ' + history.days + ' days. Counts only, never who.'
      : 'No data yet: no friend requests in the last ' + history.days + ' days.';
  }

  function dailyTable(daily) {
    var table = $('daily');
    clear(table);
    var cols = [['day', 'Day'], ['sessions', 'Sessions'], ['peak_online', 'Peak online'], ['peak_in_rooms', 'Peak in rooms'],
      ['peak_rooms', 'Peak rooms'], ['rooms_created', 'Rooms created'], ['room_joins', 'Joins'], ['rooms_with_guest', 'With guest'],
      ['rooms_relayed', 'Relay rooms'], ['matches_started', 'Matches'], ['matches_completed', 'Completed'],
      ['matches_abandoned', 'Abandoned'], ['matches_disputed', 'Disputed'], ['incompatible_rejects', 'Rejects']];
    var head = el('tr');
    cols.forEach(function (c) { head.appendChild(el('th', '', c[1])); });
    var thead = el('thead');
    thead.appendChild(head);
    table.appendChild(thead);
    var body = el('tbody');
    daily.slice().reverse().forEach(function (d) {
      var tr = el('tr');
      cols.forEach(function (c) { tr.appendChild(el('td', '', c[0] === 'day' ? d.day : fmt(d[c[0]]))); });
      body.appendChild(tr);
    });
    table.appendChild(body);
  }

  function rejects(history) {
    var node = $('rejects');
    clear(node);
    var total = history.daily.reduce(function (a, d) { return a + d.incompatible_rejects; }, 0);
    node.appendChild(el('p', 'muted', fmt(total) + ' operations refused for an incompatible protocol in the last ' + history.days +
      ' days. Rooms only hidden from a search are not counted.'));
    rows(node, 'Rejects by reason', dim(history, 'reject'), function (v) { return REJECTS[v] || v; });
  }

  function abuse(history) {
    var node = $('abuse');
    clear(node);
    var items = dim(history, 'abuse');
    node.appendChild(el('p', 'muted', 'Counts over the last ' + history.days + ' days, written about every 15 minutes.'));
    if (!items.length) node.appendChild(el('p', 'empty', 'None'));
    var table = el('table');
    var body = el('tbody');
    items.forEach(function (item) {
      var tr = el('tr');
      tr.appendChild(el('td', '', ABUSE[item.value] || item.value));
      tr.appendChild(el('td', '', fmt(item.count)));
      body.appendChild(tr);
    });
    table.appendChild(body);
    node.appendChild(table);
  }

  // Counts only: unique players are accounts seen in the window, never sessions.
  function players(summary, history) {
    var p = summary.players || {};
    var node = $('players-cards');
    clear(node);
    node.appendChild(card('Registered identities', fmt(p.registered)));
    node.appendChild(card('Unique players today', fmt(p.active_today)));
    node.appendChild(card('Unique players, 7 days', fmt(p.active_7d)));
    node.appendChild(card('Unique players, 30 days', fmt(p.active_30d)));
    node.appendChild(card('Peak concurrent players', fmt(history.totals.peak_online), history.comparison.peak_online));
  }

  function matches(summary, history) {
    var t = history.totals;
    var c = history.comparison;
    var node = $('matches-cards');
    clear(node);
    node.appendChild(card('Active matches now', fmt(summary.live.active_matches)));
    node.appendChild(card('Matches started', fmt(t.matches_started), c.matches_started));
    node.appendChild(card('Completed', fmt(t.matches_completed) + ' · ' + share(t.matches_completed, t.matches_started), c.matches_completed));
    node.appendChild(card('Abandoned', fmt(t.matches_abandoned) + ' · ' + share(t.matches_abandoned, t.matches_started)));
    node.appendChild(card('Disputed', fmt(t.matches_disputed) + ' · ' + share(t.matches_disputed, t.matches_started)));
    node.appendChild(card('Completed rounds', fmt(t.rounds_completed)));
    var kinds = dim(history, 'match_kind');
    var verdicts = dim(history, 'match_verdict');
    var decisive = total(verdicts.filter(function (v) { return v.value === 'decisive'; }));
    node.appendChild(card('Public matches', fmt(total(kinds.filter(function (v) { return v.value === 'public'; })))));
    node.appendChild(card('Invited matches', fmt(total(kinds.filter(function (v) { return v.value === 'invited'; })))));
    node.appendChild(card('Verified wins', fmt(decisive)));
    node.appendChild(card('Verified losses', fmt(decisive)));
    $('matches-note').textContent = t.matches_started > 0
      ? 'Last ' + history.days + ' days. Ranked point submissions confirm completion. Verified wins and losses require complementary participant reports.'
      : 'No data yet: no match started in the last ' + history.days + ' days.';
    var modes = $('d-match-mode');
    clear(modes);
    rows(modes, 'Matches by mode', ordered(dim(history, 'match_mode'), MODES), function (v) { return MODES[v]; });
    var recent = summary.recent_matches || [];
    var box = $('recent');
    clear(box);
    if (!recent.length) { box.appendChild(el('p', 'empty', 'No matches yet.')); return; }
    var tableNode = el('table');
    box.appendChild(tableNode);
    table(tableNode, ['Started', 'Mode', 'Entry', 'State', 'Rounds', 'Length'], recent.map(function (m) {
      var seconds = Math.max(0, Math.round((m.ended - m.started) / 1000));
      var length = m.ended ? Math.floor(seconds / 60) + ':' + String(seconds % 60).padStart(2, '0') : '-';
      var entry = m.invited ? 'Invited' : m.mode === 'versus_private' ? 'Friend' : 'Public';
      var state = STATES[m.state] || m.state;
      if (m.decided) state += ' · Verified result';
      return [stampLabel.format(m.started), MODES[m.mode] || m.mode, entry, state, fmt(m.rounds || 0), length];
    }));
  }

  // Each kind of connection report has its own section: a total, then its reasons in a fixed order.
  var NET_VIEWS = { connect_failed: 'net-connect', disconnect: 'net-disconnect', desync: 'net-desync' };

  function netHealth(history) {
    var items = dim(history, 'net');
    var overview = $('net-cards');
    clear(overview);
    Object.keys(NET).forEach(function (kind) {
      var prefix = kind + '.';
      var mine = items.filter(function (i) { return i.value.indexOf(prefix) === 0; })
        .map(function (i) { return { value: i.value.slice(prefix.length), count: i.count }; });
      overview.appendChild(card(NET[kind][0], fmt(total(mine))));
      var node = $(NET_VIEWS[kind]);
      clear(node);
      var cards = el('div', 'cards');
      cards.appendChild(card(NET[kind][0] + ', last ' + history.days + ' days', fmt(total(mine))));
      node.appendChild(cards);
      rows(node, NET[kind][0] + ' by reason', ordered(mine, NET[kind][1]), function (v) { return NET[kind][1][v] || v; });
    });
  }

  function live(summary) {
    var now = summary.live;
    var online = $('online-cards');
    clear(online);
    online.appendChild(card('Online now', fmt(now.online)));
    online.appendChild(card('Waiting in a lobby', fmt(now.waiting)));
    online.appendChild(card('In matches', fmt(now.in_matches)));
    online.appendChild(card('Relay-capable players', fmt(now.relay_capable)));
    online.appendChild(card('Peak today', fmt(summary.today.peak_online)));
    var lobbies = $('lobby-live-cards');
    clear(lobbies);
    lobbies.appendChild(card('Active lobbies', fmt(now.rooms)));
    lobbies.appendChild(card('Public lobbies', fmt(now.public_rooms)));
    lobbies.appendChild(card('Private lobbies', fmt(now.private_rooms)));
    var matchCards = $('active-match-cards');
    clear(matchCards);
    matchCards.appendChild(card('Active matches', fmt(now.active_matches)));
    matchCards.appendChild(card('Players in matches', fmt(now.in_matches)));
  }

  function render(summary, history) {
    var now = summary.live;
    $('c-online').textContent = fmt(now.online);
    $('c-waiting').textContent = fmt(now.waiting);
    $('c-in-matches').textContent = fmt(now.in_matches);
    $('c-rooms').textContent = fmt(now.rooms);
    $('c-public').textContent = fmt(now.public_rooms);
    $('c-private').textContent = fmt(now.private_rooms);
    $('c-matches').textContent = fmt(now.active_matches);
    $('c-peak').textContent = fmt(summary.today.peak_online);
    $('c-sessions-today').textContent = fmt(summary.today.sessions);
    $('c-matches-today').textContent = fmt(summary.today.matches_started);
    $('c-joins-today').textContent = fmt(summary.today.room_joins);
    $('c-peak-range').textContent = fmt((history.daily || []).reduce(function (most, day) {
      return Math.max(most, Number(day.peak_online || 0));
    }, Number(summary.today.peak_online || 0)));
    live(summary);
    comparison(history);
    players(summary, history);
    matches(summary, history);
    activity(history);
    lobbyHealth(summary, history);
    health(summary, history);
    netHealth(history);
    relayUsage(history);
    friends(history);
    usageChart($('usage'), history);
    barChart($('h-sessions'), history.daily, 'sessions', 'Sessions');
    barChart($('h-rooms'), history.daily, 'rooms_created', 'Rooms created');
    barChart($('h-joins'), history.daily, 'room_joins', 'Successful joins');
    barChart($('h-matches'), history.daily, 'matches_started', 'Matches started');
    barChart($('h-peak-online'), history.daily, 'peak_online', 'Peak online');
    barChart($('h-peak-rooms'), history.daily, 'peak_in_rooms', 'Peak in rooms');
    distribution('d-platform', now.platform, history.dimensions.platform, history.days);
    distribution('d-version', now.version, history.dimensions.version, history.days,
      function (v) { return /^[0-9]/.test(v) ? 'v' + v : v; });
    distribution('d-country', now.country, history.dimensions.country, history.days, countryText);
    dailyTable(history.daily);
    rejects(history);
    abuse(history);
    $('status').textContent = 'Updated ' + timeLabel.format(summary.generated) + ' (Sao Paulo)';
  }

  // One load at a time; a failed load keeps the numbers of the last one that worked and says so.
  var loading = null;
  var loadAgain = false;
  function load() {
    if (loading) { loadAgain = true; return loading; }
    var days = $('range').value;
    $('status').textContent = 'Loading…';
    loading = Promise.all([api('/admin/api/summary'), api('/admin/api/history?days=' + encodeURIComponent(days))])
      .then(function (r) { render(r[0], r[1]); })
      .catch(function (error) {
        if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
        $('status').textContent = (error && error.message ? error.message : 'Could not load the metrics.') + ' The numbers shown are from the last load.';
      })
      .then(function () {
        loading = null;
        if (loadAgain && token) { loadAgain = false; return load(); }
        loadAgain = false;
      });
    return loading;
  }

  var bugReports = [];
  var bugStats = null;
  var bugPage = 0;
  var bugTicket = '';
  var bugLoadingTicket = '';
  var bugCurrent = null;
  var bugLogText = '';
  var bugOrigin = null;
  var bugRowNodes = {};
  var bugSaving = false;
  var stampLabel = new Intl.DateTimeFormat('en-GB', { timeZone: ZONE, day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit' });
  var bugDayLabel = new Intl.DateTimeFormat('en-CA', { timeZone: ZONE, year: 'numeric', month: '2-digit', day: '2-digit' });
  var BUG_STATUSES = {
    new: ['New', 'The report has not been reviewed yet.'],
    investigating: ['Investigating', 'The report is being investigated.'],
    awaiting_player_test: ['Awaiting player test', 'The player is asked in the launcher whether a possible fix solved the issue. Write the test instructions as the message; saving a new message asks again. The answer never changes the status.'],
    fixed: ['Fixed', 'The problem has been corrected. Only Fixed carries a version.'],
    cannot_reproduce: ['Cannot reproduce', 'The problem could not be reproduced with the available information.'],
    duplicate: ['Duplicate', 'The same problem is already tracked by another report.'],
    not_a_bug: ['Not a bug', 'The reported behavior is expected or is not a Catherine: Full Body PC bug.'],
    closed: ['Closed', 'The report was finished without a specific fix or a more precise status. It does not mean Fixed.']
  };
  var FEEDBACK_LABELS = { pending: 'Awaiting response', fixed: 'Player confirmed fixed', not_fixed: 'Still happening' };
  var SESSION_ENDS = { device_lost: 'Vulkan device lost', gpu_assertion: 'GPU assertion', out_of_memory: 'Out of memory',
    native_exception: 'Native exception', fatal_stop: 'Fatal stop', hang: 'Hang' };
  var CRASH_ENDS = ['device_lost', 'gpu_assertion', 'out_of_memory', 'native_exception', 'fatal_stop'];
  var ONLINE_FIELDS = [['service', 'Online service'], ['mode', 'Mode'], ['lobby_state', 'Lobby state'], ['role', 'Role'],
    ['protocol', 'Online protocol'], ['connect_failure', 'Connect failure'], ['disconnect_reason', 'Disconnect reason'],
    ['rtt_ms', 'Round trip'], ['jitter_ms', 'Jitter'], ['packets_sent', 'Packets sent'], ['packets_received', 'Packets received'],
    ['packets_lost', 'Packets lost'], ['retransmits', 'Retransmits'], ['sync_failure', 'Sync failure']];
  var ONLINE_MODES = { none: 'None', versus_ranked: 'Versus, ranked', versus_casual: 'Versus, casual', versus_private: 'Versus, private',
    coop: 'Co-op', local: 'Local' };

  function statusName(status) { return BUG_STATUSES[status] ? BUG_STATUSES[status][0] : String(status); }
  function words(value) { var text = String(value).replace(/_/g, ' '); return text.charAt(0).toUpperCase() + text.slice(1); }
  function isCrash(r) { return CRASH_ENDS.indexOf(r.session_end) >= 0 || (r.dump_status !== undefined && r.dump_status !== 'none'); }
  function onlineSession(r) { return Boolean(r.online_mode) && r.online_mode !== 'none'; }

  function bugOptions(id, key) {
    var select = $(id);
    var chosen = select.value;
    var seen = {};
    bugReports.forEach(function (r) { seen[r[key]] = true; });
    clear(select);
    var all = el('option', '', 'All');
    all.value = '';
    select.appendChild(all);
    Object.keys(seen).sort().forEach(function (value) {
      var option = el('option', '', value || '–');
      option.value = value;
      select.appendChild(option);
    });
    select.value = seen[chosen] ? chosen : '';
  }

  function matchesSearch(r, query) {
    if (!query) return true;
    return [r.ticket, r.description || r.preview, r.launcher_version, r.game_build, r.game_version, r.title_id, r.operating_system, r.log_file]
      .some(function (value) { return String(value || '').toLowerCase().indexOf(query) >= 0; });
  }

  function bugShown() {
    var query = $('bug-search').value.trim().toLowerCase();
    var version = $('bug-version').value;
    var build = $('bug-build').value;
    var day = $('bug-day').value;
    var status = $('bug-status-filter').value;
    var feedback = $('bug-feedback-filter').value;
    var crash = $('bug-crash-filter').value;
    var online = $('bug-online-filter').value;
    return bugReports.filter(function (r) {
      return matchesSearch(r, query) && (!version || r.launcher_version === version) && (!build || r.game_build === build) &&
        (!day || bugDayLabel.format(r.ms) === day) && (!status || r.status === status) && (!feedback || r.player_feedback === feedback) &&
        (!crash || (crash === 'crash' && isCrash(r)) || (crash === 'dump' && r.dump_status === 'stored') || (crash === 'none' && !isCrash(r))) &&
        (!online || (online === 'session' && onlineSession(r)) || (online === 'sent' && Boolean(r.online_mode)) || (online === 'none' && !r.online_mode));
    });
  }

  function pageCount(shown) { return Math.max(1, Math.ceil(shown.length / PAGE_SIZE)); }

  function showNewCount() {
    var count = bugReports.filter(function (r) { return r.status === 'new'; }).length;
    var badge = $('bug-new-count');
    badge.textContent = fmt(count);
    badge.className = count > 0 ? 'tab-count active' : 'tab-count';
    badge.title = count + ' ' + (count === 1 ? 'report' : 'reports') + ' with status New';
  }

  function statCard(parent, label, value, attention) {
    var card = el('div', attention ? 'stat attention' : 'stat');
    card.appendChild(el('span', 'stat-value', fmt(value)));
    card.appendChild(el('span', 'stat-label', label));
    parent.appendChild(card);
  }

  function statTable(parent, title, counts, label) {
    var keys = Object.keys(counts || {}).filter(function (key) { return counts[key] > 0; });
    var box = el('div');
    box.appendChild(el('h3', '', title));
    if (!keys.length) { box.appendChild(el('p', 'muted', 'No data yet.')); parent.appendChild(box); return; }
    var node = el('table');
    table(node, ['', 'Reports'], keys.map(function (key) { return [label(key), fmt(counts[key])]; }), function () { return ''; }, []);
    box.appendChild(node);
    parent.appendChild(box);
  }

  function renderStats() {
    var cards = $('bug-stats');
    var more = $('bug-stats-more');
    clear(cards);
    clear(more);
    var s = bugStats;
    if (!s) return;
    statCard(cards, 'Reports kept', s.reports);
    statCard(cards, 'New', s.by_status.new, s.by_status.new > 0);
    statCard(cards, 'Awaiting player test', s.by_status.awaiting_player_test);
    statCard(cards, 'Still happening', s.by_feedback.not_fixed, s.by_feedback.not_fixed > 0);
    statCard(cards, 'Crashed', s.crashes);
    statCard(cards, 'Minidumps stored', s.dumps.stored);
    statCard(cards, 'In an online mode', s.online_sessions);
    statCard(cards, 'Last 24 hours', s.last_day);
    statCard(cards, 'Last 7 days', s.last_week);
    statTable(more, 'By status', s.by_status, statusName);
    statTable(more, 'By session end', s.by_session_end, function (key) { return SESSION_ENDS[key] || 'No crash or stop line'; });
    statTable(more, 'By online mode', s.by_online_mode, function (key) { return ONLINE_MODES[key] || words(key); });
    statTable(more, 'By launcher version', s.by_launcher_version, function (key) { return key; });
  }

  function badge(kind, key, label) { return el('span', 'badge ' + kind + ' ' + key, label); }

  function bugFact(list, name, value) {
    list.appendChild(el('dt', '', name));
    list.appendChild(el('dd', '', value === undefined || value === null || value === '' ? '–' : String(value)));
  }

  function stamp(ms) { return ms ? stampLabel.format(ms) + ' (Sao Paulo)' : '–'; }

  // The state is the Worker's (player_feedback); the last answer is shown as stored, with the request it answered.
  function bugFeedbackFacts(r) {
    var label = FEEDBACK_LABELS[r.player_feedback];
    var last = r.player_feedback_last;
    var list = $('bug-feedback-facts');
    clear(list);
    $('bug-feedback').hidden = !label && !last;
    $('bug-feedback-state').textContent = label || 'No test request open';
    if (label) bugFact(list, 'Test request', stamp(r.feedback_request_revision) + ' · revision ' + r.feedback_request_revision);
    if (!last) return;
    bugFact(list, last.current ? 'Response' : 'Last response (earlier request)', FEEDBACK_LABELS[last.result]);
    if (!last.current) bugFact(list, 'Answered revision', String(last.revision));
    bugFact(list, 'Response time', stamp(last.at));
    bugFact(list, 'Launcher version used for the test', last.launcher_version);
    bugFact(list, 'Game build used for the test', last.game_build);
  }

  function onlineValue(field, value) {
    if (field === 'mode') return ONLINE_MODES[value] || words(value);
    if (field === 'rtt_ms' || field === 'jitter_ms') return fmt(value) + ' ms';
    if (field === 'protocol') return String(value);
    return typeof value === 'number' ? fmt(value) : words(value);
  }

  function bugOnlineFacts(online) {
    var list = $('bug-online-facts');
    clear(list);
    $('bug-online').hidden = !online;
    if (!online) return;
    ONLINE_FIELDS.forEach(function (pair) {
      if (online[pair[0]] !== undefined) bugFact(list, pair[1], onlineValue(pair[0], online[pair[0]]));
    });
    if (online.packets_sent > 0 && online.packets_lost !== undefined) {
      bugFact(list, 'Loss', (100 * online.packets_lost / online.packets_sent).toFixed(2) + ' % of packets sent');
    }
  }

  function showBugStatusMeaning() {
    var status = $('bug-status').value;
    $('bug-status-meaning').textContent = BUG_STATUSES[status][1];
    $('bug-fixed-field').hidden = status !== 'fixed';
  }

  function bugStatusForm(r) {
    $('bug-status').value = BUG_STATUSES[r.status] ? r.status : 'new';
    $('bug-fixed').value = r.fixed_version || '';
    $('bug-message').value = r.player_message || '';
    $('bug-status-note').textContent = '';
    showBugStatusMeaning();
    bugFeedbackFacts(r);
  }

  function bugDumpLabel(r) {
    if (r.dump_status === 'stored') return 'Stored · ' + r.dump_file + ' · ' + fmt(r.dump_bytes) + ' bytes';
    if (r.dump_status === 'uploading') return 'Announced, upload not finished · ' + r.dump_file + ' · ' + fmt(r.dump_stored) + ' of ' + fmt(r.dump_bytes) + ' bytes';
    return 'No crash report';
  }

  function bugEndLabel(r) {
    var name = SESSION_ENDS[r.session_end];
    return name ? name + ': ' + r.session_end_line : 'No crash or stop line in the sent log';
  }

  // What the launcher's Bug Report wrote into the log: its session line, the puzzle capture sections and TIMING
  // VALIDATION. Only reads lines; null when the log holds none of them.
  function gameplayDiagnostics(text) {
    var lines = String(text || '').split('\n');
    var out = { facts: [], timing: [], occupancy: [], anomalies: [] };
    var sections = [];
    var section = null;
    var episodes = [];
    var timing = -1;
    var dropped = 0;
    var any = false;
    lines.forEach(function (line, i) {
      if (line.indexOf('Bug Report session: ') === 0) {
        any = true;
        var names = [['build ', 'Build'], ['frame rate ', 'Frame rate'], ['render ', 'Render resolution'], ['window ', 'Window'],
          ['puzzle capture ', 'Capture completeness']];
        var last = null;
        line.slice(20).split(' | ').forEach(function (part, n) {
          var name = names.filter(function (pair) { return part.indexOf(pair[0]) === 0; })[0];
          if (n < 2 || name) {
            last = n === 0 ? ['Session', part] : n === 1 ? ['Session role', part] : [name[1], part.slice(name[0].length)];
            out.facts.push(last);
          } else if (last) {
            last[1] += ' | ' + part;
          }
        });
      } else if (line.indexOf('Bug Report: left out ') === 0) {
        any = true;
        out.facts.push(['Left out by the Bug Report', line.slice(12)]);
      } else if (line.indexOf('=== CFB PUZZLE CAPTURE BEGIN | ') === 0) {
        any = true;
        section = { name: line.slice(31).split(' |')[0], payload: '', data: 0, end: false };
        sections.push(section);
      } else if (line.indexOf('=== CFB PUZZLE CAPTURE END | ') === 0) {
        if (section) section.end = true;
        section = null;
      } else if (section && line.indexOf('PUZZLE PAYLOAD | ') === 0) {
        section.payload = line.slice(17);
      } else if (section && line.indexOf('PUZZLE DATA ') === 0) {
        section.data += 1;
      } else if (line.indexOf('EPISODE ') === 0) {
        episodes.push(line);
        var count = /\(dropped (\d+)\)/.exec(line);
        if (count) dropped += Number(count[1]);
      } else if (line.indexOf('PUZZLE CAPTURE START | ') === 0) {
        any = true;
        out.facts.push(['Capture start', line.slice(23)]);
      } else if (line === 'TIMING VALIDATION') {
        any = true;
        timing = i;
        out.timing = [];
        out.occupancy = [];
      } else if (timing >= 0 && (line === '' || line.indexOf('=== CFB PUZZLE') === 0 || line.indexOf('PUZZLE CAPTURE: ') === 0)) {
        timing = -1;
      } else if (timing >= 0 && line.indexOf('  ') !== 0 && out.timing.length < 60) {
        out.timing.push(line);
      }
      if (/^Block (occupancy|movement|collapse)/.test(line) && out.occupancy.length < 40) out.occupancy.push(line);
      if (out.anomalies.length < 40 && (/: (TOO FAST|TOO SLOW|INCONSISTENT)\b|TIMING REGRESSION OBSERVED|^Capture usable: no|^Hang:|^CRASH REPORT/.test(line) ||
          /before it [1-9]\d* \(premature\)|rejected after reservation [1-9]|\(dropped [1-9]/.test(line))) {
        out.anomalies.push(line);
      }
    });
    if (!any) return null;
    if (episodes.length) {
      var places = {};
      episodes.forEach(function (e) {
        var where = /stage \d+ floor \d+ difficulty \d+/.exec(e);
        if (where) places[where[0]] = true;
      });
      out.facts.push(['Episodes', episodes.length + ' shown' + (Object.keys(places).length ? ' · ' + Object.keys(places).join(', ') : '') +
        ' · dropped events ' + dropped]);
    }
    var whole = null;
    sections.forEach(function (s) {
      if (/^(final|hang) /.test(s.name) && s.end && s.data) whole = s;
    });
    out.facts.push(['Capture sections', sections.length ? sections.map(function (s) {
      return s.name + (s.end ? '' : ' (no end line)');
    }).join(', ') : 'none']);
    if (whole) {
      var wanted = /in (\d+) lines/.exec(whole.payload);
      var complete = wanted && Number(wanted[1]) === whole.data;
      out.facts.push(['Encoded capture', whole.name + ': ' + whole.data + (wanted ? ' of ' + wanted[1] : '') + ' lines' +
        (complete ? ', all present' : ', incomplete')]);
    } else {
      out.facts.push(['Encoded capture', 'not in the sent log']);
    }
    return out;
  }

  function showGameplayDiagnostics(text) {
    var found = gameplayDiagnostics(text);
    $('bug-gameplay').hidden = !found;
    var list = $('bug-gameplay-facts');
    clear(list);
    if (!found) return;
    found.facts.forEach(function (pair) { bugFact(list, pair[0], pair[1]); });
    $('bug-anomalies-title').textContent = 'Detected anomalies (' + found.anomalies.length + ')';
    $('bug-anomalies').textContent = found.anomalies.length ? found.anomalies.join('\n') : 'None in the sent log.';
    $('bug-timing').textContent = found.timing.length ? found.timing.join('\n') : 'No TIMING VALIDATION block in the sent log.';
    $('bug-occupancy').textContent = found.occupancy.length ? found.occupancy.join('\n') : 'No block occupancy lines in the sent log.';
  }

  function bugDetail(r) {
    bugTicket = r.ticket;
    bugLoadingTicket = '';
    bugCurrent = r;
    bugLogText = r.log_text;
    $('bug-title').textContent = r.ticket;
    $('bug-text').textContent = r.description;
    var facts = $('bug-facts');
    clear(facts);
    bugFact(facts, 'Report ID', r.ticket);
    bugFact(facts, 'Submitted', stamp(r.ms));
    bugFact(facts, 'Status', statusName(r.status));
    bugFact(facts, 'Status updated', stamp(r.status_updated_at));
    if (r.status === 'fixed') bugFact(facts, 'Fixed in version', r.fixed_version);
    bugFact(facts, 'Developer message', r.player_message);
    bugFact(facts, 'Player feedback', FEEDBACK_LABELS[r.player_feedback] || '–');
    bugFact(facts, 'Launcher version', r.launcher_version);
    bugFact(facts, 'Game build', r.game_build);
    bugFact(facts, 'Game version', r.game_version);
    bugFact(facts, 'TITLE_ID', r.title_id);
    bugFact(facts, 'Operating system', r.operating_system);
    bugFact(facts, 'Original log file', r.log_file);
    bugFact(facts, 'Log clipped', r.log_clipped === 'yes' ? 'Yes, parts were left out (see the log)' : 'No');
    bugFact(facts, 'Session end', bugEndLabel(r));
    bugFact(facts, 'Crash report', bugDumpLabel(r));
    if (r.dump_status !== 'none') bugFact(facts, 'Crash report SHA-256', r.dump_sha256);
    bugOnlineFacts(r.online);
    showGameplayDiagnostics(r.log_text);
    $('bug-download-dump').hidden = r.dump_status !== 'stored';
    $('bug-log').textContent = bugLogText;
    $('bug-note').textContent = '';
    bugStatusForm(r);
    $('bug-detail').hidden = false;
    renderBugList();
  }

  function revealBugDetail() {
    $('bug-detail').scrollIntoView({ block: 'start' });
    $('bug-title').focus({ preventScroll: true });
  }

  function openBugReport(ticket, origin) {
    bugLoadingTicket = ticket;
    return api('/admin/api/incidents/' + encodeURIComponent(ticket)).then(function (report) {
      if (report.ticket !== bugLoadingTicket) return;
      bugOrigin = origin || null;
      bugDetail(report);
      $('bug-back').href = $('bug-back-end').href = '#' + bugRowId(report.ticket);
      revealBugDetail();
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket !== bugLoadingTicket) return;
      bugLoadingTicket = '';
      $('bug-count').textContent = 'Could not open ' + ticket + '.';
    });
  }

  function forgetBugReport() {
    bugTicket = '';
    bugLoadingTicket = '';
    bugCurrent = null;
    bugLogText = '';
    bugOrigin = null;
    $('bug-log').textContent = '';
    $('bug-gameplay').hidden = true;
    $('bug-detail').hidden = true;
  }

  function closeBugReport() {
    forgetBugReport();
    renderBugList();
  }

  function toggleBugReport(ticket, origin) {
    if (ticket === bugTicket) closeBugReport();
    else openBugReport(ticket, origin);
  }

  function bugRowId(ticket) { return 'report-' + ticket; }

  function bugListPlace(ticket) {
    var list = $('bug-list-scroll');
    var row = bugRowNodes[ticket];
    var rowTop = row ? row.getBoundingClientRect().top : 0;
    return { ticket: ticket, page: bugPage, pageX: window.scrollX, pageY: window.scrollY, listTop: list.scrollTop, listLeft: list.scrollLeft,
      rowTop: rowTop, rowInList: rowTop - list.getBoundingClientRect().top, hadRow: Boolean(row) };
  }

  // The saved offsets come first; the row's anchor then corrects for rows added or removed above it since. A row that
  // moved to another page brings its page back first.
  function restoreBugListPlace(place) {
    var list = $('bug-list-scroll');
    if (!bugRowNodes[place.ticket]) {
      var at = bugShown().map(function (r) { return r.ticket; }).indexOf(place.ticket);
      if (at >= 0) { bugPage = Math.floor(at / PAGE_SIZE); renderBugList(); }
    }
    window.scrollTo(place.pageX, place.pageY);
    list.scrollTop = place.listTop;
    list.scrollLeft = place.listLeft;
    var row = bugRowNodes[place.ticket];
    if (!row || !place.hadRow) {
      list.focus({ preventScroll: true });
      return false;
    }
    list.scrollTop += row.getBoundingClientRect().top - list.getBoundingClientRect().top - place.rowInList;
    var drift = row.getBoundingClientRect().top - place.rowTop;
    if (drift) window.scrollTo(place.pageX, window.scrollY + drift);
    var button = row.firstChild && row.firstChild.firstChild;
    if (button) button.focus({ preventScroll: true });
    return true;
  }

  function bugMissingNote(ticket) {
    var stored = bugReports.some(function (r) { return r.ticket === ticket; });
    return stored ? ticket + ' no longer matches the current filters.' : ticket + ' is no longer in the report list.';
  }

  function backToBugList(event) {
    if (event && event.preventDefault) event.preventDefault();
    var origin = bugOrigin;
    closeBugReport();
    if (origin && !restoreBugListPlace(origin)) $('bug-list-note').textContent = bugMissingNote(origin.ticket);
  }

  function downloadBugFile(path, extension, what) {
    var ticket = bugTicket;
    if (!ticket) return Promise.resolve();
    return request('/admin/api/incidents/' + encodeURIComponent(ticket) + '/' + path).then(function (r) {
      var named = /filename="([^"]+)"/.exec(r.headers.get('Content-Disposition') || '');
      return r.blob().then(function (blob) {
        var url = URL.createObjectURL(new Blob([blob], { type: 'application/octet-stream' }));
        var link = el('a');
        link.href = url;
        link.download = named ? named[1] : ticket + extension;
        link.click();
        setTimeout(function () { URL.revokeObjectURL(url); }, 1000);
      });
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-note').textContent = 'Could not download ' + what + '.';
    });
  }

  function copyBugLog() {
    if (!bugLogText) return Promise.resolve();
    var say = function (text) { $('bug-note').textContent = text; };
    if (!navigator.clipboard || !navigator.clipboard.writeText) { say('Copying is not available in this browser.'); return Promise.resolve(); }
    return navigator.clipboard.writeText(bugLogText).then(function () { say('Log copied.'); }, function () { say('Could not copy the log.'); });
  }

  function setBugSaving(busy) {
    bugSaving = busy;
    $('bug-status-save').disabled = busy;
  }

  // The answer is the saved status; the report stays open where it is, with no second request.
  function saveBugStatus() {
    var ticket = bugTicket;
    if (!ticket || bugSaving) return Promise.resolve();
    setBugSaving(true);
    var status = $('bug-status').value;
    var change = { status: status, fixed_version: status === 'fixed' ? $('bug-fixed').value.trim() : '', player_message: $('bug-message').value };
    return request('/admin/api/incidents/' + encodeURIComponent(ticket) + '/status', JSON.stringify(change)).then(function (r) {
      return r.json();
    }).then(function (saved) {
      bugReports.forEach(function (r) {
        if (r.ticket === ticket) { r.status = saved.status; r.status_updated_at = saved.status_updated_at; r.player_feedback = saved.player_feedback; }
      });
      if (ticket !== bugTicket) { renderBugList(); return; }
      var merged = {};
      Object.keys(bugCurrent).forEach(function (key) { merged[key] = bugCurrent[key]; });
      ['player_feedback_at', 'player_feedback_launcher_version', 'player_feedback_game_build', 'player_feedback_last'].forEach(function (key) { delete merged[key]; });
      Object.keys(saved).forEach(function (key) { merged[key] = saved[key]; });
      bugDetail(merged);
      $('bug-status-note').textContent = 'Saved.';
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket === bugTicket) $('bug-status-note').textContent = 'Could not save the status. Check the version and the message; nothing was changed.';
    }).then(function () { setBugSaving(false); });
  }

  var BUG_COLUMNS = ['Report ID', 'Status', 'Player feedback', 'Submitted', 'Launcher', 'Game build', 'Crash', 'Online', 'Operating system', 'Description'];
  var BUG_COLUMN_CLASSES = ['col-id', 'col-status', 'col-feedback', 'col-submitted', 'col-launcher', 'col-build', 'col-crash', 'col-online', 'col-os', 'bug-summary'];

  function removeBugReport(ticket) {
    var origin = bugTicket === ticket ? bugOrigin : null;
    bugReports = bugReports.filter(function (r) { return r.ticket !== ticket; });
    if (bugTicket === ticket || bugLoadingTicket === ticket) forgetBugReport();
    bugOptions('bug-version', 'launcher_version');
    bugOptions('bug-build', 'game_build');
    renderBugList();
    $('bug-count').textContent = ticket + ' deleted. ' + $('bug-count').textContent;
    if (origin) restoreBugListPlace(origin);
  }

  function setDeleteBusy(busy) {
    deleting = busy;
    $('delete-cancel').disabled = busy;
    $('delete-confirm').disabled = busy;
  }

  function openDelete() {
    if (!bugTicket) return;
    deleteTicket = bugTicket;
    $('delete-title').textContent = 'Delete ' + deleteTicket + ' permanently?';
    $('delete-error').textContent = '';
    setDeleteBusy(false);
    $('delete-backdrop').hidden = false;
    $('delete-cancel').focus();
  }

  function closeDelete() {
    if (deleting) return;
    deleteTicket = '';
    $('delete-backdrop').hidden = true;
  }

  function confirmDelete() {
    var ticket = deleteTicket;
    if (!ticket || deleting) return Promise.resolve();
    setDeleteBusy(true);
    var finish = function () {
      setDeleteBusy(false);
      deleteTicket = '';
      $('delete-backdrop').hidden = true;
      removeBugReport(ticket);
    };
    return request('/admin/api/incidents/' + encodeURIComponent(ticket), undefined, 'DELETE').then(finish, function (error) {
      if (error instanceof AuthError) { setDeleteBusy(false); signOut('The token was not accepted.'); return; }
      if (error && error.status === 404) { finish(); return; }
      setDeleteBusy(false);
      $('delete-error').textContent = 'Could not delete the report. Try again.';
    });
  }

  function bugTicketCell(r) {
    var td = el('td', 'col-id');
    var button = el('button', 'ticket', r.ticket);
    button.type = 'button';
    button.addEventListener('click', function () { toggleBugReport(r.ticket, bugListPlace(r.ticket)); });
    td.appendChild(button);
    return td;
  }

  function badgeCell(cls, node) {
    if (!node) return el('td', cls + ' muted', '–');
    var td = el('td', cls);
    td.appendChild(node);
    return td;
  }

  function crashBadge(r) {
    if (!isCrash(r)) return null;
    var name = SESSION_ENDS[r.session_end] || 'Crash';
    return badge('crash-badge', r.session_end, r.dump_status === 'stored' ? name + ' · dump' : name);
  }

  // Rebuilding the table must not move the list, so its scroll offsets are put back afterwards.
  function renderBugList() {
    var shown = bugShown();
    var pages = pageCount(shown);
    if (bugPage >= pages) bugPage = pages - 1;
    var from = bugPage * PAGE_SIZE;
    var page = shown.slice(from, from + PAGE_SIZE);
    var list = $('bug-list-scroll');
    var top = list.scrollTop;
    var left = list.scrollLeft;
    showNewCount();
    $('bug-list-note').textContent = '';
    var body = table($('bug-list'), BUG_COLUMNS, page.map(function (r) {
      return [bugTicketCell(r), badgeCell('col-status', badge('status-badge', r.status, statusName(r.status))),
        badgeCell('col-feedback', FEEDBACK_LABELS[r.player_feedback] ? badge('feedback-badge', r.player_feedback, FEEDBACK_LABELS[r.player_feedback]) : null),
        stampLabel.format(r.ms), r.launcher_version, r.game_build, badgeCell('col-crash', crashBadge(r)),
        onlineSession(r) ? ONLINE_MODES[r.online_mode] || words(r.online_mode) : (r.online_mode ? 'Not in a mode' : ''),
        r.operating_system, r.preview];
    }), function (i) { return page[i].ticket === bugTicket ? 'selected' : ''; }, BUG_COLUMN_CLASSES);
    bugRowNodes = {};
    page.forEach(function (r, i) {
      var row = body.children[i];
      row.id = bugRowId(r.ticket);
      bugRowNodes[r.ticket] = row;
    });
    list.scrollTop = top;
    list.scrollLeft = left;
    $('bug-count').textContent = !bugReports.length ? 'No reports yet.'
      : shown.length === bugReports.length ? fmt(shown.length) + ' reports' : fmt(shown.length) + ' of ' + fmt(bugReports.length) + ' reports';
    $('bug-page').textContent = shown.length ? 'Page ' + (bugPage + 1) + ' of ' + pages + ' · ' + fmt(from + 1) + '–' + fmt(from + page.length) : '';
    $('bug-prev').disabled = bugPage === 0;
    $('bug-next').disabled = bugPage >= pages - 1;
  }

  function filterChanged() {
    bugPage = 0;
    renderBugList();
  }

  function turnPage(step) {
    var pages = pageCount(bugShown());
    var next = Math.min(pages - 1, Math.max(0, bugPage + step));
    if (next === bugPage) return;
    bugPage = next;
    renderBugList();
    $('bug-list-scroll').scrollTop = 0;
  }


  function loadBugReports() {
    $('bug-count').textContent = 'Loading…';
    return api('/admin/api/incidents').then(function (r) {
      bugReports = r.incidents || [];
      bugStats = r.stats || null;
      bugOptions('bug-version', 'launcher_version');
      bugOptions('bug-build', 'game_build');
      renderStats();
      renderBugList();
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-count').textContent = (error && error.message ? error.message : 'Could not load the reports.') + ' The list shown is from the last load.';
    });
  }

  // Dashboard shows the lobby's metrics for the range in its toolbar; Bugs is wider. A view an older page remembered
  // (one of its separate lobby tabs) opens the Dashboard.
  function showView(name) {
    view = VIEWS.indexOf(name) >= 0 ? name : 'dashboard';
    if (kept) writeStored(VIEW_KEY, view === 'dashboard' ? '' : view);
    VIEWS.forEach(function (v) {
      $('view-' + v).hidden = v !== view;
      $('tab-' + v).setAttribute('aria-selected', String(v === view));
    });
    $('top').className = view === 'bugs' ? 'top wide' : 'top';
    $('main').className = view === 'bugs' ? 'wide' : '';
  }

  function setMenu(open) {
    menuOpen = open;
    $('session-menu').hidden = !open;
    $('menu-button').setAttribute('aria-expanded', String(open));
  }

  function showSessionState() {
    $('session-state').textContent = kept
      ? 'Signed in. The token is kept for this tab only, until you sign out or close the tab.'
      : 'Signed in. The token is held in memory only; reloading the page asks for it again.';
  }

  // Both areas load at once, so the Bug reports tab shows its count of new reports from the start.
  function showDashboard() {
    $('login').hidden = true;
    $('dash').hidden = false;
    $('session').hidden = false;
    setMenu(false);
    showSessionState();
    if (timer) clearInterval(timer);
    timer = setInterval(function () { if (!document.hidden && view !== 'bugs') load(); }, 60000);
    load();
    loadBugReports();
  }

  function signOut(message) {
    token = '';
    storeToken('');
    writeStored(VIEW_KEY, '');
    if (timer) clearInterval(timer);
    timer = null;
    bugReports = [];
    bugStats = null;
    bugPage = 0;
    $('bug-new-count').textContent = '–';
    $('bug-new-count').className = 'tab-count';
    deleting = false;
    deleteTicket = '';
    $('delete-backdrop').hidden = true;
    clear($('bug-list'));
    renderStats();
    setBugSaving(false);
    forgetBugReport();
    showView('dashboard');
    setMenu(false);
    $('session').hidden = true;
    $('dash').hidden = true;
    $('login').hidden = false;
    $('remember').checked = false;
    $('token').value = '';
    $('login-error').textContent = message || '';
    $('token').focus();
  }

  $('login').addEventListener('submit', function (event) {
    event.preventDefault();
    token = $('token').value.trim();
    $('token').value = '';
    if (!token) return;
    storeToken($('remember').checked ? token : '');
    $('login-error').textContent = '';
    showDashboard();
  });
  VIEWS.forEach(function (v) {
    $('tab-' + v).addEventListener('click', function () {
      showView(v);
      if (v === 'bugs') loadBugReports();
      else load();
    });
  });
  $('refresh').addEventListener('click', load);
  $('range').addEventListener('change', load);
  $('bug-refresh').addEventListener('click', loadBugReports);
  $('bug-download').addEventListener('click', function () { return downloadBugFile('log', '.log', 'the log'); });
  $('bug-download-dump').addEventListener('click', function () { return downloadBugFile('dump', '.dmp', 'the minidump'); });
  $('bug-copy').addEventListener('click', copyBugLog);
  $('bug-close').addEventListener('click', backToBugList);
  $('bug-back').addEventListener('click', backToBugList);
  $('bug-back-end').addEventListener('click', backToBugList);
  $('bug-status').addEventListener('change', showBugStatusMeaning);
  $('bug-status-save').addEventListener('click', saveBugStatus);
  $('bug-prev').addEventListener('click', function () { turnPage(-1); });
  $('bug-next').addEventListener('click', function () { turnPage(1); });
  $('bug-search').addEventListener('input', filterChanged);
  ['bug-version', 'bug-build', 'bug-day', 'bug-status-filter', 'bug-feedback-filter', 'bug-crash-filter', 'bug-online-filter'].forEach(function (id) {
    $(id).addEventListener('change', filterChanged);
  });
  $('signout').addEventListener('click', function () { signOut(''); });
  $('menu-button').addEventListener('click', function () {
    setMenu(!menuOpen);
    if (menuOpen) $('signout').focus();
  });
  document.addEventListener('click', function (event) {
    if (menuOpen && !$('session').contains(event.target)) setMenu(false);
  });
  $('bug-delete').addEventListener('click', openDelete);
  $('delete-cancel').addEventListener('click', closeDelete);
  $('delete-confirm').addEventListener('click', confirmDelete);
  $('delete-backdrop').addEventListener('click', function (event) { if (event.target === $('delete-backdrop')) closeDelete(); });
  document.addEventListener('keydown', function (event) {
    if (deleteTicket && event.key === 'Tab') {
      event.preventDefault();
      ($('delete-cancel') === document.activeElement ? $('delete-confirm') : $('delete-cancel')).focus();
    } else if (event.key === 'Escape' && deleteTicket) {
      closeDelete();
    } else if (event.key === 'Escape' && menuOpen) {
      setMenu(false);
      $('menu-button').focus();
    }
  });

  token = readStored(KEY);
  if (token) {
    kept = true;
    $('remember').checked = true;
    showView(readStored(VIEW_KEY) || 'dashboard');
    showDashboard();
  }
}());
`;
