<#
.SYNOPSIS
  Builds and runs the focused tests: the game profile and the package identity, the settings file, the keyboard
  bindings, the cursor visibility rules, the gamepad mappings and unmapped joystick log on virtual joysticks, the window fit, the GPU tile layouts, the GPU device-lost handling, the
  swapchain policy and vblank clock, the low video memory fallbacks and sampler lifetime, the shader stage interface,
  the pipeline cache invalidation, the runtime locks, thread cancellation, broken connections, the save data mounts, the Windows guest memory backing, the
  MOVBE/BMI1 emulation, crash detection, crash dumps and startup stages, the launcher renderer, frame cap and loop
  telemetry, the launcher window's placement, startup stages, first frame and Escape handling, and the patch workflow. They use synthetic data in a temporary folder: no window, no game files.
.DESCRIPTION
  Needs the build configured once by tools\build.ps1. The tests are not part of the default build.
#>
[CmdletBinding()]
param()

. (Join-Path $PSScriptRoot '_common.ps1')
$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$buildDir = Join-Path $script:RepoRoot 'build\cmake\clang64'
if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja'))) { Stop-Tool 'Run tools\build.ps1 first: it configures the build.' }
$null = Sync-GpuDependencies

Write-Step 'Running the patch workflow tests'
& cmake "-DCFB_TEST_DIR=$((Join-Path $buildDir 'patch-workflow-tests').Replace('\', '/'))" -P (Join-Path $script:RepoRoot 'tests\patch_workflow_tests.cmake')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Step 'Building the tests'
& ninja -C $buildDir cfb-memory-windows-tests cfb-tests cfb-window-tests cfb-tiling-tests cfb-cursor-tests cfb-pad-tests cfb-runtime-tests cfb-isa-tests cfb-videodec-tests cfb-savedata-tests cfb-device-lost-tests cfb-present-tests cfb-render-lifetime-tests cfb-shader-interface-tests cfb-pipeline-cache-tests cfb-thread-cancel-tests cfb-broken-pipe-tests cfb-crash-tests cfb-launcher-render-tests cfb-launcher-ui-tests
if ($LASTEXITCODE -ne 0) { Stop-Tool 'Test build failed' }

$tests = [ordered]@{
    'cfb-memory-windows-tests' = 'Windows memory tests (sparse backing, commitment, aliases, release)'
    'cfb-tests'                = 'game, settings and keys tests'
    'cfb-window-tests'         = 'window fit tests'
    'cfb-cursor-tests'         = 'cursor visibility tests (last device: mouse move, click, wheel, keyboard, controller; key repeat and host shortcuts ignored; stick and trigger thresholds match the runtime''s conversion, so drift and trigger noise the game ignores never hide it; held input on several controllers never overrides the mouse; connection alone changes nothing and a reconnected controller starts fresh; overlay, focus loss, minimize and restore keep the previous state without flicker; window moves and Windowed/Borderless switches under a still pointer are not mouse activity; one Show/Hide per real change)'
    'cfb-pad-tests'            = 'gamepad tests on SDL virtual joysticks in headless child processes (user gamecontrollerdb.txt beside cfb.ini: missing is silent, empty, malformed, directory and locked files are one line and startup goes on; a valid file is read once before the first enumeration, makes unmapped devices gamepads in slot order, replaces an automatic mapping, keeps every built-in mapping, a repeated GUID takes the later line, SDL_GAMECONTROLLERCONFIG keeps priority, the file is never written; unmapped joysticks logged once per identity with name, GUID, VID:PID and virtual flag, never for mapped pads, missing name or IDs, duplicates, reconnects; default layout, CFB_PAD_MAP rebinding, stick dead zone, trigger L2/R2 threshold, vibration, hotplug and keyboard player 1 unchanged)'
    'cfb-runtime-tests'        = 'runtime lock and guest memory table tests'
    'cfb-thread-cancel-tests'  = 'thread cancellation tests (deferred: the request returns at once and the target leaves at its next sleep, join, condition, semaphore or event flag wait with PTHREAD_CANCELED; nothing touched after cancel and join; never forced without a cancellation point; a cancel between the pending check and an untimed wait is not lost; a canceller holding the waiter''s mutex never blocks; self, detached, concurrent and racing cancels; key destructors once)'
    'cfb-broken-pipe-tests'    = 'broken connection tests (a write to a closed peer fails without ending the process)'
    'cfb-tiling-tests'         = 'tiling tests (GPU tile layouts and addresses)'
    'cfb-device-lost-tests'    = 'device lost tests (first fault owns the stop, no submission or wait past it, one fault query, one bounded GPU timeline printed from memory; exit code 25 from submit, present, fence, semaphore and swapchain losses and exit code 23 with one timeline from fatal GPU assertions, in child processes; an assertion racing a loss leaves one owner, one stop and its exit code; each child''s log read back by the launcher''s classifier as a device loss with its original operation, result, tick, device and fault, or as a GPU assertion, with one timeline and one stop)'
    'cfb-present-tests'        = 'presentation tests (a suboptimal image is drawn and presented; 120 and 10000 persistently suboptimal frames give one recreation and skip none; a surface alternating clean and suboptimal recreates at most once per 240 presents; out of date recreates and retries once, then skips without looping; resize, VSync, borderless and restore recreations are never held back; nothing is acquired while minimized, hidden or without surface area and the old swapchain is kept; vblank clock at 30, 60, 90, 120, 144 and 7 Hz on the exact grid for an hour; short stalls repaid, long stalls and missed deadlines give at most two vblanks back to back; 60 Hz on a 15.625 ms timer)'
    'cfb-render-lifetime-tests' = 'render lifetime tests (low video memory fallbacks, samplers kept until the GPU is done)'
    'cfb-shader-interface-tests' = 'shader interface tests (NVIDIA clip-distance emulation on both sides of the fragment inputs)'
    'cfb-pipeline-cache-tests' = 'pipeline cache tests (shaders and pipeline keys of earlier builds are stale and removed one by one)'
    'cfb-isa-tests'            = 'MOVBE and BMI1 emulation tests'
    'cfb-videodec-tests'       = 'Videodec2 structure size and NV12 layout tests'
    'cfb-crash-tests'          = 'crash detection tests (the previous session is the log numbered one less, never chosen by file time; clean exit, native exception, device loss, GPU assertion, out of memory, runtime and startup failures and unknown endings from current and older logs; a minidump pairs only with its own log: name, folder, regular file, 120 s of the log, 32 B to 8 MiB, MDMP header and whole streams, header time, and a comment naming the process and the log; empty, malformed, truncated, oversized, stale, unrelated, similar, locked, in-progress and out-of-folder dumps refused; attachment only on request, hashed, rechecked and read back in 64 KiB chunks; a dump keeps its log number and rotates with its log; detection leaves every file as it was; startup stages in order, once, after their step, in headless child processes; synthetic dumps in an isolated temporary folder)'
    'cfb-launcher-render-tests' = 'launcher renderer and loop tests (Windows creates only the software renderer and no Direct3D device, elsewhere SDL''s first working renderer then software; renderer, Dear ImGui context and both backends opened in order and each checked; a failed renderer falls back, a partial start releases only what opened: textures, ImGui renderer and platform backends, context, renderer, window, SDL, once; simulated VSync off so one limiter paces; 60 Hz deadlines for an hour with no drift under timer overshoot, fast, slow and blocking presents, short and long stalls without catch-up bursts, no busy wait; minimized: no frames, events every 30 ms, close and restore answered within one sleep, schedule restarted on restore, repeated transitions; telemetry: effective rate, build, submit, present and wait times, UI thread CPU read only per 5 s window, unavailable CPU, one present stall and one excessive rate report, no warnings from idle or minimized time, bounded lines; on a simulated clock with fake SDL calls)'
    'cfb-launcher-ui-tests'    = 'launcher window tests (placement: saved window restored as saved on any display, negative coordinates included, rejected when its display is gone or it lies off the usable area with maximized and fullscreen kept, moved the least needed when its title bar cannot be reached and never otherwise, default 1280x720 centred in the primary''s usable area for taskbars on any side, fitted to small desktops, at 100, 150 and 225 percent with the minimum never above the window, the minimum updated on a display or scale change, display, placement and window lines with numbers only and bounded; startup: stages logged once each in order, skipped but never back, slow apart from failed, the renderer and each Dear ImGui part failing with nothing after it, the next launch naming where a launcher stopped and no hang note once shown or closed, no launcher watchdog thread, a game hang report keeping its log; first frame: drawn and presented while hidden, shown once only after a successful present, a failed present retried and recovered, a permanent failure logged with the renderer error, never shown, released once and sent down the window failure path, never shown for page screenshots, outside the frame cap and idle gate; idle: no frames while minimized or hidden after showing, page screenshots still drawn hidden and unpaced; Escape on real Dear ImGui and TRG: a bare or held Escape never quits, it cancels a key capture keeping the previous key, closes confirmations, dropdowns, the graphics dialog and text fields without quitting, never cancels an installation; Quit, Alt+F4 and the close button still quit)'
    'cfb-savedata-tests'       ='save data mount tests (the modes the game passes; failed mounts logged with name, call, error, mode and reason, first-run probes once)'
}
foreach ($test in $tests.Keys) {
    Write-Step "Running the $($tests[$test])"
    & (Join-Path $buildDir "bin\$test.exe")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
exit 0
