# SPDX-License-Identifier: MIT
# Verify linked ISR/callbacks and their shared state against the linker map.
param([string]$MapPath, [string]$LogPath)
$ErrorActionPreference='Stop'
if (-not $MapPath) { $MapPath=Join-Path (Split-Path $PSScriptRoot -Parent) 'build\Release\Epinephrine.map' }
$lines=Get-Content -LiteralPath $MapPath
$ranges=@()
foreach ($line in $lines) {
    if ($line -match '^\s+([0-9a-f]{4}):([0-9a-f]{8})\s+([0-9a-f]+)H\s+(\S+)\s+(CODE|DATA)\s*$') {
        $ranges+=@{ Segment=$matches[1]; Start=[Convert]::ToUInt64($matches[2],16); Length=[Convert]::ToUInt64($matches[3],16); Name=$matches[4]; Kind=$matches[5] }
    }
}
$symbols=@('EpiGpuIsr','EpiGpuIrqReadyFn','EpiGpuIrqArmFn','EpiGpuIrqDisarmFn','g_EpiGpuIrqState')
foreach ($symbol in $symbols) {
    $found=@($lines | Where-Object { $_ -match ('^\s+([0-9a-f]{4}):([0-9a-f]{8})\s+\?' + [regex]::Escape($symbol) + '@@') })
    if ($found.Count -ne 1) { throw "missing/ambiguous map symbol: $symbol" }
    $null=$found[0] -match '^\s+([0-9a-f]{4}):([0-9a-f]{8})'; $segment=$matches[1]; $offset=[Convert]::ToUInt64($matches[2],16)
    $range=@($ranges | Where-Object { $_.Segment -eq $segment -and $offset -ge $_.Start -and $offset -lt ($_.Start+$_.Length) })
    if ($range.Count -ne 1) { throw "unresolved map contribution: $symbol" }
    $expected=if ($symbol -eq 'g_EpiGpuIrqState') { '^\.(bss|data)' } else { '^\.text' }
    if ($range[0].Name -notmatch $expected) { throw "pageable/unexpected placement: $symbol in $($range[0].Name)" }
    $message="gpu_irq_section=PASS $symbol $segment`:$('{0:X8}' -f $offset) $($range[0].Name)"
    Write-Output $message
    if ($LogPath) { $message | Out-File -LiteralPath $LogPath -Append -Encoding utf8 }
}
exit 0
