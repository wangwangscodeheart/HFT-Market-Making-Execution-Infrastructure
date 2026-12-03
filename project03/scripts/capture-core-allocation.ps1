param(
    [Parameter(Mandatory=$true)][string]$BuildRun,
    [Parameter(Mandatory=$true)][string]$OutputName,
    [string]$NodeExecutable='node',
    [switch]$ElectronNode,
    [ValidateRange(5,20)][int]$Repeats=5,
    [ValidateRange(1,1000)][int]$Warmup=5,
    [ValidateRange(1,1000)][int]$Samples=20
)
$ErrorActionPreference='Stop'
foreach($allocationName in @($BuildRun,$OutputName)){
    if($allocationName -notmatch '^[A-Za-z0-9-]+$'){throw 'ASCII run names required'}
}
$allocationProject=Split-Path -Parent $PSScriptRoot
$allocationRepository=Split-Path -Parent $allocationProject
$allocationBuild=Join-Path $allocationProject ('evidence-local/'+$BuildRun)
$allocationDirectory=Join-Path $allocationProject ('evidence-local/'+$OutputName)
if(Test-Path -LiteralPath $allocationDirectory){throw 'Output directory exists; preserve prior evidence'}
$allocationNode=(Get-Command $NodeExecutable -ErrorAction Stop).Source
$allocationBinary=Join-Path $allocationBuild 'build/p03_core_allocation_probe.exe'
if(-not(Test-Path -LiteralPath $allocationBinary)){throw 'Allocation probe binary missing'}
$allocationBuildStatus=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $allocationBuild 'run-status.json') | ConvertFrom-Json
if($allocationBuildStatus.state -ne 'completed' -or $allocationBuildStatus.exit_code -ne 0 -or $allocationBuildStatus.configuration -ne 'Release'){throw 'Completed Release build required'}
if(@(Get-Process cl,nmake,ninja,p03_tests -ErrorAction SilentlyContinue).Count){throw 'Finish builds/tests before capture'}
New-Item -ItemType Directory -Path $allocationDirectory | Out-Null
$allocationUtf8=[Text.UTF8Encoding]::new($false)
$allocationRecords=New-Object System.Collections.Generic.List[object]
$allocationState=[ordered]@{schema='p03.core-allocation-capture.v1';state='started';started_utc=[DateTime]::UtcNow.ToString('o');finished_utc=$null;exit_code=$null;build_run=$BuildRun;source_manifest_sha256=$allocationBuildStatus.source_manifest_sha256;binary_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $allocationBinary).Hash.ToLowerInvariant();repeats=$Repeats;warmup=$Warmup;samples_per_profile=$Samples;measurement='allocation counts only; no latency';records=@();failure=$null}
function Write-AllocationJson([string]$name,$value){
    [IO.File]::WriteAllText((Join-Path $allocationDirectory $name),($value | ConvertTo-Json -Depth 10),$allocationUtf8)
}
function Invoke-AllocationProcess([string]$executable,[string[]]$arguments,[string]$label,[switch]$nodeRuntime){
    $stdout=Join-Path $allocationDirectory ($label+'.stdout');$stderr=Join-Path $allocationDirectory ($label+'.stderr')
    if((Test-Path -LiteralPath $stdout) -or (Test-Path -LiteralPath $stderr)){throw 'Refusing to overwrite process output'}
    foreach($argument in $arguments){if($argument.Contains('"') -or $argument.EndsWith('\')){throw 'Unsupported argument quoting'}}
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=$executable;$info.Arguments=($arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$allocationRepository;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    if($nodeRuntime -and $ElectronNode){$info.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'}
    $start=[DateTime]::UtcNow.ToString('o');$process=[Diagnostics.Process]::Start($info)
    $stream=[IO.File]::Open($stdout,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try{$process.StandardOutput.BaseStream.CopyTo($stream)}finally{$stream.Dispose()}
    $errorText=$process.StandardError.ReadToEnd();$process.WaitForExit()
    [IO.File]::WriteAllText($stderr,$errorText,$allocationUtf8)
    $record=[pscustomobject]@{label=$label;executable=$executable;arguments=$arguments;started_utc=$start;finished_utc=[DateTime]::UtcNow.ToString('o');exit_code=$process.ExitCode;stdout=($label+'.stdout');stderr=($label+'.stderr');stdout_sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $stdout).Hash.ToLowerInvariant()}
    $allocationRecords.Add($record);$process.Dispose()
    if($record.exit_code -ne 0){throw "Process failed: $label, exit $($record.exit_code)"}
    return $record
}
Write-AllocationJson 'capture-status.json' $allocationState
Push-Location $allocationRepository
try{
    $cache=[IO.File]::ReadAllLines((Join-Path $allocationBuild 'build/CMakeCache.txt'),[Text.Encoding]::UTF8)
    $allFlags=@($cache)
    foreach($target in @('p03_core_allocation_probe','p03_core','p03_core_path_benchmark','p03_tests')){
        $targetDir=Join-Path $allocationBuild ('build/CMakeFiles/'+$target+'.dir')
        foreach($name in @('flags.make','build.make')){
            $file=Join-Path $targetDir $name
            [IO.File]::Copy($file,(Join-Path $allocationDirectory ($target+'-'+$name)),$false)
            $allFlags+=@([IO.File]::ReadAllLines($file,[Text.Encoding]::UTF8))
        }
    }
    foreach($forbidden in @('P03_SANITIZE:BOOL=ON','/fsanitize','-fsanitize')){
        if(@($allFlags | Select-String -SimpleMatch $forbidden).Count){throw 'Separate ordinary Release allocation capture required'}
    }
    foreach($normalTarget in @('p03_core','p03_core_path_benchmark','p03_tests')){
        $normalBuild=[IO.File]::ReadAllText((Join-Path $allocationDirectory ($normalTarget+'-build.make')))
        if($normalBuild.Contains('allocation_meter')){throw 'Allocation override leaked into a normal target'}
    }
    $compilerFiles=@(Get-ChildItem -LiteralPath (Join-Path $allocationBuild 'build/CMakeFiles') -Filter CMakeCXXCompiler.cmake -File -Recurse)
    if($compilerFiles.Count -ne 1){throw 'Exact compiler metadata required'}
    [IO.File]::Copy($compilerFiles[0].FullName,(Join-Path $allocationDirectory 'CMakeCXXCompiler.cmake'),$false)
    $head=(git rev-parse HEAD).Trim();if($LASTEXITCODE){throw 'Git HEAD failed'}
    $diff=@(git diff --binary HEAD);if($LASTEXITCODE){throw 'Git diff failed'}
    [IO.File]::WriteAllText((Join-Path $allocationDirectory 'tracked-diff.patch'),(($diff -join "`n")+"`n"),$allocationUtf8)
    Write-AllocationJson 'provenance.json' ([ordered]@{schema='p03.allocation-provenance.v1';head=$head;dirty_tracked_files=@(git diff --name-only HEAD);untracked_files=@(git ls-files --others --exclude-standard);build_run=$BuildRun;source_manifest_sha256=$allocationBuildStatus.source_manifest_sha256;toolchain=(Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $allocationBuild 'toolchain.json') | ConvertFrom-Json);compiler_identity=@([IO.File]::ReadAllLines($compilerFiles[0].FullName,[Text.Encoding]::UTF8) | Where-Object {$_ -match '^set\(CMAKE_CXX_COMPILER(_ID|_VERSION|_FRONTEND_VARIANT)? '});cache_flags=@($cache | Where-Object {$_ -match '^(CMAKE_BUILD_TYPE|CMAKE_CXX_FLAGS|CMAKE_EXE_LINKER_FLAGS|P03_SANITIZE)'});node_runtime=$allocationNode;electron_node=$ElectronNode.IsPresent;processor=@(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors);os=Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,OSArchitecture;memory=Get-CimInstance Win32_ComputerSystem | Select-Object TotalPhysicalMemory;scope='Current measured thread replaceable C++ allocation calls only';not_measured=@('latency','malloc calls','RSS/live/peak heap','allocator overhead','CPU hardware counters','queue/network/Journal')})
    $null=Invoke-AllocationProcess $allocationNode @('--version') 'node-version' -nodeRuntime
    $null=Invoke-AllocationProcess $allocationNode @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-before' -nodeRuntime
    $selftest=Invoke-AllocationProcess $allocationBinary @('--self-test') 'meter-selftest'
    $null=Invoke-AllocationProcess $allocationNode @((Join-Path $PSScriptRoot 'check-core-allocation-probe.cjs'),'--self-test-input',(Join-Path $allocationDirectory $selftest.stdout)) 'meter-selftest-validation' -nodeRuntime
    for($i=1;$i -le $Repeats;$i++){
        $label='repeat-'+$i.ToString('00')
        $measurement=Invoke-AllocationProcess $allocationBinary @('--warmup',$Warmup.ToString(),'--samples',$Samples.ToString()) $label
        $null=Invoke-AllocationProcess $allocationNode @((Join-Path $PSScriptRoot 'check-core-allocation-probe.cjs'),(Join-Path $allocationDirectory $measurement.stdout)) ($label+'-validation') -nodeRuntime
    }
    $null=Invoke-AllocationProcess $allocationNode @((Join-Path $PSScriptRoot 'verify-run.cjs'),$BuildRun) 'source-after' -nodeRuntime
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $allocationBinary).Hash.ToLowerInvariant() -ne $allocationState.binary_sha256){throw 'Probe binary changed during capture'}
    $allocationState.state='completed';$allocationState.exit_code=0
}catch{
    $allocationState.state='failed';$allocationState.exit_code=1;$allocationState.failure=$_.Exception.Message
    throw
}finally{
    $allocationState.finished_utc=[DateTime]::UtcNow.ToString('o');$allocationState.records=$allocationRecords.ToArray()
    Write-AllocationJson 'capture-status.json' $allocationState
    Pop-Location
}
Write-Output "PASS: allocation counts from $Repeats independent processes retained in $allocationDirectory; no latency measured"
