param(
    [Parameter(Mandatory=$true)][string]$IsoPath,
    [string]$RepoRoot = (Join-Path $PSScriptRoot '../..'),
    [ValidateSet('native','windows','linux','web','android')][string]$TargetPlatform = 'native',
    [ValidateSet('arm64-v8a','x86_64')][string]$AndroidAbi = 'arm64-v8a',
    # Applied when the build folder is configured; pass it again to switch an existing WorkDir.
    [string]$RuntimeSource,
    [string]$ConfigTemplate,
    [string]$WorkDir,
    [string]$Compiler,
    [string]$ToolWorkDir,
    # Playable folder, cleaned and refilled from the fresh build on every run (default <repo>/dist/DrakanPC).
    [string]$DistDirectory,
    # Stage a native release rebuild beside the existing play folder and publish it as a unit.
    [switch]$TransactionalUpdate,
    [string]$ExpectedInstalledRelease,
    # Explicit private mod pack source to install; existing mods survive ordinary rebuilds.
    [string]$ModDirectory,
    # Optional local catalog of verified migrations for the installed Order of the Flame pack.
    [string]$OotfSaveMigrations,
    [switch]$NoDist,
    [string]$Python = 'python',
    # NVIDIA options. A DLSS SDK at <repo>/tools/dlss/dlss_sdk is picked up automatically; pass -DlssSdkDirectory for
    # another location or -NoNvidia to build without DLSS.
    [string]$DlssSdkDirectory,
    # Accept the NVIDIA RTX SDKs licence and download the public DLSS SDK from NVIDIA (fetch_dlss_sdk.py) when
    # <repo>/tools/dlss/dlss_sdk is missing. Never needed for a build without DLSS.
    [switch]$AcceptNvidiaDlssLicense,
    [switch]$NoNvidia,
    # NVIDIA Streamline SDK for DLSS Frame Generation. One at <repo>/tools/dlss/streamline is picked up automatically;
    # without it the build has no DLSS Frame Generation. -AcceptNvidiaStreamlineLicense accepts the licences in it and
    # downloads the pinned release from NVIDIA (fetch_streamline_sdk.py). -NoNvidia leaves it out too.
    [string]$StreamlineSdkDirectory,
    [switch]$AcceptNvidiaStreamlineLicense,
    # AMD FSR (any Direct3D 12 GPU). An FSR SDK at <repo>/tools/fsr/ffx_sdk is picked up automatically; pass
    # -FsrSdkDirectory for another location or -NoFsr to build without it. -AcceptAmdFsrLicense accepts AMD's licence and
    # downloads the pinned SDK files from AMD (fetch_fsr_sdk.py) when they are missing.
    [string]$FsrSdkDirectory,
    [switch]$AcceptAmdFsrLicense,
    [switch]$NoFsr,
    # Pre-fetched third-party sources for an offline build: raylib/ and the FFmpeg prebuilt zip. The builder kit ships
    # them in <repo>/deps, which is used automatically when present.
    [string]$DependencyDirectory,
    # Optional shared HD pack. Otherwise reuse local/textures or the existing Windows play folder.
    [string]$TextureDirectory,
    # Windows logical-processor bitmask (hex, e.g. 0xFFF); empty keeps the inherited affinity.
    [string]$CpuAffinity = '',
    # MSBuild projects built in parallel.
    [ValidateRange(1,16)][int]$Jobs = 2,
    # Compile the four VU1 AOT slices one after another instead of in parallel. Only needed with whole-block slices
    # (PS2X_VU1_AOT_CHUNK=0), which take up to ~17 GB each in cl; the default chunked slices take ~2 GB.
    [switch]$SerialVuSlices,
    # VU1 AOT blocks longer than this many pairs compile as out-of-line chunks of it (CMake PS2X_VU1_AOT_CHUNK). 8: ~2 GB
    # per slice in cl. 0 compiles whole blocks: up to ~17 GB and 10-20 min per slice, so it also implies -SerialVuSlices.
    # Measured: no difference in VU1 speed (docs/journal/2026-11-06/vu1-compile-cost.md).
    [ValidateRange(0, 64)][int]$VuChunk = 8,
    # Compile without warnings (CMake DRAKAN_COMPILER_WARNINGS=OFF) so the console shows progress and errors only.
    # Applied when the build folder is configured; later -Incremental runs keep the setting.
    [switch]$NoWarnings,
    # Player console: numbered steps, a progress bar with the elapsed time and a counter of compiled files instead of
    # the tools' own output, which goes to <WorkDir>-output.log (e.g. build/game-output.log).
    [switch]$Progress,
    [ValidateSet('auto', 'en', 'de', 'fr', 'it', 'es')][string]$Language,
    [switch]$Plain,
    # Compiler processes per project (cl /MP). The generated game code is 83 files of up to 3 MB in one project, so this is
    # what decides a full build's length: 1 compiles them one after another. Default: half the logical cores (of -CpuAffinity's, when set), at most 4 (the largest generated files use about 1.3 GB per compiler process; the VU1 AOT slices ~1.9 GB).
    # Total compiler load is about Jobs x CompilerProcesses; use 1 to keep the machine free for other work.
    [ValidateRange(1,32)][int]$CompilerProcesses = [Math]::Max(1, [Math]::Min(4, [int]([Environment]::ProcessorCount / 2))),
    [switch]$PrepareOnly,
    [switch]$GenerateOnly,
    [switch]$SourceOnly,
    # Reuse an existing WorkDir: skip ISO extraction, rerun the recompiler only when its inputs changed,
    # then let CMake/MSBuild rebuild just the changed sources and relink. -Regenerate forces the recompile.
    [switch]$Incremental,
    # Build with Ninja in a Windows MSVC x64 developer environment.
    [switch]$WindowsNinja,
    [switch]$Regenerate,
    # Skip making the multiplayer menu's map pictures (scripts/harness/map_previews.py runs the game briefly per map).
    [switch]$NoMapPictures,
    # Also make the pictures of the PC Settings help panel (scripts/harness/setting_shots.py: about 100 short game runs
    # the first time, none once they exist; delete previews/settings in the play folder to make them again).
    [switch]$SettingPictures
)
$ErrorActionPreference = 'Stop'
$windowsHost = [OperatingSystem]::IsWindows()
$androidBuild = $TargetPlatform -eq 'android'
if ($WindowsNinja -and (-not $windowsHost -or $TargetPlatform -eq 'web' -or $TargetPlatform -eq 'linux' -or $androidBuild)) {
    throw '-WindowsNinja requires a native Windows build.'
}
. (Join-Path $PSScriptRoot 'powershell/Build-Affinity.ps1')
. (Join-Path $PSScriptRoot 'powershell/Build-Progress.ps1')
Initialize-BuildConsole $Language -Plain:$Plain
. (Join-Path $PSScriptRoot 'powershell/Build-Textures.ps1')
. (Join-Path $PSScriptRoot 'Build-Recovery.ps1')
. (Join-Path $PSScriptRoot 'powershell/Build-Job.ps1')
[void](Enter-BuildJob) # no-op when Build-Drakan.ps1 already did
. (Join-Path $PSScriptRoot 'powershell/Build-Memory.ps1')
if ($CpuAffinity -and (-not $windowsHost -or $TargetPlatform -eq 'web')) {
    throw '-CpuAffinity supports native Windows builds only; Linux/WSL/browser builds keep their platform defaults.'
}
# Validate before extraction or any other build work.
if ($CpuAffinity) { Resolve-BuildAffinity $CpuAffinity | Out-Null }
# The default above counts every logical core; with a mask only the selected ones run the compilers.
if ($CpuAffinity -and -not $PSBoundParameters.ContainsKey('CompilerProcesses')) {
    $CompilerProcesses = [Math]::Max(1, [Math]::Min(4, [int][Math]::Floor((Get-BuildAffinityCount $CpuAffinity) / 2)))
}
if ($TargetPlatform -eq 'native') { $TargetPlatform = if ($windowsHost) { 'windows' } else { 'linux' } }
$webBuild = $TargetPlatform -eq 'web'
if ($TransactionalUpdate -and ($webBuild -or $androidBuild -or -not $DistDirectory -or $NoDist -or $PrepareOnly -or $GenerateOnly -or
    $SourceOnly -or ($windowsHost -and -not $Incremental))) {
    throw 'A transactional update needs a native build and an explicit play folder. Windows updates reuse a prepared build.'
}
if ($OotfSaveMigrations) {
    if ($webBuild -or $androidBuild -or $NoDist -or $PrepareOnly -or $GenerateOnly -or $SourceOnly) {
        throw '-OotfSaveMigrations requires a native play folder deployment.'
    }
    $OotfSaveMigrations = (Resolve-Path -LiteralPath $OotfSaveMigrations).Path
}
if ($webBuild -and $windowsHost) {
    foreach ($option in $PSBoundParameters.Keys) {
        if ($option -notin @('IsoPath','RepoRoot','TargetPlatform','WorkDir','Jobs','Incremental','TextureDirectory')) {
            throw "The Windows-to-WSL browser entry does not accept -$option. Pass advanced options to Build-LocalGame.ps1 inside WSL."
        }
    }
    if (-not (Get-Command wsl -ErrorAction SilentlyContinue)) { throw 'Browser compilation needs an x86-64 Linux toolchain. Install WSL Ubuntu, then rerun this command.' }
    $distributions = @(& wsl --list --quiet | ForEach-Object { ($_ -replace '\x00','').Trim() } | Where-Object { $_ })
    $distribution = $distributions | Where-Object { $_ -eq 'Ubuntu' } | Select-Object -First 1
    if (-not $distribution) { $distribution = $distributions | Where-Object { $_ -like 'Ubuntu-*' -or $_ -eq 'Debian' } | Select-Object -First 1 }
    $wslTargetArgs = if ($distribution) { @('--distribution',$distribution) } else { @() }
    $nativeRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
    $nativeIso = (Resolve-Path -LiteralPath $IsoPath).Path
    function Convert-WslPath([string]$Path) {
        $converted = & wsl @wslTargetArgs --exec wslpath -a -u ([IO.Path]::GetFullPath($Path))
        if ($LASTEXITCODE -ne 0) { throw 'Cannot translate the build path into WSL. Ensure an Ubuntu distribution is installed.' }
        return ($converted | Out-String).Trim()
    }
    $linuxRoot = Convert-WslPath $nativeRoot
    $linuxIso = Convert-WslPath $nativeIso
    $wslArgs = $wslTargetArgs + @('--exec','bash',"$linuxRoot/scripts/buildtool/Build-Drakan.sh",$linuxIso,'--web','--jobs',"$Jobs")
    if ($WorkDir) { $wslArgs += @('--work-dir',(Convert-WslPath $WorkDir)) }
    if ($TextureDirectory) { $wslArgs += @('--texture-dir',(Convert-WslPath $TextureDirectory)) }
    & wsl @wslArgs
    if ($LASTEXITCODE -ne 0) { throw 'The browser build in WSL failed; see the tool output above.' }
    return
}
if (-not ($webBuild -or $androidBuild) -and (($TargetPlatform -eq 'windows') -ne $windowsHost)) { throw 'Run native builds on the selected operating system (Linux may use WSL).' }
if (-not $windowsHost -and -not [OperatingSystem]::IsLinux()) { throw 'Native player builds support Windows and Linux.' }
if (-not $windowsHost -and -not $PSBoundParameters.ContainsKey('Python')) { $Python = 'python3' }
$platformSuffix = if ($androidBuild) { '-android' } elseif ($webBuild) { '-web' } elseif ($windowsHost) { '' } else { '-linux' }
$gameName = if ($webBuild) { 'drakan.js' } elseif ($windowsHost) { 'drakan.exe' } else { 'drakan' }
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
$IsoPath = (Resolve-Path -LiteralPath $IsoPath).Path
if (-not $WorkDir) { $WorkDir = Join-Path $RepoRoot 'build/local-game' }
$WorkDir = [IO.Path]::GetFullPath($WorkDir)
# One writer per build tree; game instances do not take this lock.
New-Item -ItemType Directory -Force -Path (Split-Path $WorkDir) | Out-Null
try {
    $buildWriterLock = [IO.File]::Open("$WorkDir.build.lock", [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
} catch {
    throw "Another build owns $WorkDir. Wait for it to finish before rebuilding this tree."
}
$affinityState = $null
$playLock = $null
$playUpdate = $null
$updateGuard = $null
$updateStarted = $false
$updatePublished = $false
$previousElf = $null
$configuredTextureDirectory = $TextureDirectory
try {
$affinityState = Enter-BuildAffinity $CpuAffinity

if ($Incremental) {
    if (-not (Test-Path -LiteralPath (Join-Path $WorkDir 'local-input.json') -PathType Leaf)) {
        throw "$WorkDir is not a prepared build directory; run a full build into it first (without -Incremental)."
    }
    # Trees from before the single CMake root (2026-10-22) cannot be reconfigured in place.
    foreach ($cache in "runtime-build$platformSuffix/CMakeCache.txt","compiler$(if ($windowsHost) { '' } else { '-linux' })/cmake/CMakeCache.txt") {
        $cache = Join-Path $WorkDir $cache
        if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) { continue }
        $configuredRoot = (Select-String -LiteralPath $cache -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$').Matches.Groups[1].Value
        if ([IO.Path]::GetFullPath($configuredRoot) -ne [IO.Path]::GetFullPath($RepoRoot)) {
            throw "$cache was configured from $configuredRoot, not the repo root; do a full build into a fresh WorkDir."
        }
    }
} elseif (Test-Path -LiteralPath $WorkDir) {
    throw 'Choose a fresh private WorkDir (or pass -Incremental to rebuild an existing one); existing files are never removed.'
}
if (-not $ConfigTemplate) {
    $defaultConfig = Join-Path $RepoRoot 'configs/drakan.toml'
    if (Test-Path -LiteralPath $defaultConfig -PathType Leaf) { $ConfigTemplate = $defaultConfig }
}
if (-not $PrepareOnly) {
    if (-not $ConfigTemplate) { throw 'Missing configs/drakan.toml. Integrate the validated public metadata template or pass ConfigTemplate.' }
    if (-not $GenerateOnly -and -not (Test-Path -LiteralPath (Join-Path $RepoRoot 'scripts/prepare_local_runtime.py') -PathType Leaf)) {
        throw 'Missing scripts/prepare_local_runtime.py; integrate the local ELF-to-runtime generator.'
    }
}
if ($ConfigTemplate) { $ConfigTemplate = (Resolve-Path -LiteralPath $ConfigTemplate).Path }
if (-not $RuntimeSource) { $RuntimeSource = Join-Path $RepoRoot 'ps2recomp' }
$RuntimeSource = (Resolve-Path -LiteralPath $RuntimeSource).Path
if ($RuntimeSource -ne (Resolve-Path -LiteralPath (Join-Path $RepoRoot 'ps2recomp')).Path) {
    throw 'RuntimeSource must be the in-repo ps2recomp/ directory: the game is built from the single root CMakeLists.txt.'
}
$outputLog = Join-Path (Split-Path $WorkDir) "$(Split-Path $WorkDir -Leaf)-output.log"
New-Item -ItemType Directory -Force -Path (Split-Path $WorkDir) | Out-Null
if ($Progress) { Set-Content -LiteralPath $outputLog -Value "Build-LocalGame.ps1 $(Get-Date -Format s)" }
$stepCount = if ($PrepareOnly) { 1 } elseif ($GenerateOnly) { 2 } elseif ($SourceOnly) { 3 } elseif ($androidBuild) { 4 } else { 6 }
$step = 0
$stepStarted = $null
function Complete-BuildStep {
    if ($Progress -and $script:stepStarted) {
        Write-BuildAccent ('  {0} - {1}' -f (Get-BuildText 'progress_complete'), (Format-Duration ((Get-Date) - $script:stepStarted))) Green
    }
}
function Write-BuildStep([string]$Text) {
    $script:stageNote = ''
    Complete-BuildStep
    $script:step++
    $script:stepStarted = Get-Date
    $script:stepTitle = "[$script:step/$stepCount] $(Get-BuildText "step_$script:step")"
    # Build-Drakan.ps1 reads this after a failure to decide whether a less parallel retry can help.
    $global:DrakanBuildStep = $Text
    # The next "Rebuild Drakan" reads this to say where an interrupted build stopped (Build-Progress.ps1).
    Write-BuildState $WorkDir @{ step = $script:step; steps = $stepCount; title = $Text; status = 'running' }
    if ($Progress) {
        Write-BuildHeading $script:stepTitle
        Add-Content -LiteralPath $outputLog -Value "`n$script:stepTitle"
    }
}
# A named stage inside a long step ("Making the multiplayer map pictures"): printed on the console and logged, and shown on
# the progress bar until the next stage starts, so a long step never shows only a clock.
$script:stageNote = ''
function Write-Stage([string]$Text, [string]$Detail = '') {
    $script:stageNote = $Text
    if ($Progress) {
        Write-Host "  $Text"
        Add-Content -LiteralPath $outputLog -Value $Text
    } else { Write-Host $Text }
    # An explanation for the console only (the bar shows just the stage name).
    if ($Detail) {
        Write-Host "    $Detail"
        if ($Progress) { Add-Content -LiteralPath $outputLog -Value $Detail }
    }
}
# Developer details: on the console normally, only in the output log with -Progress.
function Write-Detail([string]$Text) {
    if ($Progress) { Add-Content -LiteralPath $outputLog -Value $Text } else { Write-Host $Text }
}
# With -Progress the tool's output goes to the output log; the console shows a progress bar with the elapsed time and
# (for the compile, via -CompileTotal) a count of finished files. A failure prints a short excerpt.
function Invoke-Logged([string]$Program, [string[]]$Arguments, [int]$CompileTotal = -1) {
    $info = [Diagnostics.ProcessStartInfo]::new((Get-Command $Program -CommandType Application | Select-Object -First 1).Source)
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $info.WorkingDirectory = (Get-Location).Path
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $log = [IO.StreamWriter]::new($outputLog, $true, [Text.UTF8Encoding]::new($false))
    $log.WriteLine("`n> $Program $($Arguments -join ' ')")
    $tail = [Collections.Generic.Queue[string]]::new()
    $errors = [Collections.Generic.List[string]]::new()
    $started = Get-Date
    $showProgress = -not $script:PlainBuildConsole -and (Test-BuildTerminal) -and $ProgressPreference -ne 'SilentlyContinue'
    $pollMs = if ($showProgress) { 180 } else { 1000 }
    $nextFrame = $nextStatus = $nextPlain = $plainHeartbeat = $started
    $lastPlainCount = -1
    $lastPlainSource = $activeSource = ''
    $status = ''
    $percent = -1
    $done = 0
    $frame = 0
    $watch = $null
    $tracker = $null
    if ($CompileTotal -ge 0) {
        $timesFile = Join-Path $WorkDir 'compile-times.json'
        $measured = @{}
        if (Test-Path -LiteralPath $timesFile -PathType Leaf) {
            try { $measured = Get-Content -LiteralPath $timesFile -Raw | ConvertFrom-Json -AsHashtable } catch { $measured = @{} }
        }
        if ($VuChunk -eq 0) {
            # Whole-block slices: about 10 minutes each on a fast PC unless this PC has measured them.
            foreach ($slice in 0..3) { if (-not $measured.ContainsKey("ps2_vu1_aot_$slice.cpp")) { $measured["ps2_vu1_aot_$slice.cpp"] = 600 } }
        }
        $tracker = New-CompileTracker $script:compilePlan ($Jobs * $CompilerProcesses) $measured
        if ($script:compilePlan.Count) { $watch = New-CompileOutputWatch $script:compilePlan }
    }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stderr = $process.StandardError.ReadToEndAsync()
        $pending = $null
        while ($true) {
            if (-not $pending) { $pending = $process.StandardOutput.ReadLineAsync() }
            if ($pending.Wait($pollMs)) {
                $line = $pending.Result
                if ($null -eq $line) {
                    if ($process.WaitForExit($pollMs)) { break }
                } else {
                    $pending = $null
                    $log.WriteLine($line)
                    $tail.Enqueue($line)
                    if ($tail.Count -gt 40) { [void]$tail.Dequeue() }
                    if ($line -match '\b(fatal )?error [A-Z]+\d+:|^CMake Error') {
                        if ($errors.Count -lt 20 -and -not $errors.Contains($line.Trim())) { $errors.Add($line.Trim()) }
                    } elseif ($tracker) {
                        $sourceName = Get-CompileSourceName $line
                        if ($sourceName) { Add-CompileStart $tracker $sourceName (Get-Date) }
                    }
                }
            }
            $now = Get-Date
            if ($now -lt $nextFrame) { continue }
            $elapsed = $now - $started
            if ($now -ge $nextStatus) {
                $nextStatus = $now.AddSeconds(1)
                $log.Flush()
                $clock = '{0:00}:{1:00}:{2:00}' -f [int][Math]::Floor($elapsed.TotalHours), $elapsed.Minutes, $elapsed.Seconds
                $status = Get-BuildText 'progress_elapsed' @($clock)
                if ($script:stageNote) { $status += " | $($script:stageNote)" }
                if ($tracker) {
                    Update-CompileTracker $tracker $now | Out-Null
                    $oldest = Get-OldestCompile $tracker
                    $activeSource = [string]$oldest.Name
                    if ($watch) { Update-CompileOutputWatch $watch }
                    $done = if ($watch) { $watch.Finished } else { $tracker.Finished }
                    $total = if ([Math]::Max($done, $tracker.Started) -le $CompileTotal) { $CompileTotal } else { 0 }
                    if ($total -gt 0) { $percent = [Math]::Min(99, [int][Math]::Floor(100 * $done / $total)) }
                    else { $percent = -1 }
                    $status = if (-not $total -and -not $done -and -not $tracker.Started) {
                        Get-BuildText 'progress_checking' @($clock)
                    } else { Format-ProgressStatus $done $total $clock $oldest $now }
                }
            }
            if ($showProgress) {
                Write-BuildProgressFrame $frame $percent $status
                $frame++
                $nextFrame = $now.AddMilliseconds($pollMs)
            } elseif ($now -ge $plainHeartbeat -or ($now -ge $nextPlain -and
                ($done -ne $lastPlainCount -or $activeSource -ne $lastPlainSource))) {
                Write-Host "  $status"
                $lastPlainCount = $done
                $lastPlainSource = $activeSource
                $nextPlain = $now.AddSeconds(3)
                $plainHeartbeat = $now.AddSeconds(15)
            }
        }
        $process.WaitForExit()
        if ($tracker) { Update-CompileTracker $tracker (Get-Date) | Out-Null }
        $errorText = $stderr.Result
        if ($errorText) { $log.WriteLine($errorText) }
    } finally {
        $log.Dispose()
        if ($tracker -and $tracker.Durations.Count) {
            # Remember how long the slow files took on this PC: the next build's estimates use them.
            foreach ($name in $tracker.Durations.Keys) { if ($tracker.Durations[$name] -ge 60) { $measured[$name] = $tracker.Durations[$name] } }
            try { $measured | ConvertTo-Json | Set-Content -LiteralPath $timesFile } catch { Write-Verbose "compile-times.json: $_" }
        }
        if ($showProgress) { Clear-BuildProgressFrame }
    }
    if ($process.ExitCode) {
        Write-BuildHeading (Get-BuildText 'step_stopped' @($script:stepTitle)) Red
        $excerpt = if ($errors.Count) { $errors | Select-Object -First 12 }
            elseif ($errorText) { $errorText.TrimEnd() -split "`r?`n" | Select-Object -Last 12 }
            else { $tail | Select-Object -Last 12 }
        $excerpt | ForEach-Object { Write-Host "  $_" }
        Write-BuildValue (Get-BuildText 'tool_output') $outputLog
        throw (Get-BuildText 'tool_failed' @((Split-Path $Program -Leaf), $process.ExitCode))
    }
    if ($watch) {
        Update-CompileOutputWatch $watch
        Write-BuildValue (Get-BuildText 'progress_files_completed') $watch.Finished
    }
}
function Invoke-Checked([string]$Program, [string[]]$Arguments, [int]$CompileTotal = -1) {
    if ($Progress) { Invoke-Logged $Program $Arguments $CompileTotal; return }
    & $Program @Arguments
    if ($LASTEXITCODE) { throw "$Program failed ($LASTEXITCODE)" }
}
Write-BuildStep 'Reading the game from the ISO'
$prepare =@((Join-Path $PSScriptRoot 'prepare_iso.py'),'--iso',$IsoPath,'--output-directory',$WorkDir,'--repo-root',$RepoRoot)
if ($ConfigTemplate) { $prepare += @('--config-template',$ConfigTemplate) }
if ($Incremental) { $prepare += '--refresh-config' }
Invoke-Checked $Python $prepare
# The disc region prepare_iso.py detected (SYSTEM.CNF BOOT2): PAL SCES_500.06 or USA SCUS_971.28. WorkDirs prepared
# before regions existed have no "region" and are PAL. See docs/reference/regions.md.
$localInput = Get-Content -LiteralPath (Join-Path $WorkDir 'local-input.json') -Raw | ConvertFrom-Json
$gameRegion = if ($localInput.region) { [string]$localInput.region } else { 'pal' }
$regionProfile = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'regions.json') -Raw | ConvertFrom-Json).regions.$gameRegion
if (-not $regionProfile) { throw "Unknown disc region '$gameRegion' in $WorkDir/local-input.json" }
$bootElf = Join-Path $WorkDir $regionProfile.boot
Write-Detail "Disc: $($regionProfile.label)$(if ($regionProfile.status -ne 'validated') { " ($($regionProfile.status): docs/reference/regions.md)" })"
if ($PrepareOnly) { Complete-BuildStep; return }
if ($androidBuild -and -not ($GenerateOnly -or $SourceOnly)) {
    # Keep the terminal attached: Android's sdkmanager needs to present first-run license prompts.
    # Both the guided Windows builder and the regular CLI enter here before expensive recompilation.
    $androidBuilder = Join-Path $PSScriptRoot 'build_android.py'
    & $Python -u $androidBuilder --provision --work-dir $WorkDir
    if ($LASTEXITCODE) { throw 'Android build tools are not ready. Check the setup output above and retry.' }
}
if (-not ($androidBuild -or $GenerateOnly -or $SourceOnly)) {
    # A checkout cloned without --recursive, or GitHub's 'Source code' archive, has no formats submodule
    # (character_motion.py needs it for the play folder); fetch_formats.py checks it out or downloads the
    # pinned revision. Checked here, before the long compile, so a missing submodule fails fast.
    Invoke-Checked $Python @('-I',(Join-Path $PSScriptRoot 'fetch_formats.py'),'--repo-root',$RepoRoot)
}
if (-not ($androidBuild -or $NoDist -or $GenerateOnly -or $SourceOnly)) {
    # A non-PAL build gets its own play folder so it never replaces the PAL one (dist/DrakanPC-usa).
    $regionSuffix = if ($gameRegion -eq 'pal') { '' } else { "-$gameRegion" }
    if (-not $DistDirectory) { $DistDirectory = Join-Path $RepoRoot "dist/DrakanPC$regionSuffix$platformSuffix" }
    $DistDirectory = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($DistDirectory))
    $separator = [IO.Path]::DirectorySeparatorChar
    $comparison = [StringComparison]::OrdinalIgnoreCase
    if ($DistDirectory -eq $WorkDir -or $DistDirectory.StartsWith($WorkDir + $separator, $comparison)) {
        throw 'DistDirectory must be outside WorkDir.'
    }
    if ($DistDirectory -eq [IO.Path]::GetPathRoot($DistDirectory) -or $DistDirectory -eq $RepoRoot) {
        throw 'DistDirectory cannot be a filesystem root or the source checkout.'
    }
    if (-not $webBuild) {
        $playLock = Enter-BuildPlayLock $DistDirectory
        $playUpdate = Get-BuildPlayUpdate $DistDirectory $gameName
        Restore-BuildPlayUpdate $playUpdate
        if ($TransactionalUpdate) {
            $playPrefix = $DistDirectory + $separator
            foreach ($source in $IsoPath,$WorkDir,$RepoRoot) {
                if ($source.StartsWith($playPrefix, $comparison)) {
                    throw 'Automatic rebuild requires the ISO and builder files to be outside the play folder.'
                }
            }
            if (-not (Test-Path -LiteralPath (Join-Path $DistDirectory $gameName) -PathType Leaf)) {
                throw "Could not find the installed game in $DistDirectory."
            }
            if ($ExpectedInstalledRelease) {
                $installed = Get-Content -LiteralPath (Join-Path $DistDirectory 'DrakanPC-release.txt') -Raw
                if ($installed.Trim() -cne $ExpectedInstalledRelease) {
                    throw 'The installed release changed while downloading this update.'
                }
            }
            if ($TargetPlatform -eq 'linux') {
                $previousElf = (Get-Content -LiteralPath (Join-Path $DistDirectory 'drakan-update.json') -Raw |
                    ConvertFrom-Json).elf
            }
        }
    }
}
# Everything the generated C++ depends on: the recompiler sources, its pinned deps, the config and metadata.
function Get-RecompileStamp {
    $inputs = @(Get-ChildItem -LiteralPath (Join-Path $RepoRoot 'ps2recomp/ps2xRecomp') -Recurse -File)
    $inputs += foreach ($path in 'scripts/buildtool/toolchain.lock.json',$regionProfile.functions_csv,$regionProfile.jump_tables_csv) {
        Get-Item -LiteralPath (Join-Path $RepoRoot $path)
    }
    $inputs += Get-Item -LiteralPath (Join-Path $WorkDir 'config.toml')
    $lines = foreach ($file in ($inputs | Sort-Object FullName)) {
        "$([IO.Path]::GetRelativePath($RepoRoot, $file.FullName)) $((Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash)"
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes($lines -join "`n")
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
}
$stampPath = Join-Path $WorkDir 'recompile.stamp'
$generatedDir = Join-Path $WorkDir 'generated'
$skipRecompile = $false
if ($Incremental -and -not $Regenerate -and (Test-Path -LiteralPath $stampPath -PathType Leaf) -and
    (Test-Path -LiteralPath $generatedDir -PathType Container)) {
    $skipRecompile = (Get-Content -LiteralPath $stampPath -Raw).Trim() -eq (Get-RecompileStamp)
}
Write-BuildStep 'Translating the PS2 game code to C++'
if ($skipRecompile) {
    Write-Host (Get-BuildText 'recompiler_reuse')
} else {
    if (-not $Compiler) {
        $adjacent = Join-Path $PSScriptRoot $(if ($windowsHost) { 'ps2_recomp.exe' } else { 'ps2_recomp' })
        if (Test-Path -LiteralPath $adjacent -PathType Leaf) { $Compiler = $adjacent }
        else {
            if (-not $ToolWorkDir) { $ToolWorkDir = Join-Path $WorkDir "compiler$(if ($windowsHost) { '' } else { '-linux' })" }
            $buildTool = Join-Path $PSScriptRoot 'build_tool.py'
            if (-not (Test-Path -LiteralPath $buildTool)) { throw 'Pass Compiler explicitly, or run from the complete source checkout.' }
            Invoke-Checked $Python @($buildTool,'--work-dir',$ToolWorkDir,'--jobs',"$Jobs")
            $Compiler = (Get-Content -LiteralPath (Join-Path $ToolWorkDir 'result.json') -Raw | ConvertFrom-Json).executable
        }
    }
    $Compiler = (Resolve-Path -LiteralPath $Compiler).Path
    # Without a stamp an interrupted translation is redone next time instead of trusting half-written sources.
    Remove-Item -LiteralPath $stampPath -Force -ErrorAction SilentlyContinue
    Push-Location $WorkDir
    try { Invoke-Checked $Compiler @('config.toml') } finally { Pop-Location }
    if (-not (Test-Path -LiteralPath $generatedDir -PathType Container)) { throw 'Recompiler did not create generated output.' }
    # The recompiler only rewrites translation units whose text changed, so MSBuild recompiles just those.
    Set-Content -LiteralPath $stampPath -Value (Get-RecompileStamp) -NoNewline
}
if ($GenerateOnly) { Complete-BuildStep; return }
Write-BuildStep 'Preparing the runtime files from the game'
Invoke-Checked $Python @((Join-Path $RepoRoot 'scripts/prepare_local_runtime.py'),
    '--elf',$bootElf,'--runtime-source',$RuntimeSource)
foreach ($required in 'ps2xRuntime/CMakeLists.txt','ps2xRuntime/src/lib/vu/aot/ps2_vu1_image.inc','ps2xRuntime/src/res/drakan.ico') {
    if (-not (Test-Path -LiteralPath (Join-Path $RuntimeSource $required) -PathType Leaf)) {
        throw "The local runtime generator did not prepare $required"
    }
}
if ($SourceOnly) {
    Complete-BuildStep
    Write-Host "Private sources prepared under $WorkDir. Generated-game compilation and launch were skipped."
    return
}
if ($androidBuild) {
    Write-BuildStep 'Compiling and packaging the Android player'
    $androidTextures = Find-BuildTextureDirectory $RepoRoot $DistDirectory $TextureDirectory
    if ($androidTextures) {
        $androidTextureStage = Join-Path $WorkDir 'android-hd/textures'
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'stage_texture_pack.py'), $androidTextures, $androidTextureStage)
    }
    $androidArgs = @((Join-Path $PSScriptRoot 'build_android.py'), '--work-dir', $WorkDir, '--iso', $IsoPath, '--abi', $AndroidAbi,
        '--jobs', "$Jobs")
    if ($ModDirectory) {
        $ootfPack = Join-Path (Resolve-Path -LiteralPath $ModDirectory).Path 'ootf-levels.zip'
        $androidArgs += @('--ootf-pack', $ootfPack)
    }
    Invoke-Checked $Python $androidArgs
    if ($androidTextures) {
        Write-Host 'After installing the APK, copy the private HD texture pack to the device:'
        $androidAppId = if ($gameRegion -eq 'pal') { 'org.drakanpc.game' } else { "org.drakanpc.game.$gameRegion" }
        Write-Host "adb push --sync `"$androidTextureStage`" /sdcard/Android/data/$androidAppId/files/"
    }
    Write-BuildState $WorkDir @{ status = 'done'; finished = (Get-Date).ToString('s'); error = $null }
    Complete-BuildStep
    return
}
$runtimeBuild = Join-Path $WorkDir $(if ($WindowsNinja) { 'runtime-build-ninja' } else { "runtime-build$platformSuffix" })
$generatorArgs = @()
if ($windowsHost -and -not $WindowsNinja -and -not $webBuild) {
    # Visual Studio 2019, 2022 or 2026 (Insiders included) and a CMake that knows its generator; an existing tree keeps
    # the instance it was configured with (vs_toolchain.py).
    $toolchainJson = & $Python (Join-Path $PSScriptRoot 'vs_toolchain.py') --build-dir $runtimeBuild
    if ($LASTEXITCODE -ne 0 -or -not $toolchainJson) { throw 'Could not prepare Visual Studio and CMake (see the message above).' }
    $toolchain = ($toolchainJson | Select-Object -Last 1) | ConvertFrom-Json
    $cmake = $toolchain.cmake
    foreach ($tree in $toolchain.stale) {
        # Configured with a Visual Studio that is no longer installed: configure again (every object is rebuilt).
        Write-Warning "$tree was configured with another Visual Studio; its CMake cache is reset for $($toolchain.generator)."
        Remove-Item -LiteralPath (Join-Path $tree 'CMakeCache.txt') -Force
        Remove-Item -LiteralPath (Join-Path $tree 'CMakeFiles') -Recurse -Force -ErrorAction SilentlyContinue
    }
    $generatorArgs = @('-G', $toolchain.generator, "-DCMAKE_GENERATOR_INSTANCE=$($toolchain.instance)")
    Write-Detail "C++ toolchain: $($toolchain.generator) $($toolchain.version) ($($toolchain.path)), CMake $cmake"
} else {
    $cmakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmakeCommand) { $cmake = $cmakeCommand.Source }
    elseif ($windowsHost) {
        $toolchainJson = & $Python (Join-Path $PSScriptRoot 'vs_toolchain.py')
        if ($LASTEXITCODE -ne 0 -or -not $toolchainJson) { throw 'No usable CMake (see the message above).' }
        $cmake = (($toolchainJson | Select-Object -Last 1) | ConvertFrom-Json).cmake
    }
    else { throw 'CMake must be installed and available on PATH.' }
}
$gameOutput = Join-Path $WorkDir "bin$platformSuffix"
$dlssBuild = 'OFF'
if ($windowsHost -and -not $NoNvidia) {
    if (-not $DlssSdkDirectory -and $AcceptNvidiaDlssLicense) {
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'fetch_dlss_sdk.py'),'--accept-nvidia-license')
    }
    if (-not $DlssSdkDirectory) {
        $defaultSdk = Join-Path $RepoRoot 'tools/dlss/dlss_sdk'
        if (Test-Path -LiteralPath (Join-Path $defaultSdk 'include/nvsdk_ngx.h') -PathType Leaf) {
            $DlssSdkDirectory = $defaultSdk
        }
    }
    if ($DlssSdkDirectory) {
        $DlssSdkDirectory = (Resolve-Path -LiteralPath $DlssSdkDirectory).Path
        foreach ($required in 'include/nvsdk_ngx.h','lib/Windows_x86_64/x64/nvsdk_ngx_d.lib') {
            if (-not (Test-Path -LiteralPath (Join-Path $DlssSdkDirectory $required) -PathType Leaf)) {
                throw "The supplied DLSS SDK is missing $required"
            }
        }
        $dlssBuild = 'ON'
    }
}
$streamlineBuild = 'OFF'
$streamlineRuntime = 'sl.interposer.dll','sl.common.dll','sl.dlss_g.dll','sl.reflex.dll','sl.pcl.dll','nvngx_dlssg.dll',
    'nvngx_dlss.license.txt','reflex.license.txt'
if ($windowsHost -and -not $NoNvidia) {
    if (-not $StreamlineSdkDirectory -and $AcceptNvidiaStreamlineLicense) {
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'fetch_streamline_sdk.py'),'--accept-nvidia-license')
    }
    if (-not $StreamlineSdkDirectory) {
        $defaultSdk = Join-Path $RepoRoot 'tools/dlss/streamline'
        if (Test-Path -LiteralPath (Join-Path $defaultSdk 'include/sl_dlss_g.h') -PathType Leaf) {
            $StreamlineSdkDirectory = $defaultSdk
        }
    }
    if ($StreamlineSdkDirectory) {
        $StreamlineSdkDirectory = (Resolve-Path -LiteralPath $StreamlineSdkDirectory).Path
        foreach ($required in @('include/sl_dlss_g.h','include/sl_security.h') +
                @($streamlineRuntime | ForEach-Object { "bin/x64/$_" })) {
            if (-not (Test-Path -LiteralPath (Join-Path $StreamlineSdkDirectory $required) -PathType Leaf)) {
                throw "The supplied Streamline SDK is missing $required"
            }
        }
        $streamlineBuild = 'ON'
    }
}
$fsrBuild = 'OFF'
$fsrRuntime = 'amd_fidelityfx_loader_dx12.dll','amd_fidelityfx_upscaler_dx12.dll','amd_fidelityfx_framegeneration_dx12.dll'
if ($windowsHost -and -not $NoFsr) {
    if (-not $FsrSdkDirectory -and $AcceptAmdFsrLicense) {
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'fetch_fsr_sdk.py'),'--accept-amd-license')
    }
    if (-not $FsrSdkDirectory) {
        $defaultSdk = Join-Path $RepoRoot 'tools/fsr/ffx_sdk'
        if (Test-Path -LiteralPath (Join-Path $defaultSdk 'upscalers/include/ffx_upscale.h') -PathType Leaf) {
            $FsrSdkDirectory = $defaultSdk
        }
    }
    if ($FsrSdkDirectory) {
        $FsrSdkDirectory = (Resolve-Path -LiteralPath $FsrSdkDirectory).Path
        foreach ($required in @('api/include/dx12/ffx_api_dx12.h','upscalers/include/ffx_upscale.h') +
                @($fsrRuntime | ForEach-Object { "signedbin/$_" })) {
            if (-not (Test-Path -LiteralPath (Join-Path $FsrSdkDirectory $required) -PathType Leaf)) {
                throw "The supplied FSR SDK is missing $required"
            }
        }
        $fsrBuild = 'ON'
    }
}
Write-BuildStep 'Setting up the C++ build'
if ($windowsHost -and (Test-Path -LiteralPath (Join-Path $RepoRoot 'KIT-VERSION.txt') -PathType Leaf)) {
    Invoke-Checked $Python @((Join-Path $PSScriptRoot 'refresh_kit_sources.py'), $RepoRoot)
}
Write-Detail "NVIDIA options: DLSS=$dlssBuild$(if ($DlssSdkDirectory) { " (SDK $DlssSdkDirectory)" })  [-NoNvidia disables]"
Write-Detail "NVIDIA options: DLSS Frame Generation=$streamlineBuild$(if ($StreamlineSdkDirectory) { " (SDK $StreamlineSdkDirectory)" })"
Write-Detail "AMD options: FSR=$fsrBuild$(if ($FsrSdkDirectory) { " (SDK $FsrSdkDirectory)" })  [-NoFsr disables]"
# Use the same interpreter for disc profile generation, even if it is bundled off PATH.
# Ask Python for its actual executable so command names and launchers also work with CMake.
$pythonPathJson = & $Python -c 'import json, sys; print(json.dumps(sys.executable))'
if ($LASTEXITCODE -ne 0 -or -not $pythonPathJson) { throw "Could not resolve the Python interpreter from '$Python'." }
$pythonExecutable = ConvertFrom-Json -InputObject $pythonPathJson
# One CMake root: the `game` preset (CMakePresets.json) selects drakan.exe, release logging and no debug UI.
$preset = if ($webBuild) { 'web-game' } elseif ($WindowsNinja) { 'game-ninja' } elseif ($windowsHost) { 'game' } else { 'linux-game' }
$argsList = @('-S',$RepoRoot,'--preset',$preset,'-B',$runtimeBuild) + $generatorArgs + @(
    "-DPS2X_GENERATED_DIR=$generatedDir","-DPS2X_OUTPUT_DIR=$gameOutput","-DDRAKAN_GAME_REGION=$gameRegion",
    "-DPython3_EXECUTABLE:FILEPATH=$pythonExecutable")
if ($windowsHost) {
    $argsList += @("-DGSR_DLSS=$dlssBuild","-DGSR_FSR=$fsrBuild","-DGSR_STREAMLINE=$streamlineBuild",
        "-DPS2X_VU1_AOT_SERIAL=$(if ($SerialVuSlices -or $VuChunk -eq 0) { 'ON' } else { 'OFF' })")
    if ($DlssSdkDirectory) { $argsList += "-DGSR_DLSS_SDK_DIR=$DlssSdkDirectory" }
    if ($FsrSdkDirectory) { $argsList += "-DGSR_FSR_SDK_DIR=$FsrSdkDirectory" }
    if ($StreamlineSdkDirectory) { $argsList += "-DGSR_STREAMLINE_SDK_DIR=$StreamlineSdkDirectory" }
}
if ($webBuild) {
    Invoke-Checked $Python @((Join-Path $PSScriptRoot 'prepare_web_deps.py'),'--repo-root',$RepoRoot,'--work-dir',$WorkDir,'--jobs',"$Jobs")
    $webDeps = Get-Content -LiteralPath (Join-Path $WorkDir 'web-deps/result.json') -Raw | ConvertFrom-Json
    $argsList += @("-DCMAKE_TOOLCHAIN_FILE=$($webDeps.toolchain)","-DPS2X_WEB_FFMPEG_DIR=$($webDeps.ffmpeg)",'-DPS2X_ENABLE_FFMPEG=ON')
}
if ($NoWarnings) { $argsList += '-DDRAKAN_COMPILER_WARNINGS=OFF' }
if ($windowsHost) { $VuChunk = Get-BuildVuChunk $WorkDir $VuChunk } # smaller when an earlier build ran out of memory
$argsList += "-DPS2X_VU1_AOT_CHUNK=$VuChunk"
Write-Detail "VU1 blocks: $(if ($VuChunk -eq 0) { 'whole (up to ~17 GB per slice, compiled one after another)' } else { "chunks of $VuChunk pairs" })"
if (-not $DependencyDirectory -and (Test-Path -LiteralPath (Join-Path $RepoRoot 'deps/raylib') -PathType Container)) {
    $DependencyDirectory = Join-Path $RepoRoot 'deps'
}
if ($DependencyDirectory) {
    $DependencyDirectory = (Resolve-Path -LiteralPath $DependencyDirectory).Path
    $ffmpegDirectory = Join-Path $DependencyDirectory 'ffmpeg'
    $ffmpegBundled = Test-Path -LiteralPath (Join-Path $ffmpegDirectory 'bin/avcodec.lib') -PathType Leaf
    $ffmpegArchive = Get-ChildItem -LiteralPath $DependencyDirectory -Filter 'ffmpeg-*-lgpl-amd64-shared.zip' | Select-Object -First 1
    if (($windowsHost -and -not ($ffmpegBundled -or $ffmpegArchive)) -or -not (Test-Path -LiteralPath (Join-Path $DependencyDirectory 'raylib/CMakeLists.txt'))) {
        throw "$DependencyDirectory must hold raylib/ and the prebuilt FFmpeg folder or archive"
    }
    Write-Detail "Offline dependencies: $DependencyDirectory"
    $argsList += "-DFETCHCONTENT_SOURCE_DIR_RAYLIB=$((Join-Path $DependencyDirectory 'raylib').Replace('\', '/'))"
    if ($windowsHost -and $ffmpegBundled) {
        $argsList += "-DFFMPEG_PREBUILT_DIR=$($ffmpegDirectory.Replace('\', '/'))", '-DFFMPEG_PREBUILT_URL='
    } elseif ($windowsHost) {
        $argsList += '-DFFMPEG_PREBUILT_DIR=', "-DFFMPEG_PREBUILT_URL=$($ffmpegArchive.FullName.Replace('\', '/'))"
    }
}
Invoke-Checked $cmake $argsList
# Sources the compile step counts against: the C/C++ files of ps2EntryRunner and the projects it references (raylib's
# examples are configured but not built), with their object files (Build-Progress.ps1). A rebuild counts what is still
# out of date: everything left after an interrupted build, only the edited sources after a fix (header edits add more).
$compileTotal = 0
$script:compilePlan = @()
$compileTitle = ''
if ($windowsHost -and -not $WindowsNinja) {
    $script:compilePlan = Get-CompilePlan $runtimeBuild
    $pendingCompiles = Get-PendingCompiles $script:compilePlan
    $compileTotal = $pendingCompiles.Count
    $compileTitle = if (-not $script:compilePlan.Count) { '' }
        elseif ($pendingCompiles.Count -eq $script:compilePlan.Count) { " ($compileTotal files, one to two hours on a first build)" }
        elseif ($pendingCompiles.Count) { " ($compileTotal of $($script:compilePlan.Count) files left)" }
        else { ' (checking for changed files)' }
}
Write-BuildStep "Compiling the game$compileTitle"
if ($windowsHost -and -not $WindowsNinja) {
    $savedCompilerOptions = [Environment]::GetEnvironmentVariable('_CL_','Process')
    $errorLog = Join-Path $WorkDir 'compile-errors.log'
    function Test-BuildSlicePending { @(Get-PendingCompiles $script:compilePlan | Where-Object { $_.Name -like 'ps2_vu1_aot_?.cpp' }).Count -gt 0 }
    $memoryLog = if ($Progress) { $outputLog.Replace('-output.log', '-memory.log') } else { $null }
    try {
        # Short of memory, the build gets slower and then smaller (Build-Memory.ps1); any other error stops it at once.
        while ($true) {
            Remove-Item -LiteralPath $errorLog -Force -ErrorAction SilentlyContinue
            [Environment]::SetEnvironmentVariable('_CL_',("$savedCompilerOptions /MP$CompilerProcesses").Trim(),'Process')
            $canChunk = (Test-BuildSlicePending) -and $null -ne (Get-BuildMemoryStep 1 1 $VuChunk)
            $memoryWatch = Start-BuildMemoryWatch $memoryLog -Echo:(-not $Progress) -CanChunk:$canChunk
            $compileFailure = $null
            try {
                Invoke-Checked $cmake @('--build',$runtimeBuild,'--config','Release','--target','ps2EntryRunner','--',"/m:$Jobs",'/nr:false',"/p:CL_MPCount=$CompilerProcesses",
                    "/flp:errorsonly;encoding=UTF-8;logfile=$errorLog") $compileTotal
            } catch { $compileFailure = $_ } finally { if ($memoryWatch) { $memoryWatch.Dispose() } }
            if ($memoryWatch -and $memoryWatch.RanLow) {
                Write-Detail ("Memory ran low while compiling: {0:N1} GB free at the least, {1} compiler pauses" -f ($memoryWatch.LowestFree / 1GB), $memoryWatch.Pauses)
            }
            if (-not $compileFailure) { break }
            $errorText = if (Test-Path -LiteralPath $errorLog -PathType Leaf) { Get-Content -LiteralPath $errorLog -Raw } else { '' }
            $stopped = [bool]($memoryWatch -and $memoryWatch.Stopped)
            if (-not (Test-BuildOutOfMemory $errorText ([bool]($memoryWatch -and $memoryWatch.RanLow)) $stopped)) { throw $compileFailure }
            $next = Get-BuildMemoryStep $Jobs $CompilerProcesses $VuChunk -Stopped:$stopped -SlicesDone:(-not (Test-BuildSlicePending))
            if (-not $next) { throw $compileFailure }
            Write-Warning (Get-BuildText 'memory_retry' @(($next.Jobs * $next.CompilerProcesses)))
            $Jobs = $next.Jobs
            $CompilerProcesses = $next.CompilerProcesses
            if ($next.VuChunk -ne $VuChunk) {
                Write-Host (Get-BuildText 'memory_chunks')
                $argsList = @($argsList | Where-Object { $_ -notlike '-DPS2X_VU1_AOT_CHUNK=*' }) + "-DPS2X_VU1_AOT_CHUNK=$($next.VuChunk)"
                $VuChunk = $next.VuChunk
                Invoke-Checked $cmake $argsList
                Save-BuildVuChunk $WorkDir $VuChunk
            }
            if ($script:compilePlan.Count) { $compileTotal = @(Get-PendingCompiles $script:compilePlan).Count }
        }
    } finally { [Environment]::SetEnvironmentVariable('_CL_',$savedCompilerOptions,'Process') }
} else {
    Invoke-Checked $cmake @('--build',$runtimeBuild,'--target','ps2EntryRunner','--parallel',"$Jobs") $compileTotal
}
$gameExe = Join-Path $gameOutput $gameName
if (-not (Test-Path -LiteralPath $gameExe -PathType Leaf)) { throw "Build did not produce $gameExe" }
Write-BuildStep 'Setting up the play folder'
# Private character assets are generated from the supplied disc and deployed through the play-folder setup below.
Write-Stage (Get-BuildText 'characters_extract')
Invoke-Checked $Python @((Join-Path $RepoRoot 'analysis/scripts/character_previews.py'),'--iso',$IsoPath,
    '--out',(Join-Path $gameOutput 'previews/chars'))
Write-Stage (Get-BuildText 'motions_make')
Invoke-Checked $Python @('-I',(Join-Path $RepoRoot 'analysis/scripts/character_motion.py'),'--iso',$IsoPath,
    '--out',(Join-Path $gameOutput 'mods/drakan-character-motion.zip'))
    # The Choose-your-game cover of The Ancients' Gates: the title screen artwork of the supplied disc.
    # The tracked widescreen cover (kit/art/d2-cover.png) is copied; a tree without it cuts the picture from the disc.
    $trackedCover = Join-Path $PSScriptRoot 'kit/art/d2-cover.png'
    if (Test-Path -LiteralPath $trackedCover -PathType Leaf) {
        Write-Stage (Get-BuildText 'cover_copy')
        New-Item -ItemType Directory -Force -Path (Join-Path $gameOutput 'previews') | Out-Null
        Copy-Item -LiteralPath $trackedCover -Destination (Join-Path $gameOutput 'previews/game-d2.png') -Force
        Copy-Item -LiteralPath $trackedCover -Destination (Join-Path $gameOutput 'previews/background-d2.png') -Force
    } else {
        Write-Stage (Get-BuildText 'cover_extract')
        Invoke-Checked $Python @('-I',(Join-Path $RepoRoot 'analysis/scripts/title_cover.py'),'--iso',$IsoPath,
            '--out',(Join-Path $gameOutput 'previews/game-d2.png'),
            '--background-out',(Join-Path $gameOutput 'previews/background-d2.png'))
    }
if (-not $NoDist) {
    # Saves, user settings and hand-staged assets survive the clean; everything else is a build product or stale.
    $keep = 'mc0','mc1','mc0_*','mc1_*','saves','save-backups','save-migrations','mods','textures','previews','movies','subtitles','nr','ngx_data','shadercache','menu-pictures.bin','*.ini','Play*.cmd','Play*.sh','PLAY.txt'
    $textureSource = Find-BuildTextureDirectory $RepoRoot $DistDirectory $TextureDirectory $gameRegion
    if ($textureSource) {
        $relative = [IO.Path]::GetRelativePath($DistDirectory, $textureSource)
        $firstPart = ($relative -split '[/\\]')[0]
        if (-not [IO.Path]::IsPathRooted($relative) -and $firstPart -ne '..' -and -not ($keep | Where-Object { $firstPart -like $_ })) {
            throw (Get-BuildText 'hd_unsafe')
        }
    }
    if ($TransactionalUpdate) {
        $updateStarted = $true
        $updateGuard = Start-BuildPlayUpdate $playUpdate $keep
        $DistDirectory = $playUpdate.Stage
        if ($textureSource -and -not [IO.Path]::IsPathRooted($relative) -and $firstPart -ne '..') {
            $textureSource = Join-Path $DistDirectory $relative
        }
    }
    # DLSS 5 neural rendering: only when the player put NVIDIA's signed runtime there; it is never downloaded.
    $neuralRuntime = Join-Path $RepoRoot 'local/nvidia/dlss/nvngx_dlssnr.dll'
    $neuralDest = Join-Path $DistDirectory 'nr'
    $neuralCopy = $windowsHost -and $dlssBuild -eq 'ON' -and (Test-Path -LiteralPath $neuralRuntime -PathType Leaf) -and
        -not (Test-BuildFileInPlace $neuralRuntime (Join-Path $neuralDest 'nvngx_dlssnr.dll'))
    # Nothing is deleted before every file that goes or is replaced is known to be free or can be set aside.
    $replace = @('previews/*.png','previews/chars/*','mods/drakan-character-motion.zip','subtitles/*.srt')
    if ($ModDirectory) { $replace += 'mods/*.zip' }
    if ($OotfSaveMigrations) { $replace += 'save-migrations/*' }
    if ($neuralCopy) { $replace += 'nr/nvngx_dlssnr.dll' }
    Assert-BuildPlayFolderFree $DistDirectory $keep $replace
    foreach ($line in Set-BuildOpenFilesAside $DistDirectory $replace) { Write-Detail "In use by a running game, set aside: $line" }
    New-Item -ItemType Directory -Force -Path $DistDirectory | Out-Null
    foreach ($item in Get-ChildItem -LiteralPath $DistDirectory -Force) {
        $name = $item.Name
        if ($keep | Where-Object { $name -like $_ }) { continue }
        $resolvedItem = [IO.Path]::GetFullPath($item.FullName)
        if (-not $resolvedItem.StartsWith($DistDirectory + [IO.Path]::DirectorySeparatorChar)) { throw 'Deployment cleanup escaped DistDirectory.' }
        try {
            Remove-Item -LiteralPath $resolvedItem -Recurse -Force -ErrorAction Stop
        } catch {
            # A game running from the play folder keeps its exe and DLLs open: Windows refuses to delete them but
            # allows a rename, so the running game keeps its copy and the new build goes in beside it. A leftover
            # from an earlier build that is still in use simply stays until a later build.
            if ($item.PSIsContainer) { throw }
            if ($name -like '*.in-use-*') { continue }
            try {
                Write-Detail "In use by a running game, set aside: $name -> $(Move-BuildFileAside $resolvedItem)"
            } catch {
                # The running game's own log (and session file) is open for writing without rename sharing. The build
                # ships neither, so it stays where it is.
                if ($name -notlike '*.log' -and $name -ne 'renderer_session.txt') { throw }
                Write-Detail "In use by a running game, kept: $name"
            }
        }
    }
    Write-Stage (Get-BuildText 'game_copy')
    foreach ($item in Get-ChildItem -LiteralPath $gameOutput -Force) {
        $name = $item.Name
        # Never let the build folder's test saves, default settings or launchers replace the preserved ones;
        # the linker map and test-run logs stay in WorkDir/bin.
        if ($keep | Where-Object { $name -like $_ }) { continue }
        if ($name -like '*.map' -or $name -like '*.log') { continue }
        Copy-Item -LiteralPath $item.FullName -Destination $DistDirectory -Recurse -Force
    }
    if ($TargetPlatform -eq 'windows') {
        # Windows builds up to v0.1.11 saved next to the ELF of drakan.ini (in an installer build this WorkDir), not into the play folder. The
        # game reads the play folder's cards now, so copy those saves over: nothing is overwritten or deleted, a save
        # both places have keeps its other version in save-backups/ (migrate_saves.py, issue #6). A failure leaves
        # every save where it is and the game copies the missing ones itself on its next start.
        Write-Stage (Get-BuildText 'saves_check')
        try {
            Invoke-Checked $Python @('-I',(Join-Path $PSScriptRoot 'migrate_saves.py'),'--play',$DistDirectory,'--work',$WorkDir)
        } catch {
            $message = "Saves outside the play folder were not copied (they are untouched; see docs/guides/saves.md): $_"
            if ($Progress) { Write-Detail $message } else { Write-Warning $message }
        }
    }
    if ($ModDirectory) {
        Write-Stage (Get-BuildText 'mods_install')
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'install_private_mods.py'),
            '--source',$ModDirectory,'--target',(Join-Path $DistDirectory 'mods'))
    }
    if ($OotfSaveMigrations) {
        Write-Stage (Get-BuildText 'saves_install')
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'install_ootf_save_migrations.py'),
            '--source',$OotfSaveMigrations,'--play',$DistDirectory)
    }
    # previews/ is kept across builds, so the generated cover is placed explicitly (a hand-made game-d2.png is replaced).
    $coverPicture = Join-Path $gameOutput 'previews/game-d2.png'
    if (Test-Path -LiteralPath $coverPicture -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path (Join-Path $DistDirectory 'previews') | Out-Null
        Copy-Item -LiteralPath $coverPicture -Destination (Join-Path $DistDirectory 'previews/game-d2.png') -Force
        # The same artwork is the classic Choose-your-game screen's background for The Ancients' Gates.
        $backgroundPicture = Join-Path $gameOutput 'previews/background-d2.png'
        if (Test-Path -LiteralPath $backgroundPicture -PathType Leaf) {
            Copy-Item -LiteralPath $backgroundPicture -Destination (Join-Path $DistDirectory 'previews/background-d2.png') -Force
        }
    }
    # Likewise the character meshes of the multiplayer menu: previews/ is kept, so a regenerated set (a new pose, new
    # roster) would never reach the play folder. They are cheap to rebuild and derive only from the disc, so replace them.
    $charPreviews = Join-Path $gameOutput 'previews/chars'
    if (Test-Path -LiteralPath $charPreviews -PathType Container) {
        $charDest = Join-Path $DistDirectory 'previews/chars'
        New-Item -ItemType Directory -Force -Path $charDest | Out-Null
        Copy-Item -Path (Join-Path $charPreviews '*.dcpm') -Destination $charDest -Force
        Copy-Item -LiteralPath (Join-Path $charPreviews 'source.sha256') -Destination $charDest -Force -ErrorAction SilentlyContinue
    }
    Invoke-Checked $Python @((Join-Path $PSScriptRoot 'install_private_mods.py'),
        '--source',(Join-Path $gameOutput 'mods/drakan-character-motion.zip'),
        '--target',(Join-Path $DistDirectory 'mods'),'--activate','drakan-character-motion')
    if ($windowsHost) {
        # The DLSS runtime comes from the player's own NVIDIA SDK download (or an override in local/nvidia/dlss); it is
        # never part of the source tree. Without it the game simply runs without DLSS.
        if ($dlssBuild -eq 'ON') {
            $dlssRuntime = @((Join-Path $RepoRoot 'local/nvidia/dlss/nvngx_dlss.dll'),
                (Join-Path $DlssSdkDirectory 'lib/Windows_x86_64/rel/nvngx_dlss.dll')) |
                Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
            if ($dlssRuntime) { Copy-Item -LiteralPath $dlssRuntime -Destination $DistDirectory -Force }
            # nr/ is kept across builds: the same file already there is left alone.
            if ($neuralCopy) {
                New-Item -ItemType Directory -Force -Path $neuralDest | Out-Null
                Copy-Item -LiteralPath $neuralRuntime -Destination $neuralDest -Force
            }
        }
        # NVIDIA's signed Streamline runtime for DLSS Frame Generation, unmodified, with its licence texts.
        if ($streamlineBuild -eq 'ON') {
            foreach ($file in $streamlineRuntime) {
                Copy-Item -LiteralPath (Join-Path $StreamlineSdkDirectory "bin/x64/$file") -Destination $DistDirectory -Force
            }
        }
        # AMD's signed FSR runtime, unmodified, from the player's own download; AMD asks for its notice beside the files.
        if ($fsrBuild -eq 'ON') {
            foreach ($file in $fsrRuntime) {
                Copy-Item -LiteralPath (Join-Path $FsrSdkDirectory "signedbin/$file") -Destination $DistDirectory -Force
            }
            Copy-Item -LiteralPath (Join-Path $FsrSdkDirectory 'docs/license.md') -Force `
                -Destination (Join-Path $DistDirectory 'amd_fidelityfx_license.txt')
        }
        # Launchers are tracked in scripts/launchers; a fresh play folder gets them, edited ones are kept.
        foreach ($launcher in Get-ChildItem -LiteralPath (Join-Path $RepoRoot 'scripts/launchers') -Filter 'Play*.cmd') {
            $target = Join-Path $DistDirectory $launcher.Name
            if (-not (Test-Path -LiteralPath $target)) { Copy-Item -LiteralPath $launcher.FullName -Destination $target }
        }
    } elseif (-not $webBuild) {
        $launcher = Join-Path $RepoRoot 'scripts/launchers/Play-Drakan.sh'
        $target = Join-Path $DistDirectory 'Play-Drakan.sh'
        if (-not (Test-Path -LiteralPath $target)) { Copy-Item -LiteralPath $launcher -Destination $target }
        Invoke-Checked 'chmod' @('+x',(Join-Path $DistDirectory $gameName),$target)
    }
    # Narration subtitles are game text, so they are not tracked: local/subtitles/*.srt is the persistent source
    # (gitignored) and is restored into every play folder. An already staged folder is only left alone with a warning.
    $subtitleSource = Join-Path $RepoRoot 'local/subtitles'
    $subtitleDest = Join-Path $DistDirectory 'subtitles'
    if (Test-Path -LiteralPath $subtitleSource -PathType Container) {
        New-Item -ItemType Directory -Force -Path $subtitleDest | Out-Null
        Copy-Item -Path (Join-Path $subtitleSource '*.srt') -Destination $subtitleDest -Force
    } elseif (-not (Test-Path -LiteralPath (Join-Path $subtitleDest '*.srt'))) {
        $message = "No narration subtitles: put intro_english.srt / outro_english.srt in $subtitleSource"
        if ($Progress) { Write-Detail $message } else { Write-Warning $message }
    }
    if ($textureSource) {
        $textureDest = [IO.Path]::GetFullPath((Join-Path $DistDirectory 'textures'))
        if ($webBuild) {
            # Like the ISO, a local browser pack can be streamed directly from
            # its existing location; do not duplicate a multi-gigabyte pack.
            $webTextureSource = $textureSource
        } elseif ($textureSource -ne $textureDest) {
            Write-Stage (Get-BuildText 'pack_copy')
            Invoke-Checked $Python @((Join-Path $PSScriptRoot 'stage_texture_pack.py'),$textureSource,$textureDest)
            Write-Detail "Staged shared HD texture pack from $textureSource"
        }
    }
    $gameOutput = $DistDirectory
    $gameExe = Join-Path $DistDirectory $gameName
    Write-Detail "Cleaned and refreshed $DistDirectory"
    Write-Detail "Deployed $gameName SHA-256: $((Get-FileHash -LiteralPath $gameExe -Algorithm SHA256).Hash)"
}
if ($webBuild) {
    foreach ($asset in Get-ChildItem -LiteralPath (Join-Path $RepoRoot 'runtime/web') -File) {
        if ($asset.Name -in @('pre.js','glfw_proxy.js','raylib_proxy.h')) { continue }
        Copy-Item -LiteralPath $asset.FullName -Destination $gameOutput -Force
    }
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'serve_web.py') -Destination $gameOutput -Force
    foreach ($launcher in 'Play-Browser.sh','Play-Browser.cmd') {
        Copy-Item -LiteralPath (Join-Path $RepoRoot "scripts/launchers/$launcher") -Destination $gameOutput -Force
    }
    Invoke-Checked 'chmod' @('+x',(Join-Path $gameOutput 'Play-Browser.sh'))
    $webLaunch = @{ iso = $IsoPath }
    if ($webTextureSource) { $webLaunch.textures = $webTextureSource }
    if ($env:WSL_DISTRO_NAME -and (Get-Command wslpath -ErrorAction SilentlyContinue)) {
        $webLaunch.iso_windows = (& wslpath -w $IsoPath | Out-String).Trim()
        if ($webTextureSource) { $webLaunch.textures_windows = (& wslpath -w $webTextureSource | Out-String).Trim() }
        if ($LASTEXITCODE -ne 0) { throw 'Cannot prepare the Windows browser launcher ISO path.' }
    }
    $webLaunch | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $gameOutput 'web-build.json')
    Write-Detail "Private browser build: $gameOutput"
    Write-Detail "Launch: $gameOutput/Play-Browser.sh (loopback only; ISO remains local)"
    Write-BuildState $WorkDir @{ status = 'done'; finished = (Get-Date).ToString('s'); error = $null }
    Complete-BuildStep
    return
}
Write-Stage (Get-BuildText 'launch_write')
$releaseMarker = if (-not $NoDist) {
    Get-Item -LiteralPath (Join-Path $RepoRoot 'DrakanPC-release.txt') -ErrorAction SilentlyContinue
}
$versionedDeployment = $releaseMarker -is [IO.FileInfo] -and $releaseMarker.Length -gt 0
$launchArgs = @((Join-Path $PSScriptRoot 'prepare_launch.py'),'--repo-root',$RepoRoot,
    '--output-directory',$gameOutput,'--iso',$IsoPath,'--elf',$bootElf)
if ($previousElf) { $launchArgs += @('--relocate-elf-from', $previousElf) }
if ($TargetPlatform -eq 'linux' -and $versionedDeployment) { $launchArgs += '--modern-title' }
Invoke-Checked $Python $launchArgs
if ($windowsHost -and $gameRegion -eq 'pal' -and -not $NoDist -and -not $NoMapPictures) {
    # The tracked PC Settings pictures (kit/art/settings/<row key>/<value>.png) are copied in the same way (the guided build
    # does not take them itself): the settings help panel shows them from the first start.
    $trackedSettings = Join-Path $PSScriptRoot 'kit/art/settings'
    if (Test-Path -LiteralPath $trackedSettings -PathType Container) {
        $settingsDest = Join-Path $DistDirectory 'previews/settings'
        $settingsAdded = 0
        foreach ($picture in Get-ChildItem -LiteralPath $trackedSettings -Recurse -File -Filter '*.png') {
            $target = Join-Path $settingsDest ([IO.Path]::GetRelativePath($trackedSettings, $picture.FullName))
            if (Test-Path -LiteralPath $target -PathType Leaf) { continue }
            New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
            Copy-Item -LiteralPath $picture.FullName -Destination $target
            $settingsAdded++
        }
        if ($settingsAdded) { Write-Stage (Get-BuildText 'settings_pictures_install' @($settingsAdded)) }
    }
    # The tracked pictures (kit/art/maps) are put in first, never over one the player already has, so the run below only
    # happens for a map that has none (a new arena, or a tree without them).
    $trackedMaps = Join-Path $PSScriptRoot 'kit/art/maps'
    if (Test-Path -LiteralPath $trackedMaps -PathType Container) {
        $mapDest = Join-Path $DistDirectory 'previews/maps'
        New-Item -ItemType Directory -Force -Path $mapDest | Out-Null
        $added = 0
        foreach ($picture in Get-ChildItem -LiteralPath $trackedMaps -Filter '*.png') {
            $target = Join-Path $mapDest $picture.Name
            if (-not (Test-Path -LiteralPath $target -PathType Leaf)) { Copy-Item -LiteralPath $picture.FullName -Destination $target; $added++ }
        }
        if ($added) { Write-Stage (Get-BuildText 'map_pictures_install' @($added)) }
    }
    # The multiplayer menu's map pictures: one short game run per built-in arena without a picture yet, from the map's
    # authored camera point (previews/maps/ survives the play folder clean, so later builds skip this). A failure
    # only leaves the drawn sketch in the menu; it does not fail the build.
    Write-Stage (Get-BuildText 'map_pictures_make') (Get-BuildText 'game_opens')
    try {
        Invoke-Checked $Python @((Join-Path $RepoRoot 'scripts/harness/map_previews.py'),'--exe',$gameExe,
            '--src',$DistDirectory,'--out',(Join-Path $DistDirectory 'previews/maps'))
    } catch {
        $message = "Some multiplayer map pictures are missing (the menu draws a sketch for them): $_"
        if ($Progress) { Write-Detail $message } else { Write-Warning $message }
    }
    # The enabled packs' own maps (Order of the Flame levels in mods/ootf-levels.zip) were pictured by the same run; put
    # the pictures into the packs so they travel with them. mod.toml is untouched, so a pack's `build` id (saves) stays.
    Write-Stage (Get-BuildText 'map_pictures_add')
    try {
        Invoke-Checked $Python @((Join-Path $RepoRoot 'scripts/harness/pack_map_previews.py'),
            '--mods',(Join-Path $DistDirectory 'mods'),'--pictures',(Join-Path $DistDirectory 'previews/maps'))
    } catch {
        $message = "Could not add the map pictures to the mod packs (the packs still get them from previews/maps): $_"
        if ($Progress) { Write-Detail $message } else { Write-Warning $message }
    }
}
if ($windowsHost -and $gameRegion -eq 'pal' -and -not $NoDist -and $SettingPictures) {
    # The real pictures of the PC Settings help panel: screenshots of this game with each setting applied, made from the
    # player's disc into previews/settings/ (kept across builds, so later builds only make what is missing). A failure
    # only leaves a setting without a picture; it does not fail the build.
    Write-Stage (Get-BuildText 'settings_pictures_make') (Get-BuildText 'game_opens')
    try {
        Invoke-Checked $Python @((Join-Path $RepoRoot 'scripts/harness/setting_shots.py'),
            '--exe',(Join-Path $DistDirectory 'drakan.exe'),'--out',(Join-Path $DistDirectory 'previews/settings'))
    } catch {
        $message = "Some settings pictures are missing (those settings show plain help): $_"
        if ($Progress) { Write-Detail $message } else { Write-Warning $message }
    }
}
if ($versionedDeployment) {
    # Stamp the playable build only after deployment. The play folder clean already removed the previous stamp.
    $pendingMarker = Join-Path $DistDirectory 'DrakanPC-release.txt.tmp'
    Copy-Item -LiteralPath $releaseMarker.FullName -Destination $pendingMarker
    Move-Item -LiteralPath $pendingMarker -Destination (Join-Path $DistDirectory 'DrakanPC-release.txt')
    if ($TargetPlatform -eq 'linux') {
        $updateHelper = Join-Path $PSScriptRoot 'drakan_update_linux.py'
        Copy-Item -LiteralPath $updateHelper -Destination (Join-Path $DistDirectory 'drakan-update.py')
        @{
            iso = $IsoPath; elf = $bootElf; jobs = $Jobs
            texture_dir = $configuredTextureDirectory
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $DistDirectory 'drakan-update.json') -Encoding utf8NoBOM
    }
}
if ($TransactionalUpdate) {
    Publish-BuildPlayUpdate $playUpdate $updateGuard
    $updateStarted = $false
    $updatePublished = $true
    $DistDirectory = $gameOutput = $playUpdate.Play
    $gameExe = Join-Path $gameOutput $gameName
}
$quotedExe = $gameExe.Replace("'", "''")
$quotedOutput = $gameOutput.Replace("'", "''")
Write-Detail "Private executable: $gameExe"
Write-Detail "ISO playback path: $IsoPath"
Write-Detail "Launch from PowerShell: Start-Process -FilePath '$quotedExe' -WorkingDirectory '$quotedOutput'"
Write-Detail 'Local ISO/ELF paths and default input bindings are staged next to the executable; existing configs are preserved. Nothing was uploaded.'
Write-BuildState $WorkDir @{ status = 'done'; finished = (Get-Date).ToString('s'); error = $null; play = $DistDirectory }
Complete-BuildStep

} catch {
    $failure = $_
    if ($updatePublished) {
        Write-Warning "The new game is playable. Could not finish recording the rebuild: $failure"
        return
    }
    if ($updateStarted) {
        if ($updateGuard) { $updateGuard.Dispose() }
        try { Restore-BuildPlayUpdate $playUpdate }
        catch {
            $message = "$failure Recovery could not finish: $($_.Exception.Message). Check $($playUpdate.Journal) before retrying."
            Write-BuildState $WorkDir @{ status = 'failed'; error = $message }
            throw $message
        }
    }
    Write-BuildState $WorkDir @{ status = 'failed'; error = "$failure" }
    throw
} finally {
    try {
        if ($playLock) {
            try { $playLock.ReleaseMutex() } finally { $playLock.Dispose() }
        }
    } finally {
        try { Exit-BuildAffinity $affinityState } finally { $buildWriterLock.Dispose() }
    }
}
