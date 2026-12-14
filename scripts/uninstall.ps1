<#
.SYNOPSIS
    Uninstalls ncm-smtc and restores NetEase Cloud Music shortcuts and autostart entries.

.DESCRIPTION
    1. Stops any running ncm-smtc process.
    2. Removes HKCU\...\Run\ncm-smtc autostart.
    3. Strips --remote-debugging-port=<port> from NetEase Cloud Music shortcuts and HKCU Run entry.
    4. Removes %LOCALAPPDATA%\ncm-smtc (unless -KeepLogs is passed).

.EXAMPLE
    .\uninstall.ps1
    .\uninstall.ps1 -KeepLogs
#>
[CmdletBinding()]
param(
    [switch]$KeepLogs
)

$ErrorActionPreference = "Stop"

$InstallDir = Join-Path $env:LOCALAPPDATA "ncm-smtc"
$StateFile = Join-Path $InstallDir "install-state.json"
$RunKeyPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"

function Remove-CdpFlag([string]$ArgLine) {
    return ($ArgLine -replace '(?:^|\s)--remote-debugging-port=\d+', '').Trim()
}

# 1. Stop running ncm-smtc processes.
$procs = Get-Process -Name "ncm-smtc" -ErrorAction SilentlyContinue
if ($procs) {
    $procs | Stop-Process -Force
    Start-Sleep -Milliseconds 200
    Write-Host "[OK] Stopped ncm-smtc"
}

# 2. Remove ncm-smtc HKCU autostart entry.
$runProps = Get-ItemProperty -Path $RunKeyPath -ErrorAction SilentlyContinue
if ($runProps -and ($runProps.PSObject.Properties.Name -contains "ncm-smtc")) {
    Remove-ItemProperty -Path $RunKeyPath -Name "ncm-smtc"
    Write-Host "[OK] Removed autostart (HKCU\...\Run\ncm-smtc)"
}

# 3. Restore NetEase Cloud Music HKCU autostart entry.
if ($runProps -and ($runProps.PSObject.Properties.Name -contains "cloudmusic")) {
    $currentVal = [string]$runProps.cloudmusic
    $restoredVal = Remove-CdpFlag $currentVal
    if ($restoredVal -ne $currentVal) {
        Set-ItemProperty -Path $RunKeyPath -Name "cloudmusic" -Value $restoredVal
        Write-Host "[OK] Restored NetEase autostart (HKCU\...\Run\cloudmusic)"
    }
}

# 4. Collect all candidate NetEase shortcuts (recorded state + standard locations).
$shortcutPaths = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)

if (Test-Path $StateFile) {
    try {
        $state = Get-Content -Raw $StateFile | ConvertFrom-Json
        foreach ($p in $state.patched_shortcuts) {
            if ($p -and (Test-Path $p)) {
                [void]$shortcutPaths.Add($p)
            }
        }
    } catch {
        # Fall back to directory scan only.
    }
}

$wshell = New-Object -ComObject WScript.Shell
$roots = @(
    (Join-Path $env:USERPROFILE "Desktop"),
    (Join-Path $env:PUBLIC "Desktop"),
    (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:APPDATA "Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar")
)
foreach ($root in $roots) {
    if (-not (Test-Path $root)) { continue }
    Get-ChildItem -Path $root -Recurse -Filter "*.lnk" -ErrorAction SilentlyContinue | ForEach-Object {
        try {
            $sc = $wshell.CreateShortcut($_.FullName)
            if ($sc.TargetPath -and ($sc.TargetPath -match '(?i)\\cloudmusic\.exe$')) {
                [void]$shortcutPaths.Add($_.FullName)
            }
        } catch {}
    }
}

$skippedAdmin = @()
foreach ($path in $shortcutPaths) {
    try {
        $sc = $wshell.CreateShortcut($path)
        $restoredArgs = Remove-CdpFlag $sc.Arguments
        if ($restoredArgs -ne $sc.Arguments) {
            $sc.Arguments = $restoredArgs
            $sc.Save()
            Write-Host "[OK] Restored shortcut: $path"
        }
    } catch [System.UnauthorizedAccessException] {
        $skippedAdmin += $path
        Write-Warning "Skipped system shortcut (run as Administrator to restore): $path"
    } catch {
        Write-Warning "Failed to restore shortcut ${path}: $($_.Exception.Message)"
    }
}

# 5. Remove installed files.
if (Test-Path $InstallDir) {
    if ($KeepLogs) {
        Get-ChildItem -Path $InstallDir -Exclude "*.log", "*.log.old" | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "[OK] Removed binaries from $InstallDir (kept logs)"
    } else {
        # If running from inside %LOCALAPPDATA%\ncm-smtc\uninstall.ps1, deleting the folder still works in pwsh.
        Remove-Item -Path $InstallDir -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "[OK] Removed $InstallDir"
    }
}

if ($skippedAdmin.Count -gt 0) {
    Write-Host ""
    Write-Host "Note: Re-run .\uninstall.ps1 as Administrator to strip flags from Public/All-Users shortcuts." -ForegroundColor Yellow
}
