<#
.SYNOPSIS
  Builds and runs the focused tests: the game profile and the package identity, the settings file, the keyboard
  bindings, the cursor visibility rules, the window fit, the GPU tile layouts, the runtime locks, the Windows guest
  memory backing, the MOVBE/BMI1 emulation and the patch workflow. They use synthetic data in a temporary folder: no
  window, no game files.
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
& ninja -C $buildDir cfb-memory-windows-tests cfb-tests cfb-window-tests cfb-tiling-tests cfb-cursor-tests cfb-runtime-tests cfb-isa-tests cfb-videodec-tests cfb-savedata-tests
if ($LASTEXITCODE -ne 0) { Stop-Tool 'Test build failed' }

$tests = [ordered]@{
    'cfb-memory-windows-tests' = 'Windows memory tests (sparse backing, commitment, aliases, release)'
    'cfb-tests'                = 'game, settings and keys tests'
    'cfb-window-tests'         = 'window fit tests'
    'cfb-cursor-tests'         = 'cursor visibility tests'
    'cfb-runtime-tests'        = 'runtime lock and guest memory table tests'
    'cfb-tiling-tests'         = 'tiling tests (GPU tile layouts and addresses)'
    'cfb-isa-tests'            = 'MOVBE and BMI1 emulation tests'
    'cfb-videodec-tests'       = 'Videodec2 structure size and NV12 layout tests'
    'cfb-savedata-tests'       = 'save data mount tests (the modes the game passes)'
}
foreach ($test in $tests.Keys) {
    Write-Step "Running the $($tests[$test])"
    & (Join-Path $buildDir "bin\$test.exe")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
exit 0
