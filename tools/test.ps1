<#
.SYNOPSIS
  Builds and runs the focused tests: the game profile and the package identity, the settings file, the keyboard
  bindings, the cursor visibility rules, the gamepad mappings and unmapped joystick log on virtual joysticks, the window fit, the GPU tile layouts, the GPU device-lost handling, the
  swapchain policy and vblank clock, the Frame rate (choices, repeat pacing, guest flip rate, readouts), the low video memory fallbacks and sampler lifetime, the shader stage interface,
  the pipeline cache invalidation, the runtime locks, thread cancellation, broken connections, the save data mounts, the built-in DLC content, the supported builds sharing one executable on their real boot images when present, the Windows guest memory backing, the
  MOVBE/BMI1 emulation, the Jaguar RSQRTPS/RCPPS results, crash detection, crash dumps and startup stages, the launcher renderer selection, fallback and
  module pinning, frame cap and loop telemetry, the launcher window's placement, startup stages, first frame and Escape
  handling, the launcher without Vulkan and its deferred graphics card probe, the scrolling sidebar, the launcher's HTTPS
  downloads on loopback servers, the unsupported build diagnostics and the runtime import registry, Bug Report (privacy filter,
  package and optional preview, one-press sending, crash attachment, My reports, protocol client, the page, and the launcher against the report Worker
  run by Node on loopback), the report Worker itself (node --test), tools\worker.ps1 and, when Wrangler is installed
  locally, its real dry run, and the patch workflow. They use synthetic data in a temporary folder: no window, no game
  files, nothing sent beyond 127.0.0.1 and nothing deployed.
.DESCRIPTION
  Prepares what it needs by itself, like tools\build.ps1 (MSYS2 packages, pinned sources, the LGPL FFmpeg, the CMake
  configuration), and needs Node.js 22.15 or later. The tests are not part of the default build.
.PARAMETER TimingValidation
  Builds and runs only the headless gameplay, script timing, frame pacing and presentation tests, then the timing
  baseline importer's self-test (a synthetic 30 FPS capture in a temporary folder, block commit samples, and the
  capture comparison of 60, 90, 120, 144, 165 and 240 FPS sessions with a 30 FPS reference, an unsupported rate
  refused).
.PARAMETER Unicorn
  Builds the headless gameplay probe test and compares its emitted thunks with the original USA executable, including
  the Jaguar RSQRTPS/RCPPS thunks: session 065's pull normalize and hang anchor, unpatched and patched, and all 49
  patched windows; and, at 60, 90, 120, 144, 165 and 240 FPS, the production timing bytes, thunks and constants
  against the original game over equal elapsed time (game clock and slow-motion easing, play counter, SYNC, event
  frame checks, held-direction repeat), and the board's frame counters (block move commit and easing, stage timer,
  unsupported-block fall delays) for the original at 30 FPS and at each rate and the corrected bytes: the same
  instant at whole multiples of 30, under one engine frame later at 144 and 165. Then the game's own offline start-up
  network check (sign-in question, dialog manager, result reader) runs with the production MsgDialog answers: the
  earlier answer layout must reproduce session 073's endless sign-in dialog loop, the production policy (NO to the
  sign-in question, YES to continuing offline, no network import) must end the check, and the overwrite question, a
  text-pointer question and every unverified build must be refused. Last, the game's Rapunzel font code (see -Rapunzel) and
  its save code (see -SaveData).
.PARAMETER HighRefresh
  The automated validation of the 30, 60, 90, 120, 144, 165 and 240 FPS matrix and the refused Unlimited: builds only
  the targets it needs that are out of date, then runs the native timing, patch-safety and frame pacing tests, the
  Unicorn differential run of the original and production instructions at every rate, and the regression of the approved
  Autoplay sessions 067, 068 (negative), 069 and 071 against tests\fixtures\timing_sessions.json and of the interface
  sessions 059 to 062 against tests\fixtures\interface_sessions.json (also against build\logs when present). Every
  process is bounded in time. It prints the FPS matrix and the failed, skipped, unsupported and runtime-only sections.
  A missing dependency, a stale binary or a skipped check is never a pass: the exit code is 0 only when everything ran
  and passed (1 failed, 2 incomplete, 3 not started). No game, no window.
.PARAMETER GameplayProbe
  Builds only the gameplay probe test (incremental), sets up its environment and the prepared game image by itself, runs the
  test supervisor tests and the probe through the supervisor, and prints the TEST RESULT summary. No game, no window.
.PARAMETER Updater
  Builds only the self-update targets (the helper, the -UpdaterUI test launcher, the restart marker and the update, network,
  helper and download tests), runs them through the supervisor with the release package check tests and the headless -UpdaterUI
  preparation on those programs (the launcher is not started), and prints the TEST RESULT summary. Each test works in its own
  temporary folder. Nothing is installed or sent.
.PARAMETER BugReport
  Builds only the Bug Report tests and the Bug Report page tests (incremental), points them at Node.js 22.15 or later for the
  report Worker they run on loopback, runs both through the supervisor and prints the TEST RESULT summary. No game, no window.
.PARAMETER Localization
  Builds only the localization tests (incremental) and runs them through the supervisor, with the prepared game image for
  the real-archive checks. No game, no window.
.PARAMETER Gpu
  Builds only the driver call register probe, pipeline cache, vertex input (GPU compatibility profiles, and offscreen
  rendering on this PC's Vulkan GPU), device lost, presentation, shader interface, render lifetime and crash detection
  tests, runs them through the supervisor and prints the TEST RESULT summary. No game, no window.
.PARAMETER Packaging
  Builds only the installer, build diagnostics, Windows hardening and driver call register probe tests, runs the test supervisor, release check and release publishing
  tests with them through the supervisor and prints the TEST RESULT summary. Synthetic files in temporary folders only:
  nothing is packaged, no real release or player data is touched.
.PARAMETER Controllers
  Builds only the controller tests (Nintendo Controls, Keyboard Player and Controller Assignment: the pure logic, the
  gamepad runtime on SDL virtual joysticks in headless child processes, the launcher's Controls page on real Dear ImGui and
  TRG without a window, and the localization audit of its text), runs them through the supervisor and prints the TEST RESULT
  summary. Real Nintendo hardware is not exercised: the virtual controllers stand in for it. No game, no window, no audio.
.PARAMETER Install
  Builds only the game installation tests (PKG and extracted folder sources, the unsupported build diagnostics), the
  settings and keys, launcher page and localization suites, and runs them through the supervisor. No game, no window.
.PARAMETER Rapunzel
  Builds only the pt-BR Rapunzel font tests and runs them with the prepared game image, then runs the game's own font
  setup, glyph preload, text builder and release under Unicorn: the original table, the table change alone (which must
  reproduce the crash of report CFB-UZTGFS), the production change over repeated visits, and every character of the
  pt-BR Rapunzel messages with and without accents. No game, no window.
.PARAMETER Cutscenes
  Builds only the game patch, build compatibility, build diagnostics, launcher page and localization tests and runs them,
  then runs the game's own cutscene bars and screen fade under Unicorn with and without Remove Cutscene Borders: bars
  sliding in and out, fades at every bar height, canvas sizes, every Render resolution and frame rate planned together,
  and composed pictures of 720 to 2160 rows. No game, no window.
.PARAMETER SaveData
  Builds only the save data, save progress, file overlay and Exit Game tests and runs them, then runs the game's own
  save code (first start, Story positions, list, system data) under Unicorn on the production save runtime: Story kept
  through alternating Babel, Rapunzel and Colosseum results and restarts, a game stopped while it writes, failed lists
  and writes, a save folder in use, and saves of 0.1.1 (report CFB-FS5CT5). Synthetic saves in isolated temporary
  folders only: the player's are never opened. No game, no window.
.PARAMETER Parity
  The features by game build on this platform: builds only the suites behind them, plans every change of the executable on
  each supported build whose image is on this PC (USA 1.00, EU 1.00, EU 1.01), runs the game's own cutscene, font and save
  code under Unicorn, and ends with a matrix of PASS, FAIL, SKIPPED, BLOCKED, NOT VERIFIED and NOT APPLICABLE
  (tests\parity_features.tsv, parity.txt in the run's folder). A build whose executable is not here is NOT VERIFIED and
  does not stop the others. Part of the full run too. No game, no window.
.PARAMETER NoClothes
  Builds only the No Clothes, settings and keys, and localization tests (the geometry reader slot on a synthetic image and
  on the real boot image when present, the identified parts, Online Play, the setting and the model overlay wiring),
  runs them through the supervisor and prints the TEST RESULT summary. No game, no window.
.PARAMETER UpdaterUI
  Manual test, run by a person: it OPENS THE LAUNCHER. Builds trg-updater and cfb-updater-ui (the program with updates
  served from this PC only), prepares a throwaway installation with synthetic player data and a synthetic 0.2.1 package
  under the temporary folder, serves it on 127.0.0.1, and after the launcher is closed reports whether the update was
  installed and the player data kept. Nothing is published and no real installation is touched. With -Linux it does the
  same on a copy of the AppImage in dist\ (WSLg).
.PARAMETER Linux
  Runs the same headless suites on Linux instead: tools/build.sh in the WSL distribution -WslDistro, alone (every Linux
  suite) or with one of -GameplayProbe, -Updater, -BugReport, -Localization, -Gpu, -Packaging, -Controllers, -NoClothes, -Install, -Rapunzel, -Cutscenes, -SaveData, -Parity, -TimingValidation, -HighRefresh or -Unicorn. It prepares
  its own pinned sources, LGPL FFmpeg and CMake configuration in build/cmake/linux; DISPLAY and WAYLAND_DISPLAY are
  cleared, so no window opens (-UpdaterUI is the exception: a person runs it and it opens the launcher). The Windows
  update helper has no Linux counterpart; memory and the hang watchdog have POSIX suites. Prints the TEST RESULT
  summary; exit code 3 when the distribution is not usable.
.PARAMETER WslDistro
  The WSL distribution of -Linux (default CFB_WSL_DISTRO, else UbuntuBuild, the Ubuntu 20.04 release environment
  shared by all projects: ubuntu-build/docs/MIGRATION.md, ub-doctor).
.PARAMETER Jobs
  Maximum concurrent build jobs, in every mode; with 2 or more the Unicorn run overlaps the native tests (at most two Python processes).
.PARAMETER All
  The whole validation in one command: the incremental game build (tools\build.ps1), then every test and the high refresh
  matrix, with one log folder and one final report. With -Linux it runs tools/build.sh --validate-all.
.PARAMETER Verbose
  Also prints every log line. The default terminal shows only the progress area and the final report.
.NOTES
  Every run writes build\logs\validation\run_NNN (validation.log, summary.txt, summary.json, build.log, tests.log,
  high-refresh.log and one log per suite in suites\); build\logs\validation\latest holds the newest summary.txt and
  validation.log. A failed, crashed or timed out suite never stops the others; a suite whose build failed is BLOCKED.
  Exit code: 0 everything ran and passed, 1 a failure or interruption, 2 incomplete.
#>
[CmdletBinding()]
param(
    [switch]$All,
    [switch]$TimingValidation,
    [switch]$Unicorn,
    [switch]$HighRefresh,
    [switch]$GameplayProbe,
    [switch]$Updater,
    [switch]$UpdaterUI,
    [switch]$BugReport,
    [switch]$Localization,
    [switch]$Gpu,
    [switch]$Packaging,
    [switch]$Controllers,
    [switch]$NoClothes,
    [switch]$Install,
    [switch]$Rapunzel,
    [switch]$Cutscenes,
    [switch]$SaveData,
    [switch]$Parity,
    [switch]$Linux,
    [string]$WslDistro = $env:CFB_WSL_DISTRO,
    [ValidateRange(1, 4)][int]$Jobs = 1
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_high_refresh.ps1')
. (Join-Path $PSScriptRoot '_test_process.ps1')
. (Join-Path $PSScriptRoot '_validation.ps1')
. (Join-Path $PSScriptRoot '_test_modes.ps1')

$showVerbose = [bool]($PSBoundParameters.ContainsKey('Verbose') -and $PSBoundParameters['Verbose'])
$VerbosePreference = 'SilentlyContinue'
$buildDir = Join-Path $script:RepoRoot 'build\cmake\clang64'
if ($UpdaterUI -and -not $Linux) {
    if ($All -or $GameplayProbe -or $Updater -or $BugReport -or $Localization -or $Gpu -or $Packaging -or $Controllers -or $NoClothes -or $Install -or $Rapunzel -or $Cutscenes -or $SaveData -or $Parity -or $HighRefresh -or $Unicorn -or $TimingValidation) { Stop-Tool '-UpdaterUI cannot be combined with another mode.' }
    . (Join-Path $PSScriptRoot '_release.ps1')
    . (Join-Path $PSScriptRoot '_updater_ui.ps1')
    exit (Invoke-UpdaterUi $Jobs $buildDir)
}
if ($Linux) {
    $linuxModes = @(foreach ($mode in 'All', 'GameplayProbe', 'Updater', 'UpdaterUI', 'BugReport', 'Localization', 'Gpu', 'Packaging', 'Controllers', 'NoClothes', 'Install', 'Rapunzel', 'Cutscenes', 'SaveData', 'Parity', 'TimingValidation', 'HighRefresh', 'Unicorn') {
        if ((Get-Variable $mode -ValueOnly).IsPresent) { $mode } })
    if (-not $WslDistro) { $WslDistro = Find-LinuxBuildDistro }
    exit (Invoke-LinuxTests $linuxModes $Jobs $WslDistro -ShowVerbose $showVerbose)
}

# Preparation shared by every mode; the runtime DLLs go beside the test programs.
$prepareBuild = {
    $script:dependencies = Initialize-BuildDependencies
    $null = Initialize-CMakeBuild 'RelWithDebInfo' $buildDir $script:dependencies.FFmpegPrefix
    Install-FFmpegRuntime $script:dependencies.FFmpegPrefix (Join-Path $buildDir 'bin')
}
$pwsh = (Get-Process -Id $PID).Path
$buildJobs = if ($PSBoundParameters.ContainsKey('Jobs')) { $Jobs } else { 0 }

function Invoke-ScriptStep([string]$Name, [string]$Stage) {
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:RepoRoot "tests\$Name"))
    $null = Invoke-ValidationStep $Name $Stage $pwsh $arguments 900
}

function Invoke-SuiteStep([string]$Name, [string]$Prerequisite = '', [hashtable]$Options = @{}) {
    if ($Prerequisite) { Add-ValidationSkip $Name 'Standard tests' 'blocked' $Prerequisite }
    elseif ($script:ValidationStale -contains $Name) { Add-ValidationSkip $Name 'Standard tests' 'blocked' 'its build failed (see build.log), so the old program was not run' }
    else { $null = Invoke-ValidationStep $Name 'Standard tests' (Join-Path $buildDir "bin\$Name.exe") @() $script:DefaultTestSeconds $Options }
}

function Invoke-PythonStep([string]$Name, [string]$Stage, $Python, [string[]]$Arguments, [int]$Seconds) {
    if (-not $Python) { Add-ValidationSkip $Name $Stage 'not run' 'Python 3 (with the unicorn module for emulation) is unavailable'; return }
    $null = Invoke-ValidationStep $Name $Stage $Python.Exe (@($Python.Args) + @('-I', '-B') + $Arguments) $Seconds
}

# The Unicorn checks read the USA 1.00 executable and a test program that exports what it emits.
function Invoke-UnicornStep([string]$Name, [string]$Script, [string]$Exporter, [int]$Seconds) {
    $eboot = Join-Path $script:RepoRoot 'game\prepared\CUSA14836-1.00\eboot.bin'
    if (-not (Test-Path -LiteralPath $eboot -PathType Leaf)) { Add-ValidationSkip $Name 'Standard tests' 'not run' 'the USA 1.00 eboot.bin is unavailable' }
    elseif ($script:ValidationStale -contains $Exporter) { Add-ValidationSkip $Name 'Standard tests' 'blocked' "$Exporter was not built" }
    else {
        Invoke-PythonStep $Name 'Standard tests' (Get-UnicornPython) @((Join-Path $script:RepoRoot "tests\$Script"), $eboot,
            (Join-Path $buildDir "bin\$Exporter.exe")) $Seconds
    }
}

function Invoke-UnicornRapunzelStep { Invoke-UnicornStep 'unicorn_rapunzel_font' 'unicorn_rapunzel_font.py' 'cfb-rapunzel-font-tests' 120 }
function Invoke-UnicornCutsceneStep { Invoke-UnicornStep 'unicorn_cutscene_borders' 'unicorn_cutscene_borders.py' 'cfb-game-patch-tests' 120 }
function Invoke-UnicornSaveStep { Invoke-UnicornStep 'unicorn_save_progress' 'unicorn_save_progress.py' 'cfb-save-progress-tests' 120 }

# Last, so it reads every other step of this run.
function Invoke-ParityStep {
    Invoke-PythonStep 'parity_report_tests' 'Standard tests' (Get-Python) @((Join-Path $script:RepoRoot 'tests\parity_report_tests.py')) 60
    Invoke-PythonStep 'parity_matrix' 'Standard tests' (Get-Python) @((Join-Path $script:RepoRoot 'tools\parity_report.py'),
        (Join-Path $script:Validation.Directory 'summary.json'), 'windows', (Join-Path $script:Validation.Directory 'parity.txt')) 60
}

$tests = [ordered]@{
    'cfb-memory-windows-tests' = 'Windows memory tests (sparse backing, commitment, aliases, release)'
    'cfb-windows-hardening-tests' = 'Windows hardening tests (SRT walker code written through a read-write view and run from a read-execute view of the same pages, never both, fault patches through the writable alias; the game takes the current directory out of the DLL search path and the update helper loads later DLLs from System32 only; the game''s manifest declares asInvoker; stack protection in the Windows build)'
    'cfb-abi-probe-tests'      = 'driver call register probe tests (a callee that changes rdi, rbx or r15 is reported and its registers put back, as after NVIDIA 621.1''s vkGetPipelineKeyKHR; the pipeline binary key is queried only through the probe)'
    'cfb-tests'                = 'game, settings and keys tests'
    'cfb-online-view-tests'    = 'launcher Online page model tests (connection status, Settings and Friends tabs, friends and Incompatible, an old online_match_code line ignored, online settings kept by Reset, Online play off holds no link)'
    'cfb-online-menu-tests'    = 'in-game Online overlay model tests (Invite Friend for the host alone in a Ranked or Casual room, Waiting or native puzzleSettingTask Character/Stage Select, or alone on the Friend Match room screen, never for a Friend Match guest, a connected opponent or Local Colosseum, never during gameplay, results or a full room, never while an accepted incoming invitation is being joined, Triangle (Y) taken only there, the friend picker listing every friend with Available/Playing/Busy/Offline/Incompatible status and letting only available ones be invited, surviving the host/search transitions, the status line naming acceptance, the guest finishing setup, the guest joining and the peer link, closing when an accepted invitation or an opponent takes the seat, opening and closing it inviting nobody, the Search friend list picking a friend waiting in a room or going back, a page never taking the press that opened it, global invitations in safe menus while blocked over gameplay, Accept/Decline not reopening and not leaking into the menu, NativeSelectionState transitions, effective Waiting transitions ignoring the raw state two native tasks alternate, short notices)'
    'cfb-build-diagnostics-tests' = 'unsupported build diagnostics tests (junctions at and inside the installer''s working folders removed without touching their targets; the boot image builder''s SELF/ELF reader, mapper, module linking, import binding, fs:[0] and TCB scans and libc _init_env locator and the Render resolution, Skip Intro, Frame timing, Authored timing and Engine probe patterns (all found once accepted, missing or repeated ones rejected and named) run read-only on synthetic executables: valid, invalid SELF and ELF, truncated headers and segments, bad program header counts, overflowing ranges, bad file offsets, oversized images and executables, file-backed and zero-filled ranges, complete SHA-256; present, absent, invalid and misplaced modules at the production bases; unique, missing, ambiguous, partial, misplaced and broken-relationship sites with check counts and reasons, not evaluated without the module, no patch written; CPK headers and TOCs plain and obfuscated, truncated, oversized, out-of-range and without TOC, never past the TOC; Catherine identity from metadata, archive names and puzzle/keyfree content: unknown version, revision and region, unrelated, contradictory, missing, conflicting and unsafe metadata; base and update PKGs and folders read in place with equivalent reports; the installer refusing unknown builds before anything is unpacked or written, keeping the installation, settings, saves and selected sources byte for byte, cancelling, refusing a concurrent analysis of the same source and still installing the supported build; console-encrypted packages diagnosed from their metadata alone when two independent names of the game agree, unrelated and mismatched ones refused as before, every check needing the files NOT EVALUATED; imports bound, implemented, registered by the video core, not implemented and new to this build, with library, module and NID, native libc off, bounded lists; bounded, delimited log blocks without paths or dumps, the summary and end delimiter kept when detail lines are omitted by section, a terminated block after a cancelled analysis, the log kept after a normal close with Detailed logging off; synthetic files in an isolated temporary folder)'
    'cfb-import-registry-tests' = 'runtime import registry tests (the production runtime and video core linked, only their lookups run, never started: host functions and data, libScePosix as libkernel, video core symbols registered once without the kernel service, the gate the game uses unchanged, symbol names from src/import_names.inc; a synthetic game diagnosed through the registry as the loader wires it; the production MsgDialog exports called as the game calls them: the answer to every button type as mode, result 0 and button, NO to the sign-in question and every other confirmation, YES only to the game''s own message 8 (the located start-up check''s state and the NetworkMessage table''s text pointer), the check located by its instructions in synthetic images (missing, ambiguous, outside the state machine, jump table, message lookup), refused when it is not located, a progress bar running until closed, and an alternating dialog loop logged once per dialog with counts at 10 and 100; --export-msg-dialog <image> prints the located flow and the production answers for the Unicorn check)'
    'cfb-window-tests'         = 'window fit tests'
    'cfb-cursor-tests'         = 'cursor visibility tests (last device: mouse move, click, wheel, keyboard, controller; key repeat and host shortcuts ignored; stick and trigger thresholds match the runtime''s conversion, so drift and trigger noise the game ignores never hide it; held input on several controllers never overrides the mouse; connection alone changes nothing and a reconnected controller starts fresh; overlay, focus loss, minimize and restore keep the previous state without flicker; window moves and Windowed/Borderless switches under a still pointer are not mouse activity; one Show/Hide per real change)'
    'cfb-pad-tests'            = 'gamepad tests on SDL virtual joysticks in headless child processes (user gamecontrollerdb.txt beside cfb.ini: missing is silent, empty, malformed, directory and locked files are one line and startup goes on; a valid file is read once before the first enumeration, makes unmapped devices gamepads in slot order, replaces an automatic mapping, keeps every built-in mapping, a repeated GUID takes the later line, SDL_GAMECONTROLLERCONFIG keeps priority, the file is never written; unmapped joysticks logged once per identity with name, GUID, VID:PID and virtual flag, never for mapped pads, missing name or IDs, duplicates, reconnects; default layout, CFB_PAD_MAP rebinding, stick dead zone, trigger L2/R2 threshold, vibration, hotplug and keyboard player 1 unchanged; Nintendo Controls (the four face buttons traded for Xbox, Switch Pro and Steam Input virtual models, applied once, other buttons and triggers unchanged, a binding or CFB_PAD_MAP face choice never traded again, the port''s lists following the same swap, off for any value that is not a yes, ZL and ZR reported as buttons by a mapping read as full triggers); Controller Assignment on virtual models (explicit players, Disabled logged once, two models asking for one player, identical controllers sharing one assignment); disconnects releasing buttons, triggers and sticks, rumble kept with its own controller, a reconnect leaving the other player where it was and logging nobody in twice; Keyboard Player 2 and Disabled; every vibration the game asks for reaching the controller, a controller_rumble line saved by older launchers changing nothing; launcher bindings in cfb.ini applied as CFB_PAD_MAP entries with invalid lines keeping their default and L2 keeping its trigger, CFB_PAD_MAP keeping priority)'
    'cfb-pad-logic-tests'      = 'controller logic tests without SDL (Nintendo Controls: the four face buttons traded in pairs and back, every other button and the held-button masks unchanged; Keyboard Player: Player 1, Player 2 and Disabled, their slots and the slot kept for the keyboard, unusable names refused; Controller Assignment: the saved list parsed, written and bounded, unusable and repeated entries skipped, Auto removing an entry, identical controllers resolved as one model; which player each controller takes: Auto in order, nobody moved when another leaves or arrives, a returning controller taking its player back, the keyboard''s player kept free until the others are taken, requested players, Disabled, two controllers asking for one player, an Auto controller moved off a requested player, a full table; telemetry lines bounded and free of paths)'
    'cfb-runtime-tests'        = 'runtime lock and guest memory table tests'
    'cfb-thread-cancel-tests'  = 'thread cancellation tests (deferred: the request returns at once and the target leaves at its next sleep, join, condition, semaphore or event flag wait with PTHREAD_CANCELED; nothing touched after cancel and join; never forced without a cancellation point; a cancel between the pending check and an untimed wait is not lost; a canceller holding the waiter''s mutex never blocks; self, detached, concurrent and racing cancels; key destructors once; the hang report''s wait notes: a guest thread blocked in a condition, mutex, semaphore, event flag or sleep named with its wait, host id and duration, read without locks, bounded, finished once cancelled)'
    'cfb-broken-pipe-tests'    = 'broken connection tests (a write to a closed peer fails without ending the process)'
    'cfb-tiling-tests'         = 'tiling tests (GPU tile layouts and addresses)'
    'cfb-device-lost-tests'    = 'device lost tests (first fault owns the stop, no submission or wait past it, one fault query, one bounded GPU timeline printed from memory; exit code 25 from submit, present, fence, semaphore and swapchain losses and exit code 23 with one timeline from fatal GPU assertions, in child processes; an assertion racing a loss leaves one owner, one stop and its exit code; each child''s log read back by the launcher''s classifier as a device loss with its original operation, result, tick, device and fault, or as a GPU assertion, with one timeline and one stop)'
    'cfb-present-tests'        = 'presentation tests (a suboptimal image is drawn and presented; 120 and 10000 persistently suboptimal frames give one recreation and skip none; a surface alternating clean and suboptimal recreates at most once per 240 presents; out of date recreates and retries once, then skips without looping; resize, VSync, borderless and restore recreations are never held back; nothing is acquired while minimized, hidden or without surface area and the old swapchain is kept; vblank clock at 30, 60, 90, 120, 144 and 7 Hz on the exact grid for an hour; short stalls repaid, long stalls and missed deadlines give at most two vblanks back to back; 60 Hz on a 15.625 ms timer; the vblank clock still the present thread''s only timer)'
    'cfb-frame-pacing-tests'   = 'Frame rate tests (the eight choices with their exact labels 30 FPS (Original), 60, 90, 120, 144, 165 and 240 FPS and Unlimited, free of the old qualifiers and repeat wording, 30 the default, unknown and older values the original, Unlimited listed as unavailable and its engine rate 0; the vblank 60 Hz at 30 and 60 FPS and the engine rate above it, capped at 240; the guest flip rate as shadPS4 paces it (a flip only on a vblank that is a multiple of flip rate + 1); the production vblank clock (TickSchedule) at every rate on absolute deadlines: the targets 33.333 to 4.167 ms, an hour ending exactly on time with no drift at 144 and 165, at most two vblanks back to back after a stall, no burst; at every rate and host speed the game time a second equal to the original''s, a slow host slowing the guest as the original; the swap thread fed like RunPresenter on 59.94 to 360 Hz displays: every frame presented when the display keeps up, otherwise a newer frame replacing a queued one above 60 FPS only, never a repeated present, no frame waiting behind more than one present; game and presented rates counted apart in the frame counter, the title and the once-a-minute line (FPS: 120.00 (presented 60.00)); the session report with requested and engine rate, rendered, interpolated, presented and repeated FPS, median/p95/p99 frame times, late frames, VBlank stalls, replaced frames, GPU line and fallback reasons; wiring in the driver (the engine rate setter, the vblank and pacing reconfigured on a change, coalescing only above 60 FPS with the replaced frame returned to the free queue, no repeats, no 119.88 Hz report), the presenter (DropFrame counted apart), the window and the settings reader; no window, no device, no game)'
    'cfb-engine-probe-tests'   = 'engine probe and hang watch tests (the ten verified patterns of the supported executable each found once, every layout constant and rel32 target refusing the probe when changed, ambiguous and truncated images refused; the frame state, frame heap, both GPU context labels, the three job queues with a wrapped ring and the fiber list read from a simulated guest memory, unreadable parts left out without a fault, a looping list cut at its bound, every line bounded and terminated; the per-vblank sample cheap and without walks; the vblank timeline at the original 30 and at 60 with no anomaly, an engine that stops while the vblank goes on measured as an open gap of 8 s with the 16 vblanks before it kept, recovery closing the gap, a frame on the same render buffer and both GPU contexts unfinished counted; every rate above 30 FPS as one byte of the flip rate setter and nothing in the engine loop, its tasks, the app callback or the fibers, refused on a changed or patched setter; the watchdog''s engine rule (5 s without a new frame while vblanks advance, once per freeze, its recovery logged) and its state blocks written before any thread is suspended; lock-free formatters; the wait notes of mutexes, event flags and event queues; the present thread sampling the engine every vblank; with the prepared boot image present, the same checks on the real executable, read only)'
    'cfb-game-timing-tests'    = 'Timing tests above 30 FPS (the frame conversions ge and gt and the rate constants, the 60 FPS plan byte-identical to the approved one, every rate''s plan at 61, 90, 120, 144, 150, 165 and 240 with its thunks, constants, in-place encodings and jumps, unsupported rates refused, the 30 Hz lockstep at every rate, patch groups and overlap, script waits, held-direction repeat and native short release, puzzle-stage idle and queued states, native PBD dispatch and wait continuations, action thresholds, block move, stage timer and fall delay counters run natively at equal elapsed time, frame identity across fiber yield, counter wrap and a rounded engine clock, one hour of fixed and irregular 30 Hz action-clock inputs, multiplayer hold decisions, native fingerprints against the prepared USA executable and safe diagnostic reads)'
    'cfb-gameplay-probe-tests' = 'Gameplay probe, 30 Hz action loop, and headless native rendering tests (guest thunks and patch overlap, phase counts, authored puzzle phase intervals (push, pull, pull into a hang, hanging movement, climbing up) with skipped ticks rejected, block occupancy commit timing and player/block sync, puzzle cells wrapped as the native lookup, baseline format 4 and its gameplay identifier, native allocation and fences, isolated graphics encoding and restoration, render-list traversal, whole-batch rejection, and independent morph draw staging)'
    'cfb-render-lifetime-tests' = 'render lifetime tests (low video memory fallbacks, samplers kept until the GPU is done)'
    'cfb-shader-interface-tests' = 'shader interface tests (NVIDIA clip-distance emulation on both sides of the fragment inputs)'
    'cfb-pipeline-cache-tests' = 'pipeline cache tests (shaders and pipeline keys of earlier builds are stale and removed one by one)'
    'cfb-vertex-input-tests'   = 'vertex input tests without a GPU (simulated Intel, NVIDIA and AMD profiles, the one of bug report CFB-BL9NM4 included: input route, packed float decode, interpolation and the startup line; pipeline keys and descriptions from the same V#s, prepared pipelines refused after a V# change, damaged and mismatched cache entries refused, recompiled shaders, fault reports bounded, vertex commands and alternating draws)'
    'cfb-vertex-input-gpu-tests' = 'vertex input rendering tests, offscreen on this PC''s Vulkan GPU (dynamic and static input and the packed float decode drawing the same pixels; morphed, reused, interleaved and indexed vertices; a stale prepared pipeline refused; skipped without a Vulkan 1.3 device; an Intel profile on another GPU is a simulation)'
    'cfb-color-blend-tests'    = 'colour blending tests without a GPU (the scaled MIN and MAX blends of the PS4 by every source factor, target format and alpha rule; every other blend and the write masks unchanged; the shader variant they compile and the NaN rule of min and max)'
    'cfb-color-blend-gpu-tests' = 'colour blending rendering tests, offscreen on this PC''s Vulkan GPU (every pixel against the RGBA of the PS4''s blender for the game''s blends on RGBA16F, R11G11B10F, RGBA8, BGRA8 and sRGB; 1920x1080 and 1280x720 targets and both presented at 1920x1080; NaN operands; artwork with the translation on and off; without a Vulkan 1.3 device they are skipped)'
    'cfb-isa-tests'            = 'MOVBE and BMI1 emulation tests'
    'cfb-jaguar-recip-tests'   = 'Jaguar RSQRTPS/RCPPS tests on this processor (the correction rule and its zero cases; the Intel, Jaguar and unknown host checks; the 49 vector-math sites planned on a synthetic image, any changed instruction or relay padding refusing all of them; every patched window run against the original instructions with the rule applied, xmm results, rax, rcx, rdx, flags and the stack unchanged; the game''s normalize turning session 065''s pull direction into exactly -1.0, so the hang anchor moves one cell; the loader planning it after the render resolution and leaving the thunks read-only)'
    'cfb-videodec-tests'       = 'Videodec2 structure size and NV12 layout tests'
    'cfb-crash-tests'          = 'crash detection tests (the previous session is the log numbered one less, never chosen by file time; clean exit, native exception, device loss, GPU assertion, out of memory, runtime and startup failures and unknown endings from current and older logs; a minidump pairs only with its own log: name, folder, regular file, 120 s of the log, 32 B to 8 MiB, MDMP header and whole streams, header time, and a comment naming the process and the log; empty, malformed, truncated, oversized, stale, unrelated, similar, locked, in-progress and out-of-folder dumps refused; attachment only on request, hashed, rechecked and read back in 64 KiB chunks; a dump keeps its log number and rotates with its log; detection leaves every file as it was; startup stages in order, once, after their step, in headless child processes; synthetic dumps in an isolated temporary folder)'
    'cfb-launcher-render-tests' = 'launcher renderer and loop tests (Windows: Direct3D 11 first with d3d11.dll and dxgi.dll pinned before its window and renderer exist and never released by any teardown, then software; elsewhere SDL''s first working renderer then software; --launcher-renderer software opens software only and pins nothing; each attempt counts only after its window, renderer, Dear ImGui context, both backends, a synthetic texture upload, clear, draw and present, then the launcher''s own fonts, textures and pages and its real first frame (font atlas upload, clear, flushed draw, present, three presents at most) all worked; a failure at any of them, the synthetic frame passing and the real one failing included, releases only what that attempt opened (content before textures, context, renderer and window), once, keeps both modules pinned and opens software on a new window with the content loaded again; startup stages of a rejected attempt never reach the log and an accepted one writes each stage once; both failing leaves only SDL and no renderer claimed; request, attempt and selection lines; simulated VSync off so one limiter paces; 60 Hz deadlines for an hour with no drift under timer overshoot, fast, slow and blocking presents, short and long stalls without catch-up bursts, no busy wait; 60, 120, 144, 165, 240 and 360 Hz displays with blocking VSync presents, fast presents and software presents all capped at 60 without bursts or excessive rate reports; minimized: no frames, events every 30 ms, close and restore answered within one sleep, schedule restarted on restore, repeated transitions; telemetry: effective rate, build, submit, present and wait times, UI thread CPU read only per 5 s window, unavailable CPU, one present stall and one excessive rate report, no warnings from idle or minimized time, bounded lines; on a simulated clock with fake SDL calls)'
    'cfb-launcher-install-tests' = 'game installation through the real launcher on SDL''s dummy video driver: Install and Reinstall with both sources, the choosers cancelled and used, refused sources, folder and PKG installs, player data and originals unchanged'
    'cfb-launcher-ui-tests'    = 'launcher window tests (placement: saved window restored as saved on any display, negative coordinates included, rejected when its display is gone or it lies off the usable area with maximized and fullscreen kept, moved the least needed when its title bar cannot be reached and never otherwise, default 1280x720 centred in the primary''s usable area for taskbars on any side, fitted to small desktops, at 100, 150 and 225 percent with the minimum never above the window, the minimum updated on a display or scale change, display, placement and window lines with numbers only and bounded; startup: stages logged once each in order, skipped but never back, slow apart from failed, the renderer and each Dear ImGui part failing with nothing after it, the next launch naming where a launcher stopped and no hang note once shown or closed, no launcher watchdog thread, a game hang report keeping its log; first frame: drawn and presented while hidden, shown once only after a successful present, a failed present retried and recovered, a permanent failure logged with the renderer error, never shown, released once and sent down the window failure path, never shown for page screenshots, outside the frame cap and idle gate; idle: no frames while minimized or hidden after showing, page screenshots still drawn hidden and unpaced; Escape on real Dear ImGui and TRG: a bare or held Escape never quits, it cancels a key capture keeping the previous key, closes confirmations, dropdowns, the graphics dialog and text fields without quitting, never cancels an installation; Quit, Alt+F4 and the close button still quit; launcher without Vulkan: the Vulkan probe on a scripted system stops at the first failing step (loader, entry points, version query, old version, no driver, instance, enumeration, no usable card) with an explanation and no card names in the log; the probe answer file written by the probe process read back, cut, foreign and contradictory files refused; the probe process on a simulated clock answering, crashing, exiting without an answer, never ending (killed at 15 s, waited for at most one poll and the 1 s kill wait, even when it cannot be ended at once), cancelled while it hangs and unable to start, its result never read after a kill; the graphics card probe once after three complete frames and half a second, on a worker thread while frames go on, not on its own in software recovery mode or after a probe that crashed, hung or was cut short (on no start), the marker in a temporary folder kept for those, removed by an answer or a cancel, stale text ignored and removed; the saved card shown until a probe answers, a loading note only after 0.75 s, failed refreshes keeping the earlier list and the saved card, stale and repeated answers refused; closing during a probe that never ends cancelling it within a second and dropping its late result; Play waiting, drawing, for a probe in every mode, recovery and interrupted included, starting only after Vulkan was found usable and refused with the reason for missing Vulkan, an incompatible card, an old Vulkan, a crashed, hung or unstarted probe, then asking again on the next Play; sidebar on real Dear ImGui and TRG at 100, 150 and 225 percent: no scrollbar when every page fits, only the page list scrolls in a short window, the wheel scrolls what is under it, the current page brought into view on change and resize and the scroll left alone otherwise, clicks on scrolled rows, arrows, Tab and D-pad, badge and label inside their row before the scrollbar, nothing drawn outside the sidebar; the production page list (Play, Display, Graphics, Gameplay, Controls, Trophies, Bug Report, About) with every page''s icon at the scaled icon size inside its row before its label, rows shrinking before the list scrolls; page icons: one embedded SVG per page with its attribution, white, square and centred at 100, 150 and 225 percent, bad input drawing nothing; the header the launcher''s gradient with its art over it: the crop keeping the header''s shape without stretching and centred on its focus, faint under the title and full on the right, built at 100, 150 and 225 percent, drawn in strips within the software renderer''s limit, replaced rather than piled up on a size change, released with its renderer attempt and optional when the file is missing, shipped by the build and the package, with the title, version and author on top; the application icon in the executable''s resources with seven 32-bit frames and the launcher''s colours; the palette''s contrast (text, help, disabled text, accent text and white on the pink fills) and neutral surfaces; the Display, Graphics, Gameplay and Controls rows on the production settings file at 100, 125, 150 and 225 percent, the readouts moved to Gameplay with their keys and Frame rate its first row, its next choice saved and read by the video core: every control reached by Tab inside the page, pressed and bound to its setting, sharpening strength unreachable while sharpening is off, simulated controllers listed by name, model and virtual flag with Nintendo Controls, Keyboard Player and one assignment row per model (identical controllers grouped, assignments applied, forgotten and reset in cfb.ini as the game reads them), the mapping folder opened through a mocked call; saved and read back by the launcher and by the video core''s own reader; defaults, files from before these settings and invalid values agreeing on both sides; Reset keeping the window placement and the saves; controller bindings: the launcher''s table checked against the runtime''s CFB_PAD_MAP names and built-in layout, saved lines, Guide refused, a trigger kept only by its own L2 or R2, conflicts named, Reset leaving the keyboard alone, saved by the launcher and read by the runtime''s loader; the capture ignoring the button that opened it until released, a one-frame glitch, Guide and a half-pulled trigger, any connected controller, Escape and a lost controller ending it; the launcher clearing controller input while a binding waits and closing gamepads before SDL; the Play title''s middle dot as UTF-8 and every launcher, runtime, test, tool, patch and documentation text valid UTF-8 without double-encoded characters; the Bindings, Play and About rows of the production layout at 100, 150 and 225 percent: every binding row reached and opening its capture, the waiting row cancelling, every Play action reached through mocked calls, About reached by the keyboard and never pressed)'
    'cfb-download-tests'       = 'download tests on scripted loopback servers (finite default limits, zero or negative limits refused before any request, explicit metadata and checksum limits; connection, receive and total timeouts, a slow but steady body; Content-Length exact, missing, chunked, short, cut chunked, invalid, conflicting and beside a transfer coding; size limits while receiving; 408, 429, 500, 502, 503 and 504 and dropped or cut connections retried at most max_retries times with doubling waits, recovery, exhaustion, Retry-After up to the caller''s bound and a longer one ending the retries, cancellation during the wait, one total deadline across attempts and redirects, no retry after final statuses, TLS, size, framing, address, redirect, file or verification failures; cancel while connecting, waiting, receiving and before the file is published; a private exclusive .part emptied between attempts, the previous file kept after failure, exhausted retries, cancellation, a rejected verification, a locked destination and a full disk, another program''s .part untouched, empty, dot and missing-folder destinations and junctions refused; one writer per destination in any process, a second refused at once with no request, a later one replacing the file, stale and linked lock files, different destinations side by side; redirects relative, rooted, chained, limited, looping, to unsupported schemes, malformed or not allowed, HTTPS to HTTP refused, caller headers and cookies kept from other ports and hosts; one bounded log line per request or retry with host, status, bytes, redirects, time and reason, never the path, query, headers or credentials; files only in a temporary folder outside the repository)'
    'cfb-update-tests'         = 'self-update tests (the production configuration: repository, releases endpoint, asset and checksum names of tools\package.ps1, CFB_PORT_VERSION as the one version source, restart arguments, required files, development build and repository protection, a missing helper; semantic versions, release JSON, drafts and prereleases, asset selection, SHA-256, trusted addresses without dot segments, UTF-8 paths in checksum errors, cloud reparse points not taken for links; ZIP extraction with path traversal, absolute, protected, duplicate, link and unsafe entries, junctions planted in the staging folder and files already there refused; every player-data location protected, settings beside the program, data formats and the program''s own temporary copies included; jobs, manifests and rollback; a synthetic 0.1.1 package installed over a 0.1.0 installation with every player-data file compared before and after, and a failed one rolled back; junctions inside and as the installation refused; staging and backup folders only inside the temporary folder; a workspace name no other updater sweeps, only expired workspaces of this program removed, a stop request ending the scan, foreign, unmarked, escaping and linked folders refused; on Linux the AppImage swap and its journal; no network, files only in its own temporary folder outside the repository)'
    'cfb-update-network-tests' = 'self-update network tests on a scripted loopback server with the production controller (no published release (404) taken as up to date without an error or a repeat, 403 and 500 still failures; a quiet start-up check for 504, dropped, unreadable and unreachable releases and a missing package; current, older, newer, draft and prerelease releases; 504, dropped and stalled metadata, checksum and package requests that exhaust the automatic retries and succeed on a requested one, passing faults recovered unseen, no repeat of a 404, cancellation while waiting to repeat, size limits, redirects including a loop and the redirect limit, a changed package refused by SHA-256, an invalid ZIP, a package missing required files, unsafe and protected entries (settings beside the program included) refused, cancellation and a clean retry, the production address policy; the stale workspace cleanup off the caller''s thread, a slow or throwing one never delaying or ending the controller, nothing removed after it is destroyed; on Windows the job, manifest and workspace the controller makes installed by the production trg-updater.exe, with the restart, a locked file rolled back and every player-data file unchanged; files only in its own temporary folder; no network beyond 127.0.0.1)'
    'cfb-update-helper-tests'  = 'self-update helper tests (the production trg-updater.exe against isolated installations: a synthetic 0.1.0 to 0.1.1 update replacing the launcher and the helper itself with every player-data file compared before and after; a locked file rolling everything back and restarting the previous launcher; protected, escaping, absolute, launcher-less and outside-restart jobs refused, the program outside the installation never started; the DLL search limited to System32 before anything else, and the current directory left out of the program''s search; a second helper for the same installation refused; restart arguments, a clean child environment and the isolated temporary folder it inherits checked with a headless marker program instead of the launcher)'
    'cfb-report-tests'         = 'Bug Report tests (the privacy filter: user and computer names, profile, install and private folders, network paths, passwords, tokens, receipts, PKG passcodes, URL credentials and query values, e-mail and IP addresses out, while hashes, NIDs, RVAs, modules, GPU, crash and stack lines and the diagnostics block stay byte for byte; the bounded log: start and end on whole lines with omission lines, an unsupported-build block kept whole, or its beginning, summary and end, metadata-only blocks; logs listed with the running one first, crashes, roles and diagnostics; the package, its preview and its request built from the same fields, a fresh request id per report, a missing log never replaced; crash dumps attached by default only when the Lote 4 checks pass, refused for missing, other-process, truncated, oversized, corrupt, misnamed, stale, linked and changed files; My reports saved atomically and readable only by its user, damaged files set aside without overwriting earlier copies, replies and updates per report across restarts, test answers per request, unavailable reports kept; the client on a scripted transport: missing endpoint, refusals, limits, timeouts and lost answers repeated once with the same request, wrong services and protocols, cancellation, feedback outcomes, three dump attempts at most, no receipt in any log line; the service identity asked first with nothing private, another game''s service, an unsupported protocol, a redirect, an unreachable or non-TLS server and http outside test loopback all refused before any report, receipt, answer or dump leaves, the identity kept per exact origin and dropped when the service answers as something else; approved requests kept before sending in a file only the user can open, never with the original log, forged and damaged entries refused, expiry, renewal and the submission lock; TRG''s HTTPS POST on loopback: body, content type, no redirect, retries only when asked, cancellation, the configured origin only; the launcher against the report Worker run by Node on loopback: a report stored as previewed, a lost answer giving back the same report, status, messages, player tests and feedback through the dashboard API, 64 KiB chunks after acceptance, an interrupted upload resumed from the stored offset, a retry after a restart, a changed dump refused, wrong receipts refused, deletion seen as no longer available; a report taken while its answers were lost recovered after a restart with the same request and no second report, its receipt and request id in no log or admin answer, other contents under the request id refused, two launchers recovering at once sending once, a report deleted after its answer was lost refused for good without its receipt)'
    'cfb-report-page-tests'    = 'Bug Report page tests on real Dear ImGui and TRG without a window (logs listed in the background, the diagnostics log selected for an unsupported build, one Send report press sending exactly the package the optional preview shows, a change while it is prepared stopping that send, late previews of a changed draft dropped, one request at a time, results collected on another page, the dump announced and uploaded only after acceptance and never when unticked, failures keeping the text, log and request id, one refresh at a time with the list kept, replies cleared per report and kept across restarts, first test answer final, a fresh form for a new report, shutdown cancelling within a second, nothing sent without a report service, 100, 150 and 225 percent with keyboard and controller navigation; a report whose answers were lost recovered on the next start without a second report, an accepted report kept with its receipt when My reports cannot be saved and moved there on the next start, an expired request never sent again by itself, another game''s service refused before anything private is sent, a report deleted while unconfirmed dropped from recovery for good)'
    'cfb-trophy-tests'         = 'trophy tests on synthetic packs in an isolated temporary folder (TRP archives: headers, entries, icons, encrypted lists, a wrong or missing key; trophy lists and their texts, regions and missing data; the key entered, imported from shadPS4 files, replaced and removed, never embedded in the sources; the store saved atomically per user, damaged and foreign files set aside, reinstalls keeping earned trophies; the service the sceNpTrophy imports call: contexts, handles, registration, unlocks once, invalid ids, the platinum after every other trophy, hidden trophies, the unlock state read back after a restart; the 56-trophy layout of the supported build; the launcher page content, progress and grades; the Trophies page before Bug Report; in-game notices: one per trophy earned and none for a repeat, the platinum after the trophy that completes the set, a generic notice without name or grade when the list cannot be read, the runtime handing each to the video core on the unlocking thread; with Trophy notifications off nothing handed on or queued while trophies still unlock and count, the overlay returning before it starts its decoder; their timing, order and bounded queue on a synthetic clock, their place inside the picture at 75 to 225 percent and 360p to 4K, icons decoded on a thread of their own with missing, bad and oversized ones left out, posts from several threads, stopping with work pending; the overlay uploading the icon in its own frame without waiting on the queue, freeing it after the GPU and at renderer teardown, never taking input or a window, nothing shown with Trophy notifications off and no trophy key reaching the video core)'
    'cfb-game-patch-tests'     = 'game patch tests on a synthetic image of the supported executable''s sites (render resolution: Native changing nothing, 480p, 720p, 1440p, 1800p and 4K changing only the render size, the reflection target, the 2D layer''s screen (size getters answering 1920x1080, the frame''s half size, the target-bind screen size jumping to the UI canvas routine) and, above Native, the GPU heap by 248, 564 and 950 MiB in 2 MiB steps with overflow and invalid sizes refused, every changed byte a planned one; every fingerprint, original value, string, call target, heap reader, loaded constant, globals address and uniqueness check refusing the whole preset with nothing written, a second copy of the getters or the screen size refused; another build, a cut image and a missing canvas routine refused; UI canvas at all six presets through the game''s 2D shader: logos centred, full-screen layers, panels and fades covering the target, right-aligned text, subtitles, cursors beside their items and movie rectangles in their Native places, other targets (half, quarter, fixed, 1x1) in their own pixels, the pixel shaders'' screen size and reciprocal the real target''s, nothing changed when off or given an invalid size, each target size logged once and at most 16; every locator of the three features found once at its site; Frame timing: the start-up 30 FPS request, the engine''s default, the per-frame flip rate request, the setter (30 -> flip rate 1) and its import stub, and the game process step checked read-only on the image, each verified instruction, another framework, a second copy, another build and a cut image refusing it, and every Render resolution preset with Skip Intro on or off leaving it intact; Frame rates above 30 FPS: flip rate 0 (the setter compares with 31) as the only changed byte, 15 still asking for 2, a patched or changed timing refusing it, merged with every Render resolution preset and Skip Intro within the set''s capacity, a relocation over its byte refused and one beside it accepted; the loader planning it only when chosen, with nothing started after the set was written; Skip Intro: both logo calls and the opening movie call changed, the attract movie call and the title sequence after the movie kept, each verified instruction refusing the change; Remove Cutscene Borders: the bars and the fade area changed together or not at all, every verified byte refusing both, planned with every Render resolution and frame rate, off by default and for older settings files; change sets written whole or not at all, inside the image, on their original bytes, never overlapping, merged without overlap, refused when a relocation writes over one byte of them; render_resolution, skip_intro, trophy_notifications and frame_rate (every choice, invalid and older values, CRLF, Reset; the loader''s label) saved, validated, read by the loader and reset in an isolated temporary folder; the Gameplay page''s first row Frame rate with the earlier rows in their order; the game start naming the Frame rate and checking the timing before any patch is written; the loader planning on the image as read with the relocation targets, growing direct memory before the pool, applying after relocations and before the TCB rewrite, starting the UI canvas only after a successful apply and falling back to the game as made with the retail direct memory size; the title readout the game''s own picture size and the presented rate beside the game''s only when they differ)'
    'cfb-savedata-tests'       ='save data tests (the modes the game passes, failure logs, commit and recovery at every interrupted step, failed swaps that keep the last copy, autosave cycles, read-only, concurrent, regions, reinstall)'
    'cfb-save-progress-tests'  = 'save progress tests (the save and file runtime together on synthetic saves of both regions: Story kept through Babel, Rapunzel and Colosseum saves and restarts, saves that would lose progress refused, failed writes and metadata, a folder in use, every interrupted step, incomplete files, saves of 0.1.1)'
    'cfb-addcont-tests'        = 'built-in DLC content tests (the production runtime_content.c called as the game calls it: nothing listed or mounted while Enable DLC Content is off; on, the six labels of the game''s DLC.bin listed as installed, each mounted on its own /addcont<N> whose marker exists only in memory, and unmounted; unknown, unterminated and repeated mounts refused; no files, save data or host mounts)'
    'cfb-build-compat-tests'   = 'build compatibility tests on real boot images when present (build\image of each installed build and CFB_COMPAT_IMAGES): the same mapping, relocations and imports as the family''s reference, every Render resolution, Skip Intro, Remove Cutscene Borders, 30 FPS timing, the frame rates above 30 FPS, the 30 Hz action thunk, the gameplay and engine probes planned identically and on no byte the builds differ in; a changed site refused)'
    'cfb-exit-game-tests'      = 'Exit Game tests (the main menu''s sixth row: the verified sites on a synthetic image and on the real boot image when present, the table and counts planned as one set with the three loads and six row counts, the five language descriptions in the message resources, the new table in the data segment''s page tail, every verified byte of the menu code, table rows, handlers, messages and free tail refusing all of it when changed, other executables and cut images refused, relocations over a change or the table refused, descriptions that do not fit refused, the original five rows and their order kept, the sixth row''s handler asking the window once however often it is confirmed, the online menu hook recognising the main menu with five rows and with six, the window''s close request waiting up to five seconds for mounted save data and never closing twice; the label composed from the English atlas and, in French, Italian, German and Spanish, from that language''s own atlas (checked inside the slot''s rows, different for every language, refused for a missing or blank atlas), set in the slot of every language''s title scene model, read only, refused for a changed file, a non-empty slot or another atlas; the loader entry registering one overlay with the prepared game and none otherwise; the loader, the window and the online hook wired in order; no new way to end the process)'
    'cfb-no-clothes-tests'     = 'No Clothes tests (the geometry reader slot on a synthetic image of the supported executable''s sites and on the real boot image when present: every checked byte and both relocated table slots refusing the install with nothing written, only the reader slot changed and put back by the uninstall, other and unknown builds refused; the identified clothing and outline parts by material, vertex count and attributes, other names, counts and attributes kept; the engine''s hidden flag set only on identified geometries loaded while on, every other flag and geometry unchanged; default off, online lock; the setting''s default, validation and Online Play; the launcher row, model overlay, pt-BR text and debug scene list panel and hook wired, with no old toggle hotkey)'
    'cfb-file-overlay-tests'   = 'file overlay tests (an archive served with byte ranges replaced and grown past its end: read, pread, partial reads across every patch edge, seeks from the start, the position and the end, fstat and stat sizes, another spelling of the path, concurrent readers, patches outside the length and a second overlay refused, dropping overlays restoring the plain file, each labelled patch named once when first read, the file on disk never written)'
    'cfb-controller-prompts-tests' = 'controller prompt tests (the Controller prompts setting: default Automatic, saved and read back, older files and invalid values falling back to Automatic, bindings kept; Automatic choosing Xbox art for Xbox, generic and no controllers and PlayStation art for DualShock and DualSense, Xbox and PlayStation always obeyed; the text language of each archive entry; BC3 blocks with exact transparent and opaque alpha, regions re-encoding only the blocks they touch; CPK archives with an encrypted header, CRILAYLA entries, entries replaced past the end with the table of contents rewritten, truncated archives and corrupt streams refused; PAC and APK members, ZZZ1 round trips and limits, APK members moved; the Xbox set applied to sheets, messages and nested PAC and APK members, the original untouched, and refused whole for a wrong fingerprint, a different word, an area outside the texture, a missing texture, member, entry or archive; malformed and truncated sets refused; the game process''s C entry linked with the runtime file system as in the game, PlayStation prompts and every fallback registering no overlay; the embedded set covering both Options category labels (LB and RB), the event and movie pause sheet in English and the four other languages, the phone''s and bar''s face buttons and the unhighlighted Q&A and bar button names in every language; with the prepared game present, the embedded set verified on the real archives for every text language, read only)'
    'cfb-localization-tests'       = 'Brazilian Portuguese (pt-BR) localization tests (text_language pt-BR persistence and English native base, all five existing languages preserved, launcher/online UI text table UTF-8 and %s interpolation, source coverage of every launcher, shared TRG and in-game overlay text reaching a translated draw call and no text or variable drawn around the translator, every state of the launcher view models (connection status for all 3072 test results and links, tested and updated times with singular and plural, dates as dd/mm/yyyy, report statuses, session kinds, send outcomes, crash terminations, monitor and window size labels) holding no English after translation, glossary and placeholder checks of every row, embedded pt-BR catalog parsing, BMD/BF/EX2B/NetworkMessage/MailData rebuilds with accents and overflow rejection, SHA-256 fallback, page ends and multi-line pages of every rebuilt BMD/BF/PAC/EX2B/NetworkMessage resource read as the game reads them (the Config crash: a rebuild without the {D821} that ends a page), selection entries, relocation tables and BF word 4 checked against the originals for all 60 resources, merged pt-BR + Xbox controller prompts in one overlay per archive, Sair do jogo Exit Game and piano menu artwork, the title screen''s Portuguese press-any-button and copyright texture with all three mip levels replaced in the production-built resource in the same Model.cpk overlay and all 39 menu descriptions fitting their slots, on real archives read only)'
    'cfb-rapunzel-font-tests'      = 'pt-BR Rapunzel font tests (the glyph table, the text that preloads every glyph when Rapunzel opens and the font setup verified on a synthetic image and, when present, on the real executable, another build, a cut image, a changed site and a second apply refused with nothing written; the accented letters composed from the real sheet by the production build: header, size and every other block unchanged, each letter''s ink inside its cell and its advance, every mark above or below its letter, every preload and pt-BR Rapunzel code unit resolving to a glyph, and without the painted sheet the base letters resolving on the original table; previews of the sheet and sample lines, read only)'
    'cfb-native-text-tests'        = 'pt-BR executable string tests (strings written in place or to the pool with their pointer and lea references on a synthetic image; another build, another English string or encoding, a missing or wrong reference, a string too long without a reference, not UTF-8 or outside the BMP, a bad header and a full pool refused with nothing written; the embedded table''s fixed captions; when present, the real executable mapped by the boot image builder and relocated: every row finds its English string and shows its Portuguese one and nothing else changes, read only)'
    'cfb-movie-subtitles-tests'    = 'pt-BR movie subtitle tests (the English cue table''s text slots pointed at Portuguese rows on a synthetic image; another build, a cut image, a changed code site, row, cue or language pointer, an unrelocated image, another table header, no usable row and a second apply refused with nothing written; table lines too long, over three lines, not UTF-8 or outside the BMP, duplicate or for other English text left out; when present, the real executable mapped by the boot image builder and relocated: all 931 rows the cues reach resolve to their Portuguese rows, only those slots change, the rows untouched, and font/Catherine.ttf draws every character of the table, read only)'
    'cfb-movie-overlay-tests'      = 'pt-BR movie picture text tests (movie names matched in any case and folder, the head CRC of a file, every table rectangle erasing English-looking pixels of a synthetic picture with nothing outside it changed; with the prepared game, every covered movie verified by size and CRC, decoded chunk by chunk by the port''s Videodec2 and painted through the runtime observers: no pixel outside the rectangles changed, the English inside them replaced, every rectangle used, and the per-frame cost reported; read only)'
    'cfb-artwork-text-tests'       = 'pt-BR baked-text artwork tests (the embedded recipes parse, five verified sources each, no 1P/2P/J1/J2 indicators, nothing for Model.cpk; when present, every recipe''s resource taken from the real pt-BR installation''s patch bytes: dimensions, format, mip levels, headers and sprite tables unchanged, blocks outside the labels untouched and no new ink outside a sprite rectangle at any level, the English lettering replaced, the same labels with the Xbox prompts merged; previews of every edited texture and label, read only)'
    'cfb-log-tests'                = 'Windows log tests (closed standard streams, raw writes, direct log writes)'
    'cfb-online-hle-tests'         = 'online HLE tests (Matching2 A requests and events, a casual room hosted and joined, Ranked Match with the game''s own room attributes and the exact tier and mode predicates from its logs, a room found, joined and started, a casual room''s tier sentinel and a higher tier left out until the bound widens, a kept P2P socket replaced by the next session and bidirectional datagrams there, Ranked and Casual invitations before matchmaking and while waiting with the logical intent following temporary rooms, the highlighted native mode overriding an obsolete room, automatic joining from the main menu into the invited Casual room with the Invite Friend shortcut hidden from acceptance through Character and Stage Select, the invited guest''s native Make joining the intended room directly with no temporary room or public search, a Friend Match host inviting from its room and the guest joining it, a Friend Match invitation accepted from the Online menu with the guest''s native Make joining the inviter, no Invite Friend for a Friend Match guest or a connected opponent, busy presence to other friends, and restoration only after the invitation ends, safe-menu availability and blocked gameplay, repeated Ranked create/leave/search cycles, a room held from another mode released before the next create, the mode labels of ranked, casual and friend rooms, two seats and a full room, other gameplay rates and DLC settings kept apart, signaling to per-member addresses, 1600-byte datagrams both ways with MSG_PEEK, member data updates, match statistics from the game''s own result boards: no match from an unused room, board 505 and native battle rounds, casual completion from five and two rounds, ranked completion from 600-610 with ranking writes/reads, the client following an active Ranked result until the lobby reports completed, pagination, friends and empty boards, a normal departure keeping completed rounds, a disconnect abandoning without erasing them, Leave Room answered without a peer result, malformed calls, an unreachable lobby, shutdown)'
}

# Everything started from here works below one temporary folder of this run; the caller's variables come back at the end.
$runTemporary = New-TestTempDirectory 'cfb-test' $script:RepoRoot
$callerTemporary = @{ TMP = $env:TMP; TEMP = $env:TEMP; TMPDIR = $env:TMPDIR }
try {
foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') { Set-Item -LiteralPath "Env:$variable" -Value $runTemporary.Path }
$focused =@(if ($GameplayProbe) { 'GameplayProbe' }; if ($Updater) { 'Updater' }; if ($BugReport) { 'BugReport' }; if ($Localization) { 'Localization' }; if ($Gpu) { 'Gpu' }; if ($Packaging) { 'Packaging' }; if ($Controllers) { 'Controllers' }; if ($NoClothes) { 'NoClothes' }; if ($Install) { 'Install' }; if ($Rapunzel) { 'Rapunzel' }; if ($Cutscenes) { 'Cutscenes' }; if ($SaveData) { 'SaveData' }; if ($Parity) { 'Parity' })
if ($focused.Count -and ($All -or $HighRefresh -or $Unicorn -or $TimingValidation)) { Stop-Tool "-$($focused -join ' and -') cannot be combined with -All, -HighRefresh, -Unicorn or -TimingValidation." }
if ($All -and ($HighRefresh -or $Unicorn -or $TimingValidation)) { Stop-Tool '-All already includes -HighRefresh, -Unicorn and -TimingValidation.' }
# Inside a run a failing helper throws, so it is recorded and the other steps still run.
function Stop-Tool([string]$Text) { throw [System.InvalidOperationException]::new($Text) }

if ($focused.Count) {
    $plan = Get-FocusedPlan $focused
    $needsRoot = $plan.NeedsPreparedImage -and -not (Get-PreparedGameRoot)
    Start-Validation "Focused tests: $($focused -join ', ')" @('Build', 'Standard tests') (2 + $plan.Scripts.Count + $plan.Suites.Count + [int][bool]$needsRoot + [int][bool]($Rapunzel -or $Parity) + [int][bool]($Cutscenes -or $Parity) + [int][bool]($SaveData -or $Parity) + 2 * [int][bool]$Parity) $showVerbose
    $code = 1
    Invoke-FocusedTests $focused $Jobs $buildDir (Get-ValidationFocusedHooks) 6>&1 | ForEach-Object {
        if ($_ -is [System.Management.Automation.InformationRecord]) { Add-ValidationStageLine 'Standard tests' "$_" } else { $code = [int]$_ }
    }
    if ($needsRoot) { Add-ValidationSkip 'prepared game image' 'Standard tests' 'blocked' 'game\prepared\CUSA14836-1.00\data\Base.cpk is missing: the real-image checks did NOT execute' }
    Add-ValidationBlockedPlan $plan
    if ($Rapunzel -or $Parity) {
        if (Get-ValidationResult 'build-tests') { Invoke-UnicornRapunzelStep }
        else { Add-ValidationSkip 'unicorn_rapunzel_font' 'Standard tests' 'blocked' 'a prerequisite failed (see validation.log)' }
    }
    if ($Cutscenes -or $Parity) {
        if (Get-ValidationResult 'build-tests') { Invoke-UnicornCutsceneStep }
        else { Add-ValidationSkip 'unicorn_cutscene_borders' 'Standard tests' 'blocked' 'a prerequisite failed (see validation.log)' }
    }
    if ($SaveData -or $Parity) {
        if (Get-ValidationResult 'build-tests') { Invoke-UnicornSaveStep }
        else { Add-ValidationSkip 'unicorn_save_progress' 'Standard tests' 'blocked' 'a prerequisite failed (see validation.log)' }
    }
    if ($Parity) { Invoke-ParityStep }
    $script:Validation.StageCodes['Standard tests'] = $code
    exit (Complete-Validation)
}

if ($Unicorn -or $TimingValidation) {
    $targets = @(if ($Unicorn) { 'cfb-gameplay-probe-tests', 'cfb-import-registry-tests', 'cfb-rapunzel-font-tests', 'cfb-game-patch-tests', 'cfb-save-progress-tests' }
        if ($TimingValidation) { 'cfb-gameplay-probe-tests', 'cfb-game-timing-tests', 'cfb-frame-pacing-tests', 'cfb-present-tests' }) | Select-Object -Unique
    $suites = @(if ($TimingValidation) { 'cfb-gameplay-probe-tests', 'cfb-game-timing-tests', 'cfb-frame-pacing-tests', 'cfb-present-tests' })
    $total = 2 + $suites.Count + $(if ($Unicorn) { 5 } else { 0 }) + $(if ($TimingValidation) { 2 } else { 0 })
    Start-Validation 'Timing validation' @('Build', 'Standard tests') $total $showVerbose
    $prepared = Invoke-ValidationBlock 'dependencies' 'Build' $prepareBuild
    if ($prepared) { $null = Invoke-ValidationBuild 'build-tests' 'Build' $buildDir $buildJobs $targets }
    else { Add-ValidationSkip 'build-tests' 'Build' 'blocked' 'dependencies or configuration failed'; $script:ValidationStale = @($targets) }
    if ($Unicorn) {
        Invoke-UnicornStep 'unicorn_gameplay_probe' 'unicorn_gameplay_probe.py' 'cfb-gameplay-probe-tests' 600
        Invoke-UnicornStep 'unicorn_msg_dialog' 'unicorn_msg_dialog.py' 'cfb-import-registry-tests' 120
        Invoke-UnicornRapunzelStep
        Invoke-UnicornCutsceneStep
        Invoke-UnicornSaveStep
    }
    foreach ($name in $suites) { Invoke-SuiteStep $name }
    if ($TimingValidation) {
        Invoke-PythonStep 'timing_baseline_import' 'Standard tests' (Get-Python) @((Join-Path $script:RepoRoot 'scripts\timing_baseline_import.py'), '--self-test') 120
        Invoke-PythonStep 'puzzle_capture' 'Standard tests' (Get-Python) @((Join-Path $script:RepoRoot 'scripts\puzzle_capture.py'), '--self-test') 120
    }
    exit (Complete-Validation)
}

if ($HighRefresh) {
    Start-Validation 'High refresh validation' @('Build', 'Standard tests', 'HighRefresh') (3 + $script:HrNativeTests.Count + 3) $showVerbose
    Invoke-ScriptStep 'high_refresh_script_tests.ps1' 'Standard tests'
    $prepared = Invoke-ValidationBlock 'dependencies' 'Build' $prepareBuild
    if ($prepared) { $null = Invoke-ValidationBuild 'build-tests' 'Build' $buildDir $Jobs $script:HrTargets }
    else { Add-ValidationSkip 'build-tests' 'Build' 'blocked' 'dependencies or configuration failed'; $script:ValidationStale = @($script:HrTargets) }
    Invoke-ValidationHighRefresh $buildDir $Jobs
    exit (Complete-Validation)
}

$scripts = 'worker_script_tests.ps1', 'high_refresh_script_tests.ps1', 'build_script_tests.ps1', 'online_instance_tests.ps1',
    'online_endpoint_config_tests.ps1', 'release_check_tests.ps1', 'test_process_tests.ps1', 'focused_test_modes_tests.ps1',
    'validation_tests.ps1', 'ffmpeg_config_tests.ps1', 'dependency_prep_tests.ps1'
$suites = @($tests.Keys)
# Besides the scripts and suites: preparation, test build, FFmpeg check, Worker tests, Worker dry run, patch workflow,
# the Unicorn MsgDialog, Rapunzel font, cutscene border and save progress checks, the session log self-test, the three high refresh runs, the parity report tests and the parity matrix.
$total = $scripts.Count + $suites.Count + 16 + [int][bool]$All
Start-Validation $(if ($All) { 'Full validation' } else { 'Tests' }) @('Build', 'Standard tests', 'HighRefresh') $total $showVerbose
$prepared = Invoke-ValidationBlock 'dependencies' 'Build' $prepareBuild
if ($All) {
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:RepoRoot 'tools\build.ps1'))
    if ($buildJobs) { $arguments += @('-Jobs', "$buildJobs") }
    $null = Invoke-ValidationStep 'build-game' 'Build' $pwsh $arguments $script:ValidationBuildSeconds @{ SharedTemporary = $true; Environment = @{ CFB_VALIDATION_SESSION = '1' } }
}

$workerDir = Join-Path $script:RepoRoot 'server\online'
$node = $null
$nodeProblem = ''
try { $node = Get-TestNode; $env:CFB_NODE = $node.Source } catch { $nodeProblem = $_.Exception.Message }
if ($node) {
    $files = @(Get-ChildItem -LiteralPath (Join-Path $workerDir 'test') -Recurse -Filter '*.test.js' | ForEach-Object { $_.FullName })
    $null = Invoke-ValidationStep 'cfb Worker tests' 'Standard tests' $node.Source (@('--test') + $files) 900 @{ Directory = $workerDir }
} else { Add-ValidationSkip 'cfb Worker tests' 'Standard tests' 'blocked' $nodeProblem }
foreach ($name in $scripts) { Invoke-ScriptStep $name 'Standard tests' }

# The real dry run only with a Wrangler already installed: the tests never download one.
$env:WRANGLER_SEND_METRICS = 'false'
Push-Location -LiteralPath $workerDir
$preference = $ErrorActionPreference
try {
    $ErrorActionPreference = 'Continue'
    $null = & npx --no-install wrangler --version 2>&1
    $wranglerHere = $LASTEXITCODE -eq 0
} catch {
    $wranglerHere = $false
} finally {
    $ErrorActionPreference = $preference
    Pop-Location
}
if ($wranglerHere) {
    $null = Invoke-ValidationStep 'worker dry run' 'Standard tests' $pwsh @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:RepoRoot 'tools\worker.ps1'), '-DryRun') 300
    $cache = [IO.Path]::GetFullPath((Join-Path $workerDir '.wrangler'))
    if ($cache -eq [IO.Path]::GetFullPath((Join-Path $script:RepoRoot 'server\online\.wrangler')) -and (Test-Path -LiteralPath $cache)) {
        Remove-Item -LiteralPath $cache -Recurse -Force
    }
} else {
    Add-ValidationSkip 'worker dry run' 'Standard tests' 'skipped' 'Wrangler is not installed on this PC (npm install -g wrangler)'
}
$null = Invoke-ValidationStep 'patch workflow tests' 'Standard tests' 'cmake' @("-DCFB_TEST_DIR=$((Join-Path $buildDir 'patch-workflow-tests').Replace('\', '/'))", '-P', (Join-Path $script:RepoRoot 'tests\patch_workflow_tests.cmake')) 300

if ($prepared) { $null = Invoke-ValidationBuild 'build-tests' 'Build' $buildDir $buildJobs $suites }
else { Add-ValidationSkip 'build-tests' 'Build' 'blocked' 'dependencies or configuration failed'; $script:ValidationStale = @($suites) }
# avcodec-62.dll is also the name of MSYS2's GPL FFmpeg on PATH: the tests must find the LGPL build beside them first.
$lgpl = $prepared -and (Invoke-ValidationBlock 'ffmpeg-check' 'Build' {
    $ffmpegPrefix = $script:dependencies.FFmpegPrefix
    if (-not (Select-String -LiteralPath (Join-Path $buildDir 'CMakeCache.txt') -SimpleMatch "CFB_FFMPEG_PREFIX:PATH=$($ffmpegPrefix.Replace('\', '/'))" -Quiet)) {
        Stop-Tool 'The build is not configured with the LGPL FFmpeg of gpu\ffmpeg.txt'
    }
    Install-FFmpegRuntime $ffmpegPrefix (Join-Path $buildDir 'bin')
    foreach ($library in 'avcodec', 'avutil', 'swscale') {
        $dll = @(Get-ChildItem -LiteralPath (Join-Path $buildDir 'bin') -Filter "$library-*.dll" -File)
        if ($dll.Count -ne 1 -or -not (Test-LgplFFmpegDll $dll[0].FullName)) { Stop-Tool "bin holds no single LGPL $library DLL" }
    }
})
if (-not $prepared) { Add-ValidationSkip 'ffmpeg-check' 'Build' 'blocked' 'dependencies or configuration failed' }
$unusable = if ($lgpl) { '' } else { 'the build preparation or the LGPL FFmpeg check failed' }

$root = Get-PreparedGameRoot
if ($root) { $env:CFB_GAME_ROOT = $root }
foreach ($name in $suites) {
    if ($name -in 'cfb-log-tests', 'cfb-online-hle-tests') { continue }
    Invoke-SuiteStep $name $(if ($name -like 'cfb-report*' -and -not $node) { $nodeProblem } else { $unusable })
}
if ($unusable) { foreach ($name in 'unicorn_msg_dialog', 'unicorn_rapunzel_font', 'unicorn_cutscene_borders', 'unicorn_save_progress') { Add-ValidationSkip $name 'Standard tests' 'blocked' $unusable } }
else {
    Invoke-UnicornStep 'unicorn_msg_dialog' 'unicorn_msg_dialog.py' 'cfb-import-registry-tests' 120
    Invoke-UnicornRapunzelStep
    Invoke-UnicornCutsceneStep
    Invoke-UnicornSaveStep
}
Invoke-PythonStep 'puzzle_capture' 'Standard tests' (Get-Python) @((Join-Path $script:RepoRoot 'scripts\puzzle_capture.py'), '--self-test') 120
# The GUI-subsystem executable starts with closed standard streams; its log must still be written.
Invoke-SuiteStep 'cfb-log-tests' $unusable
# The game's online entry points against a development lobby on a free loopback port, stopped whatever happens.
if ($unusable -or -not $node) { Invoke-SuiteStep 'cfb-online-hle-tests' $(if ($unusable) { $unusable } else { $nodeProblem }) }
else {
    $probe = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
    $probe.Start()
    $lobbyPort = $probe.LocalEndpoint.Port
    $probe.Stop()
    $suiteLogs = Join-Path $script:Validation.Directory 'suites'
    $lobby = Start-Process -FilePath $node.Source -ArgumentList @((Join-Path $workerDir 'local\server.js'), '--host', '127.0.0.1', '--port', "$lobbyPort", '--db', ':memory:') -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $suiteLogs 'lobby.log') -RedirectStandardError (Join-Path $suiteLogs 'lobby-errors.log')
    try {
        Start-Sleep -Milliseconds 1500
        Invoke-SuiteStep 'cfb-online-hle-tests' '' @{ Environment = @{ CFB_TEST_LOBBY = "ws://127.0.0.1:$lobbyPort/" } }
    } finally {
        if (-not $lobby.HasExited) { Stop-Process -Id $lobby.Id -Force }
    }
}
Invoke-ValidationHighRefresh $buildDir $Jobs
Invoke-ParityStep
exit (Complete-Validation)
} finally {
    if ($script:Validation -and -not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
    foreach ($variable in $callerTemporary.Keys) {
        if ($null -eq $callerTemporary[$variable]) { Remove-Item -LiteralPath "Env:$variable" -ErrorAction SilentlyContinue }
        else { Set-Item -LiteralPath "Env:$variable" -Value $callerTemporary[$variable] }
    }
    Remove-RunTemporaryFolder $runTemporary
}
