$ErrorActionPreference = 'Stop'

$build = Join-Path $PSScriptRoot '..\tools\build.ps1'
$errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($build, [ref]$null, [ref]$errors)
if ($errors.Count) { throw "Cannot parse build.ps1: $errors" }

$prepare = $ast.Find({
    param($node)
    $node -is [System.Management.Automation.Language.CommandAst] -and
        $node.CommandElements.Count -eq 4 -and $node.CommandElements[1].Extent.Text -eq '--prepare-image'
}, $true)
if (-not $prepare -or $prepare.Parent.PipelineElements.Count -ne 2 -or
    $prepare.Parent.PipelineElements[1].GetCommandName() -ne 'ForEach-Object') {
    throw 'The boot-image process must finish before build.ps1 checks for a running game.'
}

$guard = $ast.Find({
    param($node)
    $node -is [System.Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Get-Process'
}, $true)
if (-not $guard -or $guard.Extent.StartOffset -le $prepare.Parent.Extent.EndOffset) {
    throw 'The duplicate-game guard must run after boot-image preparation.'
}

Write-Host 'Build script: 2 checks, 0 failures'
