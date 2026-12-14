<#
.SYNOPSIS
    Installs ncm-smtc, enables NetEase Cloud Music CDP launch flags, and configures silent autostart.

.DESCRIPTION
    1. Copies ncm-smtc.exe (and uninstall.ps1) into %LOCALAPPDATA%\ncm-smtc\.
    2. Adds --remote-debugging-port=<Port> to NetEase Cloud Music shortcuts and HKCU Run autostart.
    3. Registers silent autostart for ncm-smtc via conhost.exe --headless (no console window flash).
    4. Starts ncm-smtc in the background immediately.

.EXAMPLE
    .\install.ps1
    .\install.ps1 -Port 19222 -TimelineOffsetMs -500
#>
[CmdletBinding()]
param(
    [ValidateRange(1, 65534)]
    [int]$Port = 19222,

    [ValidateRange(-5000, 5000)]
    [int]$TimelineOffsetMs = -500,

    [string]$ExePath = "",

    [switch]$KeepBuiltinSmtc,
    [switch]$SkipShortcuts,
    [switch]$NoAutostart,
    [switch]$NoStart
)

$ErrorActionPreference = "Stop"

$InstallDir = Join-Path $env:LOCALAPPDATA "ncm-smtc"
$InstalledExe = Join-Path $InstallDir "ncm-smtc.exe"
$LogFile = Join-Path $InstallDir "ncm-smtc.log"
$StateFile = Join-Path $InstallDir "install-state.json"
$RunKeyPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$DebugFlag = "--remote-debugging-port=$Port"

function Resolve-SourceExe([string]$ExplicitPath) {
    if ($ExplicitPath) {
        if (-not (Test-Path $ExplicitPath)) {
            throw "Executable not found: $ExplicitPath"
        }
        return (Resolve-Path $ExplicitPath).Path
    }

    $candidates = @(
        (Join-Path $PSScriptRoot "ncm-smtc.exe"),
        (Join-Path $PSScriptRoot "..\build\release\ncm-smtc.exe"),
        (Join-Path $PSScriptRoot "..\build\dev\ncm-smtc.exe")
    )
    foreach ($cand in $candidates) {
        if (Test-Path $cand) {
            return (Resolve-Path $cand).Path
        }
    }
    throw "Could not find ncm-smtc.exe. Build first or pass -ExePath <path>."
}

function Set-CdpFlag([string]$ArgLine, [string]$Flag) {
    $cleaned = ($ArgLine -replace '(?:^|\s)--remote-debugging-port=\d+', '').Trim()
    if ([string]::IsNullOrWhiteSpace($cleaned)) {
        return $Flag
    }
    return "$cleaned $Flag"
}

function Get-NetEaseShortcuts {
    $wshell = New-Object -ComObject WScript.Shell
    $roots = @(
        (Join-Path $env:USERPROFILE "Desktop"),
        (Join-Path $env:PUBLIC "Desktop"),
        (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"),
        (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs"),
        (Join-Path $env:APPDATA "Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar")
    )
    $results = @()
    foreach ($root in $roots) {
        if (-not (Test-Path $root)) { continue }
        Get-ChildItem -Path $root -Recurse -Filter "*.lnk" -ErrorAction SilentlyContinue | ForEach-Object {
            try {
                $sc = $wshell.CreateShortcut($_.FullName)
                if ($sc.TargetPath -and ($sc.TargetPath -match '(?i)\\cloudmusic\.exe$')) {
                    $results += [PSCustomObject]@{
                        Path     = $_.FullName
                        Shortcut = $sc
                    }
                }
            } catch {
                # Ignore unreadable shortcuts.
            }
        }
    }
    return $results
}

$sourceExe = Resolve-SourceExe $ExePath

# 1. Stop any running instance and install binary into %LOCALAPPDATA%\ncm-smtc.
Get-Process -Name "ncm-smtc" -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 200

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Copy-Item -Path $sourceExe -Destination $InstalledExe -Force

$uninstallSrc = Join-Path $PSScriptRoot "uninstall.ps1"
if (Test-Path $uninstallSrc) {
    Copy-Item -Path $uninstallSrc -Destination (Join-Path $InstallDir "uninstall.ps1") -Force
}
Write-Host "[OK] Installed binary: $InstalledExe"

$patchedShortcuts = @()
$skippedAdminShortcuts = @()

# 2. Patch NetEase Cloud Music .lnk shortcuts.
if (-not $SkipShortcuts) {
    foreach ($item in (Get-NetEaseShortcuts)) {
        $sc = $item.Shortcut
        $updatedArgs = Set-CdpFlag $sc.Arguments $DebugFlag
        if ($updatedArgs -ne $sc.Arguments) {
            try {
                $sc.Arguments = $updatedArgs
                $sc.Save()
                $patchedShortcuts += $item.Path
                Write-Host "[OK] Patched shortcut: $($item.Path)"
            } catch [System.UnauthorizedAccessException] {
                $skippedAdminShortcuts += $item.Path
                Write-Warning "Skipped system shortcut (run as Administrator to patch): $($item.Path)"
            } catch {
                $skippedAdminShortcuts += $item.Path
                Write-Warning "Failed to patch shortcut $($item.Path): $($_.Exception.Message)"
            }
        } else {
            $patchedShortcuts += $item.Path
            Write-Host "[OK] Shortcut already configured: $($item.Path)"
        }
    }
}

# 3. Patch NetEase Cloud Music HKCU autostart entry (if present).
$patchedCloudMusicRun = $false
$runProps = Get-ItemProperty -Path $RunKeyPath -ErrorAction SilentlyContinue
if ($runProps -and ($runProps.PSObject.Properties.Name -contains "cloudmusic")) {
    $currentVal = [string]$runProps.cloudmusic
    $updatedVal = Set-CdpFlag $currentVal $DebugFlag
    if ($updatedVal -ne $currentVal) {
        Set-ItemProperty -Path $RunKeyPath -Name "cloudmusic" -Value $updatedVal
        Write-Host "[OK] Patched NetEase autostart (HKCU\...\Run\cloudmusic)"
    } else {
        Write-Host "[OK] NetEase autostart already configured"
    }
    $patchedCloudMusicRun = $true
}

# 4. Build ncm-smtc launch arguments and register silent HKCU autostart.
$ncmArgs = @("--port", $Port, "--timeline-offset-ms", $TimelineOffsetMs, "--log-file", "`"$LogFile`"")
if ($KeepBuiltinSmtc) {
    $ncmArgs += "--keep-builtin-smtc"
}
$ncmArgString = $ncmArgs -join " "
$headlessCmd = "conhost.exe --headless `"$InstalledExe`" $ncmArgString"

if (-not $NoAutostart) {
    Set-ItemProperty -Path $RunKeyPath -Name "ncm-smtc" -Value $headlessCmd
    Write-Host "[OK] Registered silent autostart (HKCU\...\Run\ncm-smtc)"
}

# Save install metadata for uninstall.ps1.
$state = [PSCustomObject]@{
    port                = $Port
    timeline_offset_ms  = $TimelineOffsetMs
    installed_exe       = $InstalledExe
    patched_shortcuts   = $patchedShortcuts
    patched_cloudmusic  = $patchedCloudMusicRun
}
$state | ConvertTo-Json -Depth 4 | Set-Content -Path $StateFile -Encoding UTF8

# 5. Launch ncm-smtc silently in background.
if (-not $NoStart) {
    Start-Process -FilePath "conhost.exe" -ArgumentList "--headless `"$InstalledExe`" $ncmArgString"
    Write-Host "[OK] Started ncm-smtc in background (log: $LogFile)"
}

if ($skippedAdminShortcuts.Count -gt 0) {
    Write-Host ""
    Write-Host "Note: Some All-Users shortcuts (Public Desktop / ProgramData Start Menu) require" -ForegroundColor Yellow
    Write-Host "an elevated PowerShell to patch. Re-run .\install.ps1 as Administrator if you launch" -ForegroundColor Yellow
    Write-Host "NetEase Cloud Music from those shortcuts." -ForegroundColor Yellow
}

if (Get-Process -Name "cloudmusic" -ErrorAction SilentlyContinue) {
    Write-Host ""
    Write-Host "NetEase Cloud Music is currently running. Restart it once using a patched shortcut" -ForegroundColor Cyan
    Write-Host "if it was not already started with $DebugFlag." -ForegroundColor Cyan
}
