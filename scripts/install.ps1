<#
.SYNOPSIS
    Installs ncm-smtc, enables NetEase Cloud Music CDP launch flags, and configures silent autostart.

.DESCRIPTION
    1. Copies ncm-smtcw.exe (plus ncm-smtc.exe CLI if present, and uninstall.ps1) into
       %LOCALAPPDATA%\ncm-smtc\.
    2. Adds --remote-debugging-port=<Port> to NetEase Cloud Music shortcuts and HKCU Run autostart,
       preserving canonical System.AppUserModel.ID via IPropertyStore so Windows Taskbar grouping
       and Start Menu entries stay bound to cloudmusic.exe.
    3. Saves byte-exact backups of untouched shortcuts in %LOCALAPPDATA%\ncm-smtc\backups\.
    4. Registers ncm-smtcw.exe directly in the Windows Startup list (HKCU\...\Run and
       StartupApproved\Run) so it appears cleanly in Task Manager / Settings / Argus with no
       conhost.exe wrapper or console flash.
    5. Starts ncm-smtcw.exe in the background immediately.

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
$BackupDir = Join-Path $InstallDir "backups"
$InstalledGuiExe = Join-Path $InstallDir "ncm-smtcw.exe"
$InstalledCliExe = Join-Path $InstallDir "ncm-smtc.exe"
$LogFile = Join-Path $InstallDir "ncm-smtc.log"
$StateFile = Join-Path $InstallDir "install-state.json"
$RunKeyPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$StartupApprovedKeyPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"
$DebugFlag = "--remote-debugging-port=$Port"

if (-not ("NcmShortcutHelper" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public sealed class NcmShortcutInfo {
    public string TargetPath;
    public string Arguments;
    public string AppUserModelId;
}

public static class NcmShortcutHelper {
    private const uint STGM_READ = 0x00000000;
    private const uint STGM_READWRITE = 0x00000002;
    private const ushort VT_EMPTY = 0;
    private const ushort VT_LPWSTR = 31;
    private const int SHCNE_UPDATEDIR = 0x00001000;
    private const int SHCNE_ASSOCCHANGED = 0x08000000;
    private const uint SHCNF_IDLIST = 0x0000;
    private const uint SHCNF_PATHW = 0x0005;

    private static readonly PROPERTYKEY PKEY_AppUserModel_ID = new PROPERTYKEY {
        fmtid = new Guid("9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3"),
        pid = 5
    };

    private static readonly Guid[] KnownFolderGuids = new[] {
        new Guid("6D809377-6AF0-444B-8957-A3773F02200E"), // ProgramFilesX64
        new Guid("7C5A40EF-A0FB-4BFC-874A-C0F2E0B9FA8E"), // ProgramFilesX86
        new Guid("905E63B6-C1BF-494E-B29C-65B732D3D21A"), // ProgramFiles
        new Guid("F1B32785-6FBA-4FCF-9D55-7B8E7F157091"), // LocalAppData
        new Guid("3EB685DB-65F9-4CF6-A03A-E3EF65729F3D"), // RoamingAppData
        new Guid("1AC14E77-02E7-4E5D-B744-2EB1AE5198B7"), // System
        new Guid("F38BF404-1D43-42F2-9305-67DE0B28FC23"), // Windows
    };

    [StructLayout(LayoutKind.Sequential, Pack = 4)]
    private struct PROPERTYKEY {
        public Guid fmtid;
        public uint pid;
    }

    [StructLayout(LayoutKind.Explicit, Size = 24)]
    private struct PROPVARIANT {
        [FieldOffset(0)] public ushort vt;
        [FieldOffset(8)] public IntPtr ptr;
    }

    [ComImport, Guid("000214F9-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellLinkW {
        int GetPath([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszFile, int cch, IntPtr pfd, uint fFlags);
        int GetIDList(out IntPtr ppidl);
        int SetIDList(IntPtr pidl);
        int GetDescription([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszName, int cch);
        int SetDescription([MarshalAs(UnmanagedType.LPWStr)] string pszName);
        int GetWorkingDirectory([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszDir, int cch);
        int SetWorkingDirectory([MarshalAs(UnmanagedType.LPWStr)] string pszDir);
        int GetArguments([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszArgs, int cch);
        int SetArguments([MarshalAs(UnmanagedType.LPWStr)] string pszArgs);
        int GetHotkey(out ushort pwHotkey);
        int SetHotkey(ushort wHotkey);
        int GetShowCmd(out int piShowCmd);
        int SetShowCmd(int iShowCmd);
        int GetIconLocation([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszIconPath, int cch, out int piIcon);
        int SetIconLocation([MarshalAs(UnmanagedType.LPWStr)] string pszIconPath, int iIcon);
        int SetRelativePath([MarshalAs(UnmanagedType.LPWStr)] string pszPathRel, uint dwReserved);
        int Resolve(IntPtr hwnd, uint fFlags);
        int SetPath([MarshalAs(UnmanagedType.LPWStr)] string pszFile);
    }

    [ComImport, Guid("0000010b-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IPersistFile {
        int GetClassID(out Guid pClassID);
        int IsDirty();
        int Load([MarshalAs(UnmanagedType.LPWStr)] string pszFileName, uint dwMode);
        int Save([MarshalAs(UnmanagedType.LPWStr)] string pszFileName, [MarshalAs(UnmanagedType.Bool)] bool fRemember);
        int SaveCompleted([MarshalAs(UnmanagedType.LPWStr)] string pszFileName);
        int GetCurFile([MarshalAs(UnmanagedType.LPWStr)] out string ppszFileName);
    }

    [ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IPropertyStore {
        int GetCount(out uint cProps);
        int GetAt(uint iProp, out PROPERTYKEY pkey);
        int GetValue(ref PROPERTYKEY key, out PROPVARIANT pv);
        int SetValue(ref PROPERTYKEY key, ref PROPVARIANT pv);
        int Commit();
    }

    [ComImport, Guid("00021401-0000-0000-C000-000000000046")]
    private class ShellLink {}

    [DllImport("ole32.dll")]
    private static extern int PropVariantClear(ref PROPVARIANT pvar);

    [DllImport("shell32.dll")]
    private static extern int SHGetKnownFolderPath(ref Guid rfid, uint dwFlags, IntPtr hToken, out IntPtr ppszPath);

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern void SHChangeNotify(int wEventId, uint uFlags, string dwItem1, IntPtr dwItem2);

    [DllImport("shell32.dll")]
    private static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);

    public static NcmShortcutInfo Read(string path) {
        var link = (IShellLinkW)(new ShellLink());
        try {
            var pf = (IPersistFile)link;
            Marshal.ThrowExceptionForHR(pf.Load(path, STGM_READ));

            var target = new StringBuilder(1024);
            link.GetPath(target, target.Capacity, IntPtr.Zero, 0);
            if (target.Length == 0) {
                link.GetPath(target, target.Capacity, IntPtr.Zero, 4); // SLGP_RAWPATH
            }

            var args = new StringBuilder(4096);
            link.GetArguments(args, args.Capacity);

            string aumid = "";
            var ps = (IPropertyStore)link;
            var key = PKEY_AppUserModel_ID;
            PROPVARIANT pv;
            if (ps.GetValue(ref key, out pv) == 0) {
                try {
                    if (pv.vt == VT_LPWSTR && pv.ptr != IntPtr.Zero) {
                        aumid = Marshal.PtrToStringUni(pv.ptr) ?? "";
                    }
                } finally {
                    PropVariantClear(ref pv);
                }
            }

            return new NcmShortcutInfo {
                TargetPath = target.ToString(),
                Arguments = args.ToString(),
                AppUserModelId = aumid
            };
        } finally {
            Marshal.ReleaseComObject(link);
        }
    }

    public static void Patch(string path, string newArgs, string aumid) {
        var link = (IShellLinkW)(new ShellLink());
        try {
            var pf = (IPersistFile)link;
            Marshal.ThrowExceptionForHR(pf.Load(path, STGM_READWRITE));
            Marshal.ThrowExceptionForHR(link.SetArguments(newArgs ?? ""));

            var ps = (IPropertyStore)link;
            var key = PKEY_AppUserModel_ID;
            if (!string.IsNullOrEmpty(aumid)) {
                var pv = new PROPVARIANT {
                    vt = VT_LPWSTR,
                    ptr = Marshal.StringToCoTaskMemUni(aumid)
                };
                try {
                    Marshal.ThrowExceptionForHR(ps.SetValue(ref key, ref pv));
                    Marshal.ThrowExceptionForHR(ps.Commit());
                } finally {
                    Marshal.FreeCoTaskMem(pv.ptr);
                }
            }

            Marshal.ThrowExceptionForHR(pf.Save(path, true));
            pf.SaveCompleted(path);
        } finally {
            Marshal.ReleaseComObject(link);
        }
    }

    public static string GetCanonicalAppUserModelId(string exePath) {
        if (string.IsNullOrWhiteSpace(exePath)) return "";
        string full = Path.GetFullPath(exePath);
        string bestPrefix = null;
        string bestGuid = null;

        foreach (var rawGuid in KnownFolderGuids) {
            Guid guid = rawGuid;
            IntPtr pPath;
            if (SHGetKnownFolderPath(ref guid, 0, IntPtr.Zero, out pPath) != 0 || pPath == IntPtr.Zero) {
                continue;
            }
            string folder;
            try {
                folder = Marshal.PtrToStringUni(pPath);
            } finally {
                Marshal.FreeCoTaskMem(pPath);
            }
            if (string.IsNullOrEmpty(folder)) continue;
            string prefix = folder.TrimEnd('\\') + "\\";
            if (full.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) {
                if (bestPrefix == null || prefix.Length > bestPrefix.Length) {
                    bestPrefix = prefix;
                    bestGuid = "{" + guid.ToString("D").ToUpperInvariant() + "}";
                }
            }
        }

        if (bestPrefix != null) {
            return bestGuid + "\\" + full.Substring(bestPrefix.Length);
        }
        return full;
    }

    public static void NotifyShell(string[] directories) {
        foreach (var dir in directories) {
            if (!string.IsNullOrEmpty(dir)) {
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, dir, IntPtr.Zero);
            }
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, IntPtr.Zero, IntPtr.Zero);
    }
}
"@
}

function Resolve-SourceExe([string]$ExplicitPath) {
    if ($ExplicitPath) {
        if (-not (Test-Path $ExplicitPath)) {
            throw "Executable not found: $ExplicitPath"
        }
        return (Resolve-Path $ExplicitPath).Path
    }

    $candidates = @(
        (Join-Path $PSScriptRoot "ncm-smtcw.exe"),
        (Join-Path $PSScriptRoot "..\build\release\ncm-smtcw.exe"),
        (Join-Path $PSScriptRoot "..\build\dev\ncm-smtcw.exe")
    )
    foreach ($cand in $candidates) {
        if (Test-Path $cand) {
            return (Resolve-Path $cand).Path
        }
    }
    throw "Could not find ncm-smtcw.exe. Build first or pass -ExePath <path>."
}

function Set-CdpFlag([string]$ArgLine, [string]$Flag) {
    $cleaned = ($ArgLine -replace '(?:^|\s)--remote-debugging-port=\d+', '').Trim()
    if ([string]::IsNullOrWhiteSpace($cleaned)) {
        return $Flag
    }
    return "$cleaned $Flag"
}

function Get-BackupPath([string]$ShortcutPath) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($ShortcutPath.ToLowerInvariant())
        $hash = ($sha.ComputeHash($bytes) | ForEach-Object { $_.ToString("x2") }) -join ""
        return Join-Path $BackupDir ($hash.Substring(0, 16) + ".lnk")
    } finally {
        $sha.Dispose()
    }
}

function Get-NetEaseShortcuts {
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
        Get-ChildItem -Path $root -Recurse -Force -Filter "*.lnk" -ErrorAction SilentlyContinue | ForEach-Object {
            try {
                $info = [NcmShortcutHelper]::Read($_.FullName)
                if ($info.TargetPath -and ($info.TargetPath -match '(?i)\\cloudmusic\.exe$')) {
                    $results += [PSCustomObject]@{
                        Path = $_.FullName
                        Info = $info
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

# Preserve any existing shortcut backup map across re-runs.
$shortcutBackups = @{}
if (Test-Path $StateFile) {
    try {
        $prevState = Get-Content -Raw $StateFile | ConvertFrom-Json
        if ($prevState.shortcut_backups) {
            foreach ($prop in $prevState.shortcut_backups.PSObject.Properties) {
                if ($prop.Value -and (Test-Path $prop.Value)) {
                    $shortcutBackups[$prop.Name] = [string]$prop.Value
                }
            }
        }
    } catch {
        # Ignore malformed previous state.
    }
}

# 1. Stop any running instance and install binaries into %LOCALAPPDATA%\ncm-smtc.
Get-Process -Name "ncm-smtc", "ncm-smtcw" -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 200

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
New-Item -ItemType Directory -Force -Path $BackupDir | Out-Null
Copy-Item -Path $sourceExe -Destination $InstalledGuiExe -Force
Write-Host "[OK] Installed background binary: $InstalledGuiExe"

$siblingCli = Join-Path (Split-Path -Parent $sourceExe) "ncm-smtc.exe"
if ((Test-Path $siblingCli) -and (-not $siblingCli.Equals($sourceExe, [System.StringComparison]::OrdinalIgnoreCase))) {
    Copy-Item -Path $siblingCli -Destination $InstalledCliExe -Force
    Write-Host "[OK] Installed CLI binary: $InstalledCliExe"
}

$uninstallSrc = Join-Path $PSScriptRoot "uninstall.ps1"
if (Test-Path $uninstallSrc) {
    Copy-Item -Path $uninstallSrc -Destination (Join-Path $InstallDir "uninstall.ps1") -Force
}

$patchedShortcuts = @()
$skippedAdminShortcuts = @()
$touchedDirs = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)

# 2. Patch NetEase Cloud Music .lnk shortcuts while preserving canonical AppUserModelID.
if (-not $SkipShortcuts) {
    foreach ($item in (Get-NetEaseShortcuts)) {
        $info = $item.Info
        $updatedArgs = Set-CdpFlag $info.Arguments $DebugFlag
        $desiredAumid = $info.AppUserModelId
        if ([string]::IsNullOrWhiteSpace($desiredAumid) -or $desiredAumid.StartsWith("Microsoft.AutoGenerated.", [System.StringComparison]::OrdinalIgnoreCase)) {
            $desiredAumid = [NcmShortcutHelper]::GetCanonicalAppUserModelId($info.TargetPath)
        }

        $needsUpdate = ($updatedArgs -ne $info.Arguments) -or ($desiredAumid -ne $info.AppUserModelId)
        if ($needsUpdate) {
            try {
                # Back up untouched shortcuts once before adding our CDP flag.
                if (-not ($info.Arguments -match '(?:^|\s)--remote-debugging-port=\d+') -and (-not $shortcutBackups.ContainsKey($item.Path))) {
                    $backupPath = Get-BackupPath $item.Path
                    if (-not (Test-Path $backupPath)) {
                        Copy-Item -Path $item.Path -Destination $backupPath -Force
                    }
                    $shortcutBackups[$item.Path] = $backupPath
                }

                [NcmShortcutHelper]::Patch($item.Path, $updatedArgs, $desiredAumid)
                $patchedShortcuts += $item.Path
                [void]$touchedDirs.Add((Split-Path -Parent $item.Path))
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

    if ($touchedDirs.Count -gt 0) {
        [NcmShortcutHelper]::NotifyShell([string[]]@($touchedDirs))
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

# 4. Build launch arguments and register ncm-smtcw.exe directly in Windows Startup list.
$ncmArgs = @("--port", $Port, "--timeline-offset-ms", $TimelineOffsetMs, "--log-file", "`"$LogFile`"")
if ($KeepBuiltinSmtc) {
    $ncmArgs += "--keep-builtin-smtc"
}
$ncmArgString = $ncmArgs -join " "
$startupCmd = "`"$InstalledGuiExe`" $ncmArgString"

if (-not $NoAutostart) {
    Set-ItemProperty -Path $RunKeyPath -Name "ncm-smtc" -Value $startupCmd
    if (-not (Test-Path $StartupApprovedKeyPath)) {
        New-Item -Path $StartupApprovedKeyPath -Force | Out-Null
    }
    [byte[]]$enabledBytes = @(0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00)
    New-ItemProperty -Path $StartupApprovedKeyPath -Name "ncm-smtc" -PropertyType Binary -Value $enabledBytes -Force | Out-Null
    Write-Host "[OK] Registered autostart in Windows Startup list (HKCU\...\Run\ncm-smtc)"
}

# Save install metadata for uninstall.ps1.
$state = [PSCustomObject]@{
    port                = $Port
    timeline_offset_ms  = $TimelineOffsetMs
    installed_exe       = $InstalledGuiExe
    patched_shortcuts   = $patchedShortcuts
    shortcut_backups    = $shortcutBackups
    patched_cloudmusic  = $patchedCloudMusicRun
}
$state | ConvertTo-Json -Depth 4 | Set-Content -Path $StateFile -Encoding UTF8

# 5. Launch ncm-smtcw.exe directly in background (GUI subsystem, no console window).
if (-not $NoStart) {
    Start-Process -FilePath $InstalledGuiExe -ArgumentList $ncmArgString
    Write-Host "[OK] Started ncm-smtcw in background (log: $LogFile)"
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
