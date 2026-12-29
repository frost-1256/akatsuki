# Install and register Akatsuki Mesa Turnip (vulkan_freedreno.dll) system-wide on Windows ARM64.
# SPDX-License-Identifier: MIT
# Usage (elevated PowerShell on target Windows ARM64 device):
#   powershell -NoProfile -ExecutionPolicy Bypass -File install_vulkan_icd.ps1 -Local
#   powershell -NoProfile -ExecutionPolicy Bypass -File install_vulkan_icd.ps1 -SourceDir C:\epinephrine\turnip
#   powershell -NoProfile -ExecutionPolicy Bypass -File install_vulkan_icd.ps1 -Local -TargetDir C:\Windows\System32 -SkipAcl
param(
    [switch]$Local,
    [string]$SourceDir = '',
    [string]$TargetDir = '',
    [switch]$SkipAcl
)

$ErrorActionPreference = 'Stop'

# Verify Administrator elevation
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'install_vulkan_icd.ps1 must be run from an elevated (Administrator) PowerShell session.'
}

if ([string]::IsNullOrWhiteSpace($SourceDir)) {
    $SourceDir = $PSScriptRoot
}
if ([string]::IsNullOrWhiteSpace($TargetDir)) {
    $TargetDir = Join-Path $env:SystemRoot 'System32'
}

$srcDirFull = [System.IO.Path]::GetFullPath($SourceDir)
$dstDirFull = [System.IO.Path]::GetFullPath($TargetDir)

$srcDll  = Join-Path $srcDirFull 'vulkan_freedreno.dll'
$srcJson = Join-Path $srcDirFull 'epinephrine_icd.arm64.json'
$dstDll  = Join-Path $dstDirFull 'vulkan_freedreno.dll'
$dstJson = Join-Path $dstDirFull 'epinephrine_icd.arm64.json'

if (-not (Test-Path -LiteralPath $srcDll)) {
    throw "Missing ICD binary: $srcDll"
}
if (-not (Test-Path -LiteralPath $srcJson)) {
    throw "Missing ICD manifest: $srcJson"
}

# Validate manifest JSON syntax before installing
$manifestText = [System.IO.File]::ReadAllText($srcJson)
$manifestObj = $manifestText | ConvertFrom-Json
if (-not $manifestObj.ICD -or [string]::IsNullOrWhiteSpace($manifestObj.ICD.library_path)) {
    throw "Invalid Vulkan ICD manifest (missing ICD.library_path): $srcJson"
}

if (-not (Test-Path -LiteralPath $dstDirFull)) {
    New-Item -ItemType Directory -Force -Path $dstDirFull | Out-Null
}

Write-Host "Akatsuki Turnip Vulkan ICD installer (Local=$($Local.IsPresent))"
Write-Host "  Source : $srcDirFull"
Write-Host "  Target : $dstDirFull"
Write-Host "  ICD    : library_path=$($manifestObj.ICD.library_path), api_version=$($manifestObj.ICD.api_version)"

if ($srcDll -ine $dstDll) {
    try {
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force -ErrorAction Stop
        Write-Host "  Copied : $dstDll"
    } catch {
        # Live DWM / desktop processes may hold vulkan_freedreno.dll mapped; rename-aside lets new processes load the updated DLL immediately.
        $oldPattern = "$dstDll.old*"
        Get-Item -Path $oldPattern -ErrorAction SilentlyContinue | ForEach-Object {
            Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue
        }
        $aside = "$dstDll.old.$(Get-Date -Format 'yyyyMMddHHmmss')"
        Move-Item -LiteralPath $dstDll -Destination $aside -Force
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
        Write-Host "  Swapped: $dstDll (in-use previous binary moved aside to $(Split-Path -Leaf $aside))"
    }
} else {
    Write-Host "  In-place: $dstDll"
}

if ($srcJson -ine $dstJson) {
    Copy-Item -LiteralPath $srcJson -Destination $dstJson -Force
    Write-Host "  Copied : $dstJson"
} else {
    Write-Host "  In-place: $dstJson"
}

# Grant AppContainer (*S-1-15-2-1) and LPAC (*S-1-15-2-2) Read+Execute permissions
if (-not $SkipAcl) {
    $icacls = Join-Path $env:SystemRoot 'System32\icacls.exe'
    $aclTargets = @($dstDll, $dstJson)
    $loaderDll = Join-Path $env:SystemRoot 'System32\vulkan-1.dll'
    if (Test-Path -LiteralPath $loaderDll) {
        $aclTargets += $loaderDll
    }

    foreach ($target in $aclTargets) {
        & $icacls $target /grant '*S-1-15-2-1:(RX)' /grant '*S-1-15-2-2:(RX)' | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "icacls failed (exit=$LASTEXITCODE) on $target"
        }
        Write-Host "  ACL OK : $target (AppContainer + LPAC RX)"
    }
} else {
    Write-Host '  ACL    : skipped (-SkipAcl)'
}

# 1. Legacy/global Khronos Vulkan ICD registry key
$khronosKey = 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers'
if (-not (Test-Path -LiteralPath $khronosKey)) {
    New-Item -Path $khronosKey -Force | Out-Null
}
New-ItemProperty -Path $khronosKey -Name $dstJson -Value 0 -PropertyType DWord -Force | Out-Null
Write-Host "  Reg OK : $khronosKey -> $dstJson = 0"

# Clean up stale legacy Turnip manifest path if present and different from target
$staleJson = 'C:\epinephrine\turnip\epinephrine_icd.arm64.json'
if ($staleJson -ine $dstJson) {
    $existingKhronos = Get-ItemProperty -Path $khronosKey -ErrorAction SilentlyContinue
    if ($null -ne $existingKhronos -and ($existingKhronos.PSObject.Properties.Name -contains $staleJson)) {
        Remove-ItemProperty -Path $khronosKey -Name $staleJson -Force
        Write-Host "  Cleaned: removed stale $staleJson from $khronosKey"
    }
}

# 2. Modern adapter-scoped PnP discovery: Display class VulkanDriverName on Epinephrine subkey(s)
$displayClassKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
$matchedSubkeys = @()
if (Test-Path -LiteralPath $displayClassKey) {
    $subkeys = Get-ChildItem -Path $displayClassKey -ErrorAction SilentlyContinue |
        Where-Object { $_.PSChildName -match '^\d{4}$' }
    foreach ($sub in $subkeys) {
        $props = Get-ItemProperty -Path $sub.PSPath -ErrorAction SilentlyContinue
        if ($null -eq $props) { continue }
        $isEpi = $false
        if ($props.DriverDesc -like '*Epinephrine*') { $isEpi = $true }
        elseif ($props.MatchingDeviceId -like '*AKAT0001*') { $isEpi = $true }
        elseif ($props.InfSection -like 'Epinephrine*') { $isEpi = $true }
        elseif ($null -ne $props.UserModeDriverName -and (($props.UserModeDriverName -join ';') -like '*epiumd*')) { $isEpi = $true }

        if ($isEpi) {
            New-ItemProperty -Path $sub.PSPath -Name 'VulkanDriverName' -Value $dstJson -PropertyType String -Force | Out-Null
            $matchedSubkeys += $sub.PSChildName
            Write-Host "  PnP OK : $displayClassKey\$($sub.PSChildName)\VulkanDriverName = $dstJson"
        }
    }
}

if ($matchedSubkeys.Count -eq 0) {
    Write-Warning "No Epinephrine Display class subkey found under $displayClassKey; only global Khronos key was updated."
}

Write-Host 'PASS: Akatsuki Mesa Turnip Vulkan 1.3 ICD registered system-wide.'
