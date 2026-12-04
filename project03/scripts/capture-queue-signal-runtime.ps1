param(
    [Parameter(Mandatory=$true)][string]$BuildRun,
    [Parameter(Mandatory=$true)][string]$OutputName,
    [string]$NodeExecutable='node',
    [switch]$ElectronNode,
    [ValidateRange(5,20)][int]$Repeats=5,
    [ValidateRange(1,5000)][int]$Samples=500
)
$ErrorActionPreference='Stop'
foreach($name in @($BuildRun,$OutputName)){
    if($name -notmatch '^[A-Za-z0-9-]+$'){throw 'ASCII run names required'}
}
$project=Split-Path -Parent $PSScriptRoot
$repository=Split-Path -Parent $project
$buildDirectory=Join-Path $project ('evidence-local/'+$BuildRun)
$outputDirectory=Join-Path $project ('evidence-local/'+$OutputName)
if(Test-Path -LiteralPath $outputDirectory){throw 'Output directory exists; preserve prior evidence'}
$node=(Get-Command $NodeExecutable -ErrorAction Stop).Source
$binary=Join-Path $buildDirectory 'build/p03_queue_signal_runtime_probe.exe'
if(-not(Test-Path -LiteralPath $binary)){throw 'Queue/signal/runtime probe binary is absent'}
$buildStatus=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $buildDirectory 'run-status.json') | ConvertFrom-Json
if($buildStatus.state -ne 'completed' -or $buildStatus.exit_code -ne 0 -or $buildStatus.configuration -ne 'Release'){
    throw 'Completed Release build required'
}
if(@(Get-Process cl,nmake,ninja,p03_tests,p03_queue_signal_runtime_probe -ErrorAction SilentlyContinue).Count){
    throw 'Build/test processes are still running; capture separately'
}
New-Item -ItemType Directory -Path $outputDirectory | Out-Null
$utf8=[Text.UTF8Encoding]::new($false)
$records=New-Object System.Collections.Generic.List[object]
$state=[ordered]@{schema='p03.queue-signal-runtime-capture.v1';state='started';started_utc=[DateTime]::UtcNow.ToString('o');finished_utc=$null;exit_code=$null;build_run=$BuildRun;source_manifest_sha256=$buildStatus.source_manifest_sha256;binary_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $binary).Hash.ToLowerInvariant();repeats=$Repeats;samples_per_profile=$Samples;measurement='bounded queue/WorkSignal direct operations and owner-observed LocalSimulator runtime roundtrip; component values are not additive';records=@();failure=$null}
function Write-CaptureJson([string]$name,$value){
    [IO.File]::WriteAllText((Join-Path $outputDirectory $name),($value | ConvertTo-Json -Depth 12),$utf8)
}
function Invoke-CaptureProcess([string]$executable,[string[]]$arguments,[string]$label,[switch]$nodeRuntime){
    $stdout=Join-Path $outputDirectory ($label+'.stdout')
    $stderr=Join-Path $outputDirectory ($label+'.stderr')
    if((Test-Path -LiteralPath $stdout) -or (Test-Path -LiteralPath $stderr)){throw 'Refusing to overwrite process output'}
    foreach($argument in $arguments){if($argument.Contains('"') -or $argument.EndsWith('\')){throw 'Unsupported argument quoting'}}
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=$executable
    $info.Arguments=($arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$repository
    $info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    if($nodeRuntime -and $ElectronNode){$info.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'}
    $started=[DateTime]::UtcNow.ToString('o')
    $process=[Diagnostics.Process]::Start($info)
    $affinity='unknown';$affinityError=$null
    try{$affinity=$process.ProcessorAffinity.ToInt64().ToString()}catch{$affinityError=$_.Exception.Message}
    $stream=[IO.File]::Open($stdout,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try{$process.StandardOutput.BaseStream.CopyTo($stream)}finally{$stream.Dispose()}
    $errorText=$process.StandardError.ReadToEnd();$process.WaitForExit()
    [IO.File]::WriteAllText($stderr,$errorText,$utf8)
    $record=[pscustomobject]@{label=$label;executable=$executable;arguments=$arguments;started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o');exit_code=$process.ExitCode;affinity_mask_observed=$affinity;affinity_observation_error=$affinityError;pinned_by_collector=$false;stdout=($label+'.stdout');stderr=($label+'.stderr');stdout_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $stdout).Hash.ToLowerInvariant()}
    $records.Add($record);$process.Dispose()
    if($record.exit_code -ne 0){throw "Process failed: $label exit $($record.exit_code); see retained stderr"}
    return $record
}
function Observe-Machine([string]$label){
    $power=Invoke-CaptureProcess (Join-Path $env:SystemRoot 'System32/powercfg.exe') @('/getactivescheme') ($label+'-power')
    return [ordered]@{observed_utc=[DateTime]::UtcNow.ToString('o');processor=@(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors);os=Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,OSArchitecture;system=Get-CimInstance Win32_ComputerSystem | Select-Object TotalPhysicalMemory,HypervisorPresent,SystemType;power_scheme_output=$power.stdout;numa_topology='not recorded';runtime_frequency_turbo_temperature='not recorded';isolation='Only this collector runs its benchmark processes sequentially; other machine activity is not controlled';affinity='Not set by collector; observed process masks are recorded';clock_resolution='steady_clock::period is representation metadata, not independently calibrated effective resolution'}
}
Write-CaptureJson 'capture-status.json' $state
Push-Location $repository
try{
    $toolchain=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $buildDirectory 'toolchain.json') | ConvertFrom-Json
    $cache=[IO.File]::ReadAllLines((Join-Path $buildDirectory 'build/CMakeCache.txt'),[Text.Encoding]::UTF8)
    $targetFlags=Join-Path $buildDirectory 'build/CMakeFiles/p03_queue_signal_runtime_probe.dir/flags.make'
    $targetBuild=Join-Path $buildDirectory 'build/CMakeFiles/p03_queue_signal_runtime_probe.dir/build.make'
    $coreFlags=Join-Path $buildDirectory 'build/CMakeFiles/p03_core.dir/flags.make'
    $localsimFlags=Join-Path $buildDirectory 'build/CMakeFiles/p03_localsim.dir/flags.make'
    $compilerFiles=@(Get-ChildItem -LiteralPath (Join-Path $buildDirectory 'build/CMakeFiles') -Filter CMakeCXXCompiler.cmake -File -Recurse)
    if($compilerFiles.Count -ne 1){throw 'Exact generated compiler metadata required'}
    [IO.File]::Copy($targetFlags,(Join-Path $outputDirectory 'probe-flags.make'),$false)
    [IO.File]::Copy($targetBuild,(Join-Path $outputDirectory 'probe-build.make'),$false)
    [IO.File]::Copy($coreFlags,(Join-Path $outputDirectory 'core-flags.make'),$false)
    [IO.File]::Copy($localsimFlags,(Join-Path $outputDirectory 'localsim-flags.make'),$false)
    [IO.File]::Copy($compilerFiles[0].FullName,(Join-Path $outputDirectory 'CMakeCXXCompiler.cmake'),$false)
    $allFlags=@($cache)+@([IO.File]::ReadAllLines($targetFlags,[Text.Encoding]::UTF8))+@([IO.File]::ReadAllLines($coreFlags,[Text.Encoding]::UTF8))+@([IO.File]::ReadAllLines($localsimFlags,[Text.Encoding]::UTF8))
    foreach($forbidden in @('P03_SANITIZE:BOOL=ON','/fsanitize','-fsanitize')){
        if(@($allFlags | Select-String -SimpleMatch $forbidden).Count){throw 'Ordinary Release capture required; sanitizer flags found'}
    }
    $targetBuildText=[IO.File]::ReadAllText($targetBuild)
    $coreBuildText=[IO.File]::ReadAllText((Join-Path $buildDirectory 'build/CMakeFiles/p03_core.dir/build.make'))
    $localsimBuildText=[IO.File]::ReadAllText((Join-Path $buildDirectory 'build/CMakeFiles/p03_localsim.dir/build.make'))
    if($targetBuildText.Contains('allocation_meter') -or $coreBuildText.Contains('allocation_meter') -or $localsimBuildText.Contains('allocation_meter')){
        throw 'Allocation interceptor leaked into probe/core/localsim target'
    }
    $head=(git rev-parse HEAD).Trim();if($LASTEXITCODE -ne 0){throw 'Git HEAD unavailable'}
    $diff=@(git diff --binary HEAD);if($LASTEXITCODE -ne 0){throw 'Git diff failed'}
    [IO.File]::WriteAllText((Join-Path $outputDirectory 'tracked-diff.patch'),(($diff -join "`n")+"`n"),$utf8)
    Write-CaptureJson 'provenance.json' ([ordered]@{schema='p03.queue-signal-runtime-provenance.v1';head=$head;dirty_tracked_files=@(git diff --name-only HEAD);untracked_files=@(git ls-files --others --exclude-standard);build_run=$BuildRun;build_status_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $buildDirectory 'run-status.json')).Hash.ToLowerInvariant();toolchain=$toolchain;cmake_cache=($cache | Where-Object {$_ -match '^(CMAKE_BUILD_TYPE|CMAKE_CXX_(COMPILER|FLAGS)|CMAKE_EXE_LINKER_FLAGS|P03_SANITIZE)'});generated_flag_files=@('probe-flags.make','probe-build.make','core-flags.make','localsim-flags.make','CMakeCXXCompiler.cmake');compiler_identity=@([IO.File]::ReadAllLines($compilerFiles[0].FullName,[Text.Encoding]::UTF8) | Where-Object {$_ -match '^set\(CMAKE_CXX_COMPILER(_ID|_VERSION|_FRONTEND_VARIANT)? '});node_runtime=$node;electron_node=$ElectronNode.IsPresent;measurement_mode='bounded queue/WorkSignal direct operations and owner-observed LocalSimulator runtime roundtrip; not additive';source_archive=('evidence-local/'+$BuildRun+'/source');source_manifest_sha256=$buildStatus.source_manifest_sha256;binary_sha256=$state.binary_sha256;unimplemented_metrics=@('CPU cycles/instructions/IPC/cache misses','open-loop throughput','exchange/CTP latency','worker-only execution duration','queue residence inside LocalAdapterSession','report-delivery timestamp','full t0-t7')})
    $null=Invoke-CaptureProcess $node @('--version') 'node-version' -nodeRuntime
    $null=Invoke-CaptureProcess $node @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-before' -nodeRuntime
    Write-CaptureJson 'machine-before.json' (Observe-Machine 'before')
    for($iteration=1;$iteration -le $Repeats;$iteration++){
        $label='repeat-'+$iteration.ToString('00')
        Write-CaptureJson ($label+'-environment.json') (Observe-Machine $label)
        $record=Invoke-CaptureProcess $binary @('--samples',$Samples.ToString()) $label
        $null=Invoke-CaptureProcess $node @((Join-Path $PSScriptRoot 'check-queue-signal-runtime-probe.cjs'),(Join-Path $outputDirectory $record.stdout)) ($label+'-validation') -nodeRuntime
    }
    Write-CaptureJson 'machine-after.json' (Observe-Machine 'after')
    $null=Invoke-CaptureProcess $node @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-after' -nodeRuntime
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $binary).Hash.ToLowerInvariant() -ne $state.binary_sha256){throw 'Probe binary changed during capture'}
    $state.state='completed';$state.exit_code=0
}catch{
    $state.state='failed';$state.exit_code=1;$state.failure=$_.Exception.Message
    throw
}finally{
    $state.finished_utc=[DateTime]::UtcNow.ToString('o');$state.records=$records.ToArray()
    Write-CaptureJson 'capture-status.json' $state
    Pop-Location
}
Write-Output "PASS: $Repeats independent sequential Release queue/signal/runtime runs retained in $outputDirectory; LocalSimulator is not an exchange"
