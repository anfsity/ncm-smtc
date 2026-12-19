<#
.SYNOPSIS
    Uninstalls ncm-smtc and restores NetEase Cloud Music shortcuts and autostart entries.

.DESCRIPTION
    1. Stops any running ncm-smtc / ncm-smtcw processes.
    2. Removes HKCU\...\Run\ncm-smtc and StartupApproved\Run\ncm-smtc autostart entries.
    3. Restores NetEase Cloud Music shortcuts from byte-exact backups (or strips the CDP flag
       and clears any injected System.AppUserModel.ID in-place) and restores HKCU Run autostart.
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
$StartupApprovedKeyPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"

if (-not ("NcmUninstallShortcutHelper" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public sealed class NcmUninstallShortcutInfo {
    public string TargetPath;
    public string Arguments;
    public string AppUserModelId;
}

public static class NcmUninstallShortcutHelper {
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

    public static NcmUninstallShortcutInfo Read(string path) {
        var link = (IShellLinkW)(new ShellLink());
        try {
            var pf = (IPersistFile)link;
            Marshal.ThrowExceptionForHR(pf.Load(path, STGM_READ));

            var target = new StringBuilder(1024);
            link.GetPath(target, target.Capacity, IntPtr.Zero, 0);
            if (target.Length == 0) {
                link.GetPath(target, target.Capacity, IntPtr.Zero, 4);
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

            return new NcmUninstallShortcutInfo {
                TargetPath = target.ToString(),
                Arguments = args.ToString(),
                AppUserModelId = aumid
            };
        } finally {
            Marshal.ReleaseComObject(link);
        }
    }

    public static void RestoreInPlace(string path, string newArgs, bool clearAumid) {
        var link = (IShellLinkW)(new ShellLink());
        try {
            var pf = (IPersistFile)link;
            Marshal.ThrowExceptionForHR(pf.Load(path, STGM_READWRITE));
            Marshal.ThrowExceptionForHR(link.SetArguments(newArgs ?? ""));

            if (clearAumid) {
                var ps = (IPropertyStore)link;
                var key = PKEY_AppUserModel_ID;
                var empty = new PROPVARIANT { vt = VT_EMPTY, ptr = IntPtr.Zero };
                Marshal.ThrowExceptionForHR(ps.SetValue(ref key, ref empty));
                Marshal.ThrowExceptionForHR(ps.Commit());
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

function Remove-CdpFlag([string]$ArgLine) {
    return ($ArgLine -replace '(?:^|\s)--remote-debugging-port=\d+', '').Trim()
}

# 1. Stop running ncm-smtc / ncm-smtcw processes.
$procs = Get-Process -Name "ncm-smtc", "ncm-smtcw" -ErrorAction SilentlyContinue
if ($procs) {
    $procs | Stop-Process -Force
    Start-Sleep -Milliseconds 200
    Write-Host "[OK] Stopped ncm-smtc"
}

# 2. Remove ncm-smtc HKCU autostart and StartupApproved entries.
$runProps = Get-ItemProperty -Path $RunKeyPath -ErrorAction SilentlyContinue
if ($runProps -and ($runProps.PSObject.Properties.Name -contains "ncm-smtc")) {
    Remove-ItemProperty -Path $RunKeyPath -Name "ncm-smtc"
    Write-Host "[OK] Removed autostart (HKCU\...\Run\ncm-smtc)"
}
$approvedProps = Get-ItemProperty -Path $StartupApprovedKeyPath -ErrorAction SilentlyContinue
if ($approvedProps -and ($approvedProps.PSObject.Properties.Name -contains "ncm-smtc")) {
    Remove-ItemProperty -Path $StartupApprovedKeyPath -Name "ncm-smtc"
    Write-Host "[OK] Removed startup approval entry (HKCU\...\StartupApproved\Run\ncm-smtc)"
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
$shortcutBackups = @{}

if (Test-Path $StateFile) {
    try {
        $state = Get-Content -Raw $StateFile | ConvertFrom-Json
        foreach ($p in $state.patched_shortcuts) {
            if ($p -and (Test-Path $p)) {
                [void]$shortcutPaths.Add($p)
            }
        }
        if ($state.shortcut_backups) {
            foreach ($prop in $state.shortcut_backups.PSObject.Properties) {
                if ($prop.Value -and (Test-Path $prop.Value)) {
                    $shortcutBackups[$prop.Name] = [string]$prop.Value
                    if (Test-Path $prop.Name) {
                        [void]$shortcutPaths.Add($prop.Name)
                    }
                }
            }
        }
    } catch {
        # Fall back to directory scan only.
    }
}

$roots = @(
    (Join-Path $env:USERPROFILE "Desktop"),
    (Join-Path $env:PUBLIC "Desktop"),
    (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:APPDATA "Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar")
)
foreach ($root in $roots) {
    if (-not (Test-Path $root)) { continue }
    Get-ChildItem -Path $root -Recurse -Force -Filter "*.lnk" -ErrorAction SilentlyContinue | ForEach-Object {
        try {
            $info = [NcmUninstallShortcutHelper]::Read($_.FullName)
            if ($info.TargetPath -and ($info.TargetPath -match '(?i)\\cloudmusic\.exe$')) {
                [void]$shortcutPaths.Add($_.FullName)
            }
        } catch {}
    }
}

$skippedAdmin = @()
$touchedDirs = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)

foreach ($path in $shortcutPaths) {
    try {
        if ($shortcutBackups.ContainsKey($path) -and (Test-Path $shortcutBackups[$path])) {
            $origBytes = [System.IO.File]::ReadAllBytes($shortcutBackups[$path])
            [System.IO.File]::WriteAllBytes($path, $origBytes)
            [void]$touchedDirs.Add((Split-Path -Parent $path))
            Write-Host "[OK] Restored shortcut from backup: $path"
            continue
        }

        $info = [NcmUninstallShortcutHelper]::Read($path)
        $restoredArgs = Remove-CdpFlag $info.Arguments
        $canonicalAumid = [NcmUninstallShortcutHelper]::GetCanonicalAppUserModelId($info.TargetPath)
        $shouldClearAumid = (-not [string]::IsNullOrEmpty($info.AppUserModelId)) -and
            ($info.AppUserModelId.Equals($canonicalAumid, [System.StringComparison]::OrdinalIgnoreCase))

        if (($restoredArgs -ne $info.Arguments) -or $shouldClearAumid) {
            [NcmUninstallShortcutHelper]::RestoreInPlace($path, $restoredArgs, $shouldClearAumid)
            [void]$touchedDirs.Add((Split-Path -Parent $path))
            Write-Host "[OK] Restored shortcut: $path"
        }
    } catch [System.UnauthorizedAccessException] {
        $skippedAdmin += $path
        Write-Warning "Skipped system shortcut (run as Administrator to restore): $path"
    } catch {
        Write-Warning "Failed to restore shortcut ${path}: $($_.Exception.Message)"
    }
}

if ($touchedDirs.Count -gt 0) {
    [NcmUninstallShortcutHelper]::NotifyShell([string[]]@($touchedDirs))
}

# 5. Remove installed files.
if (Test-Path $InstallDir) {
    if ($skippedAdmin.Count -gt 0) {
        # Keep uninstall.ps1, install-state.json, and backups\ so an elevated re-run can finish restoring All-Users shortcuts.
        $exclude = @("uninstall.ps1", "install-state.json", "backups")
        if ($KeepLogs) { $exclude += @("*.log", "*.log.old") }
        Get-ChildItem -Path $InstallDir -Exclude $exclude | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "[OK] Removed binaries from $InstallDir (kept restore metadata for elevated re-run)"
    } elseif ($KeepLogs) {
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
    Write-Host "Note: Re-run .\uninstall.ps1 as Administrator to restore Public/All-Users shortcuts." -ForegroundColor Yellow
}
