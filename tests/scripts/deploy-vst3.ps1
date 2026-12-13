# deploy-vst3.ps1 - copy the Release plug-ins into the TDP subfolders of the system plug-in folders: the VST3
# bundles into Common Files\VST3\TDP (owner rule, 2026-10-31; subfolder 2026-11-15) and the CLAP files into
# Common Files\CLAP\TDP (Andy, 2026-12-13). Run after every Release build. Only Release builds are deployed; Debug never is.
#   pwsh tests/scripts/deploy-vst3.ps1
# Exit 0 when every plug-in copied, 1 when a copy failed (usually a DAW holding the plugin open).

param(
    [string]$Dest     = 'C:\Program Files\Common Files\VST3\TDP',
    [string]$ClapDest = 'C:\Program Files\Common Files\CLAP\TDP'
)

$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$build = Join-Path $root 'build'
$bundles = Get-ChildItem $build -Directory -Recurse -Filter '*.vst3' |
    Where-Object { $_.FullName -match '\\Release\\VST3\\[^\\]+\.vst3$' -and (Test-Path (Join-Path $_.FullName 'Contents')) }   # a bundle with no Contents is a stale leftover: mirroring it would empty the real one of the same name
$claps = Get-ChildItem $build -File -Recurse -Filter '*.clap' |
    Where-Object { $_.FullName -match '\\Release\\CLAP\\[^\\]+\.clap$' }

if (-not $bundles -and -not $claps) { Write-Host 'deploy: no Release VST3 or CLAP plug-ins found (build Release first)'; exit 1 }
foreach ($d in $Dest, $ClapDest) { if (-not (Test-Path $d)) { New-Item -ItemType Directory -Force $d | Out-Null } }

$failed = 0

# VST3 bundles: /MIR makes the installed bundle identical to the build output (removes files that no longer exist).
foreach ($b in $bundles) {
    $target = Join-Path $Dest $b.Name
    robocopy $b.FullName $target /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { Write-Host "deploy-vst3: FAILED  $($b.Name)"; $failed++ }
    else                     { Write-Host "deploy-vst3: ok      $($b.Name)" }
}

# CLAP plug-ins are single files on Windows: copy each over the installed one.
foreach ($c in $claps) {
    try   { Copy-Item $c.FullName (Join-Path $ClapDest $c.Name) -Force -ErrorAction Stop; Write-Host "deploy-clap: ok      $($c.Name)" }
    catch { Write-Host "deploy-clap: FAILED  $($c.Name) ($($_.Exception.Message))"; $failed++ }
}
exit ([int]($failed -gt 0))
