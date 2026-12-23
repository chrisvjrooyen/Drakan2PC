# Dot-sourced by Build-Drakan.ps1: how parallel the player build runs, and when a failed build is tried again.
# Kept apart from the script so scripts/tests can run it without a real build.

function Get-BuildMemoryGb {
    try {
        $bytes = (Get-CimInstance Win32_ComputerSystem -ErrorAction Stop).TotalPhysicalMemory
        if ($bytes -gt 0) { return [int][Math]::Floor($bytes / 1GB) }
    } catch {
        Write-Verbose "CIM memory detection unavailable: $($_.Exception.Message)"
    }

    # Some Wine environments cannot initialize CIM. .NET reports an effective memory limit,
    # which may be below physical RAM. If it cannot measure either, the policy uses one worker.
    $bytes = [GC]::GetGCMemoryInfo().TotalAvailableMemoryBytes
    return [int][Math]::Max(0, [Math]::Floor($bytes / 1GB))
}

function Get-BuildVideoControllers {
    try {
        Get-CimInstance Win32_VideoController -ErrorAction Stop
    } catch {
        # GPU detection is optional: skip the automatic DLSS prompt, not the build.
        Write-Verbose "CIM video detection unavailable: $($_.Exception.Message)"
    }
}

# A GeForce RTX 40 or newer (RTX 4050 and up, laptop versions included): the cards that can run DLSS Frame Generation.
function Test-BuildFrameGenerationCard {
    @(Get-BuildVideoControllers | Where-Object { $_.Name -match 'GeForce RTX (\d{4})' -and [int]$Matches[1] -ge 4000 }).Count -gt 0
}

# How many MSBuild projects (Jobs) and cl /MP processes per project the player builder starts.
# Measured (docs/journal/2026-11-06/issue-1-kit-build-parallelism.md, vu1-compile-cost.md): a generated-code cl process
# peaks at ~1.3 GB and a VU1 AOT slice at ~1.9 GB, so every compiler process gets the same 2 GB budget and two projects
# run when both sets fit with 6 GB to spare. Cores 0 is automatic: half the usable logical cores, at most 4. Usable cores
# are the affinity mask's, when one is set. -WholeVuBlocks (Build-Drakan.ps1 -VuBlocks Whole): the slices take ~17 GB
# each and compile one after another, so a second project needs room for one slice beside the generated-code compilers.
function Get-BuildParallelism([int]$Cores, [int]$LogicalCores, [int]$MemoryGb, [int]$UsableCores = $LogicalCores,
    [switch]$WholeVuBlocks) {
    $perProcessGb = 2
    $usable = [Math]::Max(1, [Math]::Min($UsableCores, $LogicalCores))
    $memoryCap = [Math]::Max(1, [int][Math]::Floor($MemoryGb / $perProcessGb))
    if ($Cores -gt 0) {
        # Total compiler load is about projects x processes: two projects only when there are cores for both.
        $budget = [Math]::Min($Cores, $usable)
        $jobs = if ($budget -ge 4 -and $MemoryGb -ge $(if ($WholeVuBlocks) { 17 + $perProcessGb * [int][Math]::Floor($budget / 2) } else { $perProcessGb * $budget }) + 6) { 2 } else { 1 }
        $processes = [Math]::Max(1, [Math]::Min([int][Math]::Floor($budget / $jobs), $memoryCap))
    } else {
        $budget = $usable
        $processes = [Math]::Max(1, [Math]::Min([Math]::Min(4, [int][Math]::Floor($usable / 2)), $memoryCap))
        $jobs = if ($usable -ge 2 -and $MemoryGb -ge $(if ($WholeVuBlocks) { 17 } else { $perProcessGb * $processes }) + $perProcessGb * $processes + 6) { 2 } else { 1 }
    }
    return [pscustomobject]@{ Usable = $usable; Budget = $budget; Jobs = $jobs; CompilerProcesses = $processes }
}

# Runs Build-LocalGame.ps1 (or a test stub) once; a failure while compiling is tried once more, incrementally, with one
# project and half the compiler processes, because most compile failures are the compiler running out of memory. A
# failure in any other step (a script error, a missing file) would only fail again after the same wait, so it is
# rethrown, as is any failure before the ISO was read ($Prepared, WorkDir/local-input.json, missing).
# Build-LocalGame.ps1 names its current step in $global:DrakanBuildStep.
function Invoke-BuildWithRetry([string]$Builder, [hashtable]$BuildArgs, [string]$Prepared,
    [string]$RetryMessage = 'Retrying with fewer compiler workers') {
    $global:DrakanBuildStep = $null
    try {
        & $Builder @BuildArgs
    } catch {
        if (-not (Test-Path -LiteralPath $Prepared -PathType Leaf)) { throw }
        if ($global:DrakanBuildStep -and $global:DrakanBuildStep -notlike 'Compiling the game*') { throw }
        Write-Warning $_.Exception.Message
        Write-Host "`n$RetryMessage"
        $BuildArgs.Incremental = $true
        $BuildArgs.Jobs = 1
        $processes = if ($BuildArgs.ContainsKey('CompilerProcesses')) { [int]$BuildArgs.CompilerProcesses } else { 2 }
        $BuildArgs.CompilerProcesses = [Math]::Max(1, [int][Math]::Floor($processes / 2))
        & $Builder @BuildArgs
    }
}
