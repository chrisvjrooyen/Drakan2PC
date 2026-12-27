# Keeps a build going when the PC runs short of memory: slower first, then in smaller pieces, and it stops only last.
#
# 1. While the compilers run, a watcher thread looks at the free memory once a second. When it is critically low the
#    newest compilers are paused and their memory may be paged out; the oldest one always keeps running. They continue
#    one by one when memory is free again.
# 2. A compile that runs out of memory anyway is continued with fewer compilers (Get-BuildMemoryStep).
# 3. With one compiler left the VU1 slices, the largest files, compile in smaller chunks (PS2X_VU1_AOT_CHUNK). The size
#    that worked is kept in WORKDIR/build-memory.json, so the next build does not compile the slices again.
#
# Only processes in this build's own job object (Build-Job.ps1) are ever touched.
if ($env:OS -eq 'Windows_NT' -and -not ('DrakanBuildMemory' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;

public sealed class DrakanBuildMemory : IDisposable {
    [StructLayout(LayoutKind.Sequential)]
    struct MemoryStatus {
        public uint Length, Load;
        public ulong TotalPhys, AvailPhys, TotalCommit, AvailCommit, TotalVirtual, AvailVirtual, AvailExtended;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct ProcessEntry {
        public uint Size, Usage, Id;
        public IntPtr Heap;
        public uint Module, Threads, Parent;
        public int Priority;
        public uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Name;
    }
    [DllImport("kernel32.dll")] static extern bool GlobalMemoryStatusEx(ref MemoryStatus status);
    [DllImport("kernel32.dll")] static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint id);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32FirstW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32NextW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll")] static extern bool QueryInformationJobObject(IntPtr job, int infoClass, IntPtr info, int length, IntPtr returned);
    [DllImport("ntdll.dll")] static extern int NtSuspendProcess(IntPtr process);
    [DllImport("ntdll.dll")] static extern int NtResumeProcess(IntPtr process);
    [DllImport("psapi.dll")] static extern bool EmptyWorkingSet(IntPtr process);

    sealed class Worker { public Process Process; public DateTime Started; public bool Paused; }

    readonly string name, log;
    readonly ulong low, enough, stopSize;
    readonly int stopAfterMs;
    readonly bool echo;
    readonly Func<ulong> measure;
    readonly Dictionary<int, Worker> workers = new Dictionary<int, Worker>();
    readonly ManualResetEvent done = new ManualResetEvent(false);
    readonly Thread thread;
    Stopwatch alone;

    public int Pauses { get; private set; }
    public bool RanLow { get; private set; }
    public bool Stopped { get; private set; } // the last compiler was ended so that it can be compiled in smaller chunks
    public ulong LowestFree { get; private set; }

    public static ulong FreeBytes() {
        var status = new MemoryStatus { Length = (uint)Marshal.SizeOf(typeof(MemoryStatus)) };
        return GlobalMemoryStatusEx(ref status) ? Math.Min(status.AvailPhys, status.AvailCommit) : ulong.MaxValue;
    }
    public static ulong TotalBytes() {
        var status = new MemoryStatus { Length = (uint)Marshal.SizeOf(typeof(MemoryStatus)) };
        return GlobalMemoryStatusEx(ref status) ? status.TotalPhys : 0;
    }

    // stopSize 0: never end a compiler. measure: free bytes (tests); null reads the PC's.
    public DrakanBuildMemory(string name, ulong low, ulong enough, ulong stopSize, int stopAfterMs, int intervalMs,
                             string log, bool echo, Func<ulong> measure) {
        this.name = name; this.low = low; this.enough = enough; this.stopSize = stopSize; this.stopAfterMs = stopAfterMs;
        this.log = log; this.echo = echo; this.measure = measure ?? FreeBytes;
        LowestFree = ulong.MaxValue;
        thread = new Thread(() => {
            while (!done.WaitOne(intervalMs)) {
                try { Check(); } catch (Exception error) { Write("memory check: " + error.Message); }
            }
        });
        thread.IsBackground = true;
        thread.Start();
    }

    void Write(string text) {
        string line = "[memory] " + text;
        if (echo) Console.WriteLine(line);
        if (!string.IsNullOrEmpty(log)) try { File.AppendAllText(log, line + Environment.NewLine); } catch (Exception) { }
    }

    // Process ids in the job this process belongs to (Enter-BuildJob made it), so nobody else's compiler is touched.
    static HashSet<int> JobProcesses() {
        const int capacity = 4096, idList = 3;
        int bytes = 8 + capacity * IntPtr.Size;
        IntPtr buffer = Marshal.AllocHGlobal(bytes);
        try {
            var ids = new HashSet<int>();
            if (!QueryInformationJobObject(IntPtr.Zero, idList, buffer, bytes, IntPtr.Zero)) return ids;
            int count = Marshal.ReadInt32(buffer, 4);
            for (int i = 0; i < count; ++i) ids.Add((int)Marshal.ReadIntPtr(buffer, 8 + i * IntPtr.Size).ToInt64());
            return ids;
        } finally { Marshal.FreeHGlobal(buffer); }
    }

    // The compilers that do the work. cl /MP starts one cl per file and only waits: that parent must not count as the
    // one that keeps running.
    void Refresh() {
        var job = JobProcesses();
        var parents = new Dictionary<int, int>();
        IntPtr snapshot = CreateToolhelp32Snapshot(2, 0);
        if (snapshot == new IntPtr(-1)) return;
        try {
            var entry = new ProcessEntry { Size = (uint)Marshal.SizeOf(typeof(ProcessEntry)) };
            for (bool more = Process32FirstW(snapshot, ref entry); more; more = Process32NextW(snapshot, ref entry))
                if (string.Equals(entry.Name, name, StringComparison.OrdinalIgnoreCase) && job.Contains((int)entry.Id))
                    parents[(int)entry.Id] = (int)entry.Parent;
        } finally { CloseHandle(snapshot); }
        var waiting = new HashSet<int>(parents.Values.Where(parents.ContainsKey));
        foreach (int id in workers.Keys.ToList()) {
            var known = workers[id];
            if (known.Process.HasExited || (waiting.Contains(id) && !known.Paused)) { known.Process.Dispose(); workers.Remove(id); }
        }
        foreach (int id in parents.Keys) {
            if (waiting.Contains(id) || workers.ContainsKey(id)) continue;
            try {
                var process = Process.GetProcessById(id);
                IntPtr keep = process.Handle; // held open: the id cannot be reused while the compiler is paused
                workers[id] = new Worker { Process = process, Started = process.StartTime };
            } catch (Exception) { } // it ended in between
        }
    }

    void Check() {
        ulong free = measure();
        LowestFree = Math.Min(LowestFree, free);
        Refresh();
        var running = workers.Values.Where(w => !w.Paused).OrderBy(w => w.Started).ToList();
        var paused = workers.Values.Where(w => w.Paused).OrderBy(w => w.Started).ToList();
        if (paused.Count > 0 && (running.Count == 0 || free >= enough)) {
            NtResumeProcess(paused[0].Process.Handle);
            paused[0].Paused = false;
            Write("continuing a paused compiler, " + Mb(free) + " MB free");
            return;
        }
        if (free >= low) { alone = null; return; }
        RanLow = true;
        // Half of the limit gone within a second or two: pause all but the oldest at once.
        int pause = running.Count <= 1 ? 0 : free < low / 2 ? running.Count - 1 : 1;
        foreach (var worker in running.AsEnumerable().Reverse().Take(pause)) {
            if (NtSuspendProcess(worker.Process.Handle) != 0) continue;
            worker.Paused = true;
            ++Pauses;
            EmptyWorkingSet(worker.Process.Handle);
            Write("low memory, " + Mb(free) + " MB free: pausing a compiler, " + (running.Count - 1) + " or fewer keep running");
        }
        if (running.Count != 1 || stopSize == 0) { alone = null; return; }
        // One compiler left and still no memory. Only a large one is worth ending: a small one is not the cause.
        var last = running[0].Process;
        last.Refresh();
        if ((ulong)last.PrivateMemorySize64 < stopSize) { alone = null; return; }
        if (alone == null) { alone = Stopwatch.StartNew(); return; }
        if (alone.ElapsedMilliseconds < stopAfterMs) return;
        Write("still low with one compiler: stopping it to continue in smaller chunks");
        Stopped = true;
        alone = null;
        last.Kill();
    }

    static ulong Mb(ulong bytes) { return bytes >> 20; }

    public void Dispose() {
        done.Set();
        thread.Join();
        foreach (var worker in workers.Values) {
            if (worker.Paused) NtResumeProcess(worker.Process.Handle);
            worker.Process.Dispose();
        }
        workers.Clear();
    }
}
'@
}

# Critically low, in bytes: 8 % of the memory, between 768 MB and 2 GB. Every number is 64-bit: 768MB alone is an Int32,
# and [Math]::Max then takes Int32 for both and fails from 25 GB of memory on (issue 60).
function Get-BuildMemoryLimit([uint64]$TotalBytes) {
    [Math]::Min([uint64]2GB, [Math]::Max([uint64]768MB, [uint64]($TotalBytes * 0.08)))
}

# Starts the watcher, or returns $null where this build has no job of its own. -CanChunk: smaller chunks are still
# possible, so a large last compiler may be ended after 30 seconds without memory.
function Start-BuildMemoryWatch([string]$Log, [switch]$Echo, [switch]$CanChunk) {
    if ($env:OS -ne 'Windows_NT' -or -not [DrakanBuildJob]::Enter()) { return $null }
    $low = Get-BuildMemoryLimit ([DrakanBuildMemory]::TotalBytes()) # compilers continue at twice that
    $stop = if ($CanChunk) { [uint64]1.5GB } else { [uint64]0 }
    [DrakanBuildMemory]::new('cl.exe', $low, 2 * $low, $stop, 30000, 1000, $Log, [bool]$Echo, $null)
}

# Did the compile fail for lack of memory? C1060 heap space, C1002 heap space in pass 2, C1076 internal heap limit,
# C3859 no memory for a file, LNK1102, or an internal error (C1001) or lost compiler (D8040) while memory was low.
function Test-BuildOutOfMemory([string]$ErrorText, [bool]$RanLow, [bool]$Stopped) {
    if ($Stopped -or $ErrorText -match '\b(C1060|C1002|C1076|C3859|LNK1102)\b|out of memory|bad_alloc|paging file is too small') {
        return $true
    }
    $RanLow -and $ErrorText -match '\b(C1001|D8040|MSB6006)\b'
}

# What to try after a compile without enough memory: fewer compilers, then smaller VU1 chunks. $null: nothing is left.
# -Stopped: one compiler was too large on its own, so fewer of them would not help. -SlicesDone: every VU1 slice is
# compiled, so smaller chunks would only compile them again; a stopped compiler then simply gets another run.
function Get-BuildMemoryStep([int]$Jobs, [int]$CompilerProcesses, [int]$VuChunk, [switch]$Stopped, [switch]$SlicesDone) {
    $next = [pscustomobject]@{ Jobs = $Jobs; CompilerProcesses = $CompilerProcesses; VuChunk = $VuChunk }
    if (-not $Stopped -and $Jobs * $CompilerProcesses -gt 1) {
        $next.Jobs = 1
        if ($Jobs -eq 1) { $next.CompilerProcesses = [Math]::Max(1, [int][Math]::Floor($CompilerProcesses / 2)) }
        return $next
    }
    $next.Jobs = $next.CompilerProcesses = 1
    if ($SlicesDone) { if ($Stopped) { return $next } else { return $null } }
    if ($VuChunk -eq 0) { $next.VuChunk = 8 }
    elseif ($VuChunk -gt 2) { $next.VuChunk = [Math]::Max(2, [int][Math]::Floor($VuChunk / 2)) }
    else { return $null }
    $next
}

# The chunk size an earlier build of this folder needed. It wins over a larger request; whole blocks (0) are the
# player's own choice and stay. Delete WORKDIR/build-memory.json to go back.
function Get-BuildVuChunk([string]$WorkDir, [int]$Requested) {
    $file = Join-Path $WorkDir 'build-memory.json'
    if ($Requested -eq 0 -or -not (Test-Path -LiteralPath $file -PathType Leaf)) { return $Requested }
    try { $saved = [int](Get-Content -LiteralPath $file -Raw | ConvertFrom-Json).vuChunk } catch { return $Requested }
    if ($saved -ge 1 -and $saved -lt $Requested) { $saved } else { $Requested }
}

function Save-BuildVuChunk([string]$WorkDir, [int]$VuChunk) {
    @{ vuChunk = $VuChunk } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $WorkDir 'build-memory.json')
}
