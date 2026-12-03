param(
    [Parameter(Mandatory=$true)][string]$BuildRun,
    [Parameter(Mandatory=$true)][string]$OutputName,
    [string]$NodeExecutable='node',
    [switch]$ElectronNode,
    [ValidateRange(5,20)][int]$Repeats=5,
    [ValidateRange(1,1000)][int]$Warmup=20,
    [ValidateRange(1,10000)][int]$Samples=200
)
$ErrorActionPreference='Stop'
foreach($baselineName in @($BuildRun,$OutputName)){
    if($baselineName -notmatch '^[A-Za-z0-9-]+$'){throw 'ASCII run names required'}
}
$baselineProject=Split-Path -Parent $PSScriptRoot
$baselineRepository=Split-Path -Parent $baselineProject
$baselineBuild=Join-Path $baselineProject ('evidence-local/'+$BuildRun)
$baselineDirectory=Join-Path $baselineProject ('evidence-local/'+$OutputName)
if(Test-Path -LiteralPath $baselineDirectory){throw 'Output directory exists; use a fresh OutputName'}
$baselineNode=(Get-Command $NodeExecutable -ErrorAction Stop).Source
$baselineBinary=Join-Path $baselineBuild 'build/p03_core_path_benchmark.exe'
if(-not(Test-Path -LiteralPath $baselineBinary)){throw 'Fresh path benchmark binary is absent'}
$baselineBuildStatus=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $baselineBuild 'run-status.json') | ConvertFrom-Json
if($baselineBuildStatus.configuration -ne 'Release' -or $baselineBuildStatus.state -ne 'completed' -or $baselineBuildStatus.exit_code -ne 0){throw 'Completed Release build required'}
if(@(Get-Process cl,nmake,ninja,p03_tests -ErrorAction SilentlyContinue).Count){throw 'Build/test processes are still running; capture separately'}
New-Item -ItemType Directory -Path $baselineDirectory | Out-Null
$baselineUtf8=[Text.UTF8Encoding]::new($false)
$baselineProcesses=New-Object System.Collections.Generic.List[object]
$baselineState=[ordered]@{schema='p03.core-path-capture.v1';state='started';started_utc=[DateTime]::UtcNow.ToString('o');finished_utc=$null;exit_code=$null;build_run=$BuildRun;source_manifest_sha256=$baselineBuildStatus.source_manifest_sha256;binary_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $baselineBinary).Hash.ToLowerInvariant();repeats=$Repeats;warmup=$Warmup;samples_per_profile=$Samples;records=@();failure=$null}
function Write-BaselineJson([string]$name,$value){
    [IO.File]::WriteAllText((Join-Path $baselineDirectory $name),($value | ConvertTo-Json -Depth 12),$baselineUtf8)
}
function Invoke-BaselineProcess([string]$executable,[string[]]$arguments,[string]$label,[switch]$nodeRuntime){
    $stdout=Join-Path $baselineDirectory ($label+'.stdout')
    $stderr=Join-Path $baselineDirectory ($label+'.stderr')
    if((Test-Path -LiteralPath $stdout) -or (Test-Path -LiteralPath $stderr)){throw 'Refusing to overwrite process output'}
    foreach($argument in $arguments){if($argument.Contains('"') -or $argument.EndsWith('\')){throw 'Unsupported argument quoting'}}
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=$executable
    $info.Arguments=($arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$baselineRepository
    $info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    if($nodeRuntime -and $ElectronNode){$info.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'}
    $started=[DateTime]::UtcNow.ToString('o')
    $process=[Diagnostics.Process]::Start($info)
    $affinity='unknown';$affinityError=$null
    try{$affinity=$process.ProcessorAffinity.ToInt64().ToString()}catch{$affinityError=$_.Exception.Message}
    $stream=[IO.File]::Open($stdout,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try{$process.StandardOutput.BaseStream.CopyTo($stream)}finally{$stream.Dispose()}
    $errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    [IO.File]::WriteAllText($stderr,$errors,$baselineUtf8)
    $record=[pscustomobject]@{label=$label;executable=$executable;arguments=$arguments;started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o');exit_code=$process.ExitCode;affinity_mask_observed=$affinity;affinity_observation_error=$affinityError;pinned_by_collector=$false;stdout=($label+'.stdout');stderr=($label+'.stderr');stdout_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $stdout).Hash.ToLowerInvariant()}
    $baselineProcesses.Add($record);$process.Dispose()
    if($record.exit_code -ne 0){throw "Process failed: $label exit $($record.exit_code); see retained stderr"}
    return $record
}
function Observe-BaselineMachine([string]$label){
    $power=Invoke-BaselineProcess (Join-Path $env:SystemRoot 'System32/powercfg.exe') @('/getactivescheme') ($label+'-power')
    return [ordered]@{observed_utc=[DateTime]::UtcNow.ToString('o');processor=@(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors);os=Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,OSArchitecture;system=Get-CimInstance Win32_ComputerSystem | Select-Object TotalPhysicalMemory,HypervisorPresent,SystemType;power_scheme_output=$power.stdout;numa_topology='not recorded';runtime_frequency_turbo_temperature='not recorded';isolation='Only this collector runs its benchmark processes sequentially; other machine activity is not controlled';affinity='Not set by collector; observed process masks are recorded';clock_resolution='steady_clock::period is representation metadata, not independently calibrated effective resolution'}
}
Write-BaselineJson 'capture-status.json' $baselineState
Push-Location $baselineRepository
try{
    $baselineToolchain=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $baselineBuild 'toolchain.json') | ConvertFrom-Json
    # Get-Content lines carry provider/drive ETS properties in Windows PowerShell 5.
    # Serialize plain .NET strings, never the provider object graph.
    $baselineCache=[IO.File]::ReadAllLines((Join-Path $baselineBuild 'build/CMakeCache.txt'),[Text.Encoding]::UTF8)
    $baselineTargetFlags=Join-Path $baselineBuild 'build/CMakeFiles/p03_core_path_benchmark.dir/flags.make'
    $baselineCoreFlags=Join-Path $baselineBuild 'build/CMakeFiles/p03_core.dir/flags.make'
    $baselineCompilerFiles=@(Get-ChildItem -LiteralPath (Join-Path $baselineBuild 'build/CMakeFiles') -Filter CMakeCXXCompiler.cmake -File -Recurse)
    if($baselineCompilerFiles.Count -ne 1){throw 'Exact generated compiler metadata required'}
    [IO.File]::Copy($baselineTargetFlags,(Join-Path $baselineDirectory 'benchmark-flags.make'),$false)
    [IO.File]::Copy($baselineCoreFlags,(Join-Path $baselineDirectory 'core-flags.make'),$false)
    [IO.File]::Copy($baselineCompilerFiles[0].FullName,(Join-Path $baselineDirectory 'CMakeCXXCompiler.cmake'),$false)
    $baselineAllFlags=@($baselineCache)+@([IO.File]::ReadAllLines($baselineTargetFlags,[Text.Encoding]::UTF8))+@([IO.File]::ReadAllLines($baselineCoreFlags,[Text.Encoding]::UTF8))
    foreach($forbidden in @('P03_SANITIZE:BOOL=ON','/fsanitize','-fsanitize')){
        if(@($baselineAllFlags | Select-String -SimpleMatch $forbidden).Count){throw 'Sanitizer flags present; ordinary Release capture required'}
    }
    $baselineHead=(git rev-parse HEAD).Trim();if($LASTEXITCODE -ne 0){throw 'Git HEAD unavailable'}
    $baselineDiff=@(git diff --binary HEAD);if($LASTEXITCODE -ne 0){throw 'Git diff failed'}
    [IO.File]::WriteAllText((Join-Path $baselineDirectory 'tracked-diff.patch'),(($baselineDiff -join "`n")+"`n"),$baselineUtf8)
    Write-BaselineJson 'provenance.json' ([ordered]@{schema='p03.core-path-provenance.v1';head=$baselineHead;dirty_tracked_files=@(git diff --name-only HEAD);untracked_files=@(git ls-files --others --exclude-standard);build_run=$BuildRun;build_status_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $baselineBuild 'run-status.json')).Hash.ToLowerInvariant();toolchain=$baselineToolchain;cmake_cache=($baselineCache | Where-Object {$_ -match '^(CMAKE_BUILD_TYPE|CMAKE_CXX_(COMPILER|FLAGS)|CMAKE_EXE_LINKER_FLAGS|P03_SANITIZE)'});generated_flag_files=@('benchmark-flags.make','core-flags.make','CMakeCXXCompiler.cmake');compiler_identity=@([IO.File]::ReadAllLines($baselineCompilerFiles[0].FullName,[Text.Encoding]::UTF8) | Where-Object {$_ -match '^set\(CMAKE_CXX_COMPILER(_ID|_VERSION|_FRONTEND_VARIANT)? '});node_runtime=$baselineNode;electron_node=$ElectronNode.IsPresent;measurement_mode='latency only; no allocation interception or CPU profiling';source_archive=('evidence-local/'+$BuildRun+'/source');source_manifest_sha256=$baselineBuildStatus.source_manifest_sha256;binary_sha256=$baselineState.binary_sha256;unimplemented_metrics=@('orders/events open-loop throughput','allocation counts/bytes','cycles/instructions/IPC/cache misses','queue wait/depth','real Journal wait','complete t0-t7')})
    $null=Invoke-BaselineProcess $baselineNode @('--version') 'node-version' -nodeRuntime
    $null=Invoke-BaselineProcess $baselineNode @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-before' -nodeRuntime
    Write-BaselineJson 'machine-before.json' (Observe-BaselineMachine 'before')
    for($iteration=1;$iteration -le $Repeats;$iteration++){
        $label='repeat-'+$iteration.ToString('00')
        Write-BaselineJson ($label+'-environment.json') (Observe-BaselineMachine $label)
        $record=Invoke-BaselineProcess $baselineBinary @('--warmup',$Warmup.ToString(),'--samples',$Samples.ToString()) $label
        $null=Invoke-BaselineProcess $baselineNode @((Join-Path $PSScriptRoot 'check-core-path-benchmark.cjs'),(Join-Path $baselineDirectory $record.stdout)) ($label+'-validation') -nodeRuntime
    }
    Write-BaselineJson 'machine-after.json' (Observe-BaselineMachine 'after')
    $null=Invoke-BaselineProcess $baselineNode @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-after' -nodeRuntime
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $baselineBinary).Hash.ToLowerInvariant() -ne $baselineState.binary_sha256){throw 'Benchmark binary changed during capture'}
    $baselineState.state='completed';$baselineState.exit_code=0
}catch{
    $baselineState.state='failed';$baselineState.exit_code=1;$baselineState.failure=$_.Exception.Message
    throw
}finally{
    $baselineState.finished_utc=[DateTime]::UtcNow.ToString('o');$baselineState.records=$baselineProcesses.ToArray()
    Write-BaselineJson 'capture-status.json' $baselineState
    Pop-Location
}
Write-Output "PASS: $Repeats separate sequential Release processes; raw outputs and validation records retained in $baselineDirectory"
