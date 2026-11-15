# Build Epinephrine (ARM64 Release, unsigned) with a mounted EWDK.
# SPDX-License-Identifier: MIT
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 [-Configuration Release|Debug]
# Output: build\<Configuration>\ (Epinephrine.sys, Epinephrine.inf, Epinephrine.cat if inf2cat ran) and build\build.log
param([ValidateSet('Release', 'Debug')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$proj = Join-Path $root 'src\epinephrine\Sample\SampleDisplay.vcxproj'
$umdProj = Join-Path $root 'src\epinephrine\umd\epiumd.vcxproj'   # built first; the KMD packages epiumd.dll
$out = Join-Path $root "build\$Configuration"
New-Item -ItemType Directory -Force $out | Out-Null
$log = Join-Path $root 'build\build.log'

# Find a mounted EWDK (never touch the phone volumes R:/Y:).
$ewdk = $null
foreach ($d in [IO.DriveInfo]::GetDrives()) {
  if ($d.Name -match '^[RY]:' -or -not $d.IsReady) { continue }
  if ($d.DriveType -notin @([IO.DriveType]::CDRom, [IO.DriveType]::Fixed)) { continue }
  if (Test-Path (Join-Path $d.Name 'BuildEnv\SetupBuildEnv.cmd')) { $ewdk = $d.Name; break }
}
if (-not $ewdk) { throw 'EWDK not mounted (mount EWDK_*.iso first)' }

$intDir = Join-Path $root "build\obj\$Configuration\"
# IntDir/OutDir are passed unquoted (a trailing \ before a quote would escape it), so no spaces allowed
if ("$intDir$out" -match '\s') { throw 'build paths must not contain spaces' }
$umdIntDir = Join-Path $root "build\obj\umd\$Configuration\"
$cmd = "call `"${ewdk}BuildEnv\SetupBuildEnv.cmd`" amd64 >nul && msbuild `"$umdProj`" /nologo /m /t:Rebuild " +
       "/p:Configuration=$Configuration /p:Platform=ARM64 /p:SignMode=Off /p:IntDir=$umdIntDir /p:OutDir=$out\ /v:minimal" +
       " && msbuild `"$proj`" /nologo /m /t:Rebuild " +
       "/p:Configuration=$Configuration /p:Platform=ARM64 /p:SignMode=Off /p:IntDir=$intDir /p:OutDir=$out\ /v:minimal"
"ewdk=$ewdk`r`ncmd=$cmd" | Out-File $log -Encoding utf8
# stderr lines (e.g. vswhere noise) must not abort the script
$ErrorActionPreference = 'Continue'
cmd /c "$cmd 2>&1" | Tee-Object -FilePath $log -Append
$code = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
"msbuild_exit=$code" | Out-File $log -Append -Encoding utf8
if ($code -ne 0) { throw "build failed ($code), see $log" }
# A failed/unsupported stack inspection blocks the successful-build path, including later signing.
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'check_stack.ps1') `
    -ImagePath (Join-Path $out 'Epinephrine.sys') -EwdkRoot $ewdk -LogPath $log
$stackCode = $LASTEXITCODE
if ($stackCode -ne 0) { throw "stack check failed ($stackCode), see $log; do not sign this build" }
# DIRQL owner code and ISR-visible state must remain resident in the linked image.
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'check_gpu_irq.ps1') `
    -MapPath (Join-Path $out 'Epinephrine.map') -LogPath $log
if ($LASTEXITCODE -ne 0) { throw "GPU ISR residency check failed; do not sign this build" }
# The sandbox's bare Windows PowerShell host may not load Get-FileHash.
$buildSha = [System.Security.Cryptography.SHA256]::Create()
try {
  Get-ChildItem $out -Recurse -File | Where-Object Extension -in '.sys', '.inf', '.cat', '.pdb' |
    ForEach-Object {
      $buildStream = [System.IO.File]::OpenRead($_.FullName)
      try { $buildHash = [BitConverter]::ToString($buildSha.ComputeHash($buildStream)).Replace('-', '') }
      finally { $buildStream.Dispose() }
      "$($_.FullName.Substring($out.Length + 1))  $buildHash"
    } | Tee-Object -FilePath $log -Append
} finally { $buildSha.Dispose() }
