# A Windows job object that kills everything the build started when the builder ends, however it ends.
#
# The build runs cmake, MSBuild and a dozen cl.exe compilers as children of this PowerShell. Closing the window, pressing
# Ctrl+C or ending PowerShell in Task Manager used to leave them compiling in the background (the VU1 files alone run for
# minutes each). Enter-BuildJob puts this process in a job with "kill on job close"; Windows closes the job's last handle when
# the process dies, and then ends every process that was started inside it. Children (and MSBuild's reusable nodes) inherit
# the job, so the whole tree goes.
#
# PowerShell 7 from the Microsoft Store (also what winget installs) is a packaged app, and Windows starts the children of
# such an app outside its job. There a thread puts them into the job itself a moment after they start.
#
# Disable-BuildJobKill turns the kill off again; Build-Drakan.ps1 calls it before it starts the finished game
# (-LaunchWhenDone), which must outlive the builder window.
if ($env:OS -eq 'Windows_NT' -and -not ('DrakanBuildJob' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class DrakanBuildJob {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct ProcessEntry {
        public uint Size, Usage, Id;
        public IntPtr Heap;
        public uint Module, Threads, Parent;
        public int Priority;
        public uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Name;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern int GetCurrentPackageFullName(ref int length, StringBuilder name);
    [DllImport("kernel32.dll")] static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint id);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32FirstW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32NextW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll")] static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool inside);
    [StructLayout(LayoutKind.Sequential)]
    struct BasicLimits {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct IoCounters { public ulong A, B, C, D, E, F; }
    [StructLayout(LayoutKind.Sequential)]
    struct ExtendedLimits {
        public BasicLimits Basic;
        public IoCounters Io;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObject(IntPtr attributes, string name);
    [DllImport("kernel32.dll")] static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref ExtendedLimits info, int length);
    [DllImport("kernel32.dll")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();

    const int ExtendedLimitInformation = 9;
    const uint KillOnJobClose = 0x2000;
    static IntPtr job = IntPtr.Zero;
    static volatile bool adopting;

    static bool Limit(uint flags) {
        var info = new ExtendedLimits();
        info.Basic.LimitFlags = flags;
        return SetInformationJobObject(job, ExtendedLimitInformation, ref info, Marshal.SizeOf(typeof(ExtendedLimits)));
    }

    // True when this process (and from now on its children) are in a kill-on-close job.
    public static bool Enter() {
        if (job != IntPtr.Zero) return true;
        IntPtr created = CreateJobObject(IntPtr.Zero, null);
        if (created == IntPtr.Zero) return false;
        job = created;
        if (!Limit(KillOnJobClose) || !AssignProcessToJobObject(job, GetCurrentProcess())) { job = IntPtr.Zero; return false; }
        const int NotPackaged = 15700;
        int length = 0;
        if (GetCurrentPackageFullName(ref length, null) != NotPackaged) {
            adopting = true;
            var thread = new Thread(() => { while (adopting) { try { Adopt(); } catch (Exception) { } Thread.Sleep(200); } });
            thread.IsBackground = true;
            thread.Start();
        }
        return true;
    }

    // Puts every descendant of this process that is not in the job yet into it.
    static void Adopt() {
        var children = new Dictionary<int, List<int>>();
        IntPtr snapshot = CreateToolhelp32Snapshot(2, 0);
        if (snapshot == new IntPtr(-1)) return;
        try {
            var entry = new ProcessEntry { Size = (uint)Marshal.SizeOf(typeof(ProcessEntry)) };
            for (bool more = Process32FirstW(snapshot, ref entry); more; more = Process32NextW(snapshot, ref entry)) {
                List<int> list;
                if (!children.TryGetValue((int)entry.Parent, out list)) children[(int)entry.Parent] = list = new List<int>();
                list.Add((int)entry.Id);
            }
        } finally { CloseHandle(snapshot); }
        using (var self = Process.GetCurrentProcess()) Adopt(self.Id, self.StartTime, children);
    }

    static void Adopt(int parent, DateTime parentStarted, Dictionary<int, List<int>> children) {
        List<int> list;
        if (!children.TryGetValue(parent, out list)) return;
        foreach (int id in list) {
            try {
                using (var process = Process.GetProcessById(id)) {
                    DateTime started = process.StartTime;
                    if (started < parentStarted) continue; // an older process whose parent's id was used again
                    bool inside;
                    if (IsProcessInJob(process.Handle, job, out inside) && !inside) AssignProcessToJobObject(job, process.Handle);
                    Adopt(id, started, children);
                }
            } catch (Exception) { } // it ended in between
        }
    }

    // Stops the job from killing its processes when it closes (the handle stays open until this process ends).
    public static bool Release() { adopting = false; return job != IntPtr.Zero && Limit(0); }
}
'@
}

# Makes the whole build tree end with this process. Returns $false (and the build goes on) where the job cannot be made.
function Enter-BuildJob {
    if ($env:OS -ne 'Windows_NT') { return $false }
    $ok = [DrakanBuildJob]::Enter()
    if (-not $ok) { Write-Warning 'Could not tie the compilers to this window: if you close it, stop the compilers in Task Manager.' }
    return $ok
}

function Disable-BuildJobKill {
    if ($env:OS -eq 'Windows_NT') { [void][DrakanBuildJob]::Release() }
}
