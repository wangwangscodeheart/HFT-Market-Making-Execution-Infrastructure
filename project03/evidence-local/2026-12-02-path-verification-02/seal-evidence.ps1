$ErrorActionPreference='Stop'
$sealRoot='D:\HFT Market Making & Execution Infrastructure'
$sealVerification=$PSScriptRoot
$sealCapture=Join-Path $sealRoot 'project03/evidence-local/2026-12-02-path-baseline-02'
$sealClosure=Join-Path $sealVerification 'closure-2026-12-03.json'
foreach($sealTarget in @($sealClosure,(Join-Path $sealCapture 'checksums.sha256'),(Join-Path $sealVerification 'checksums.sha256'))){
    if(Test-Path -LiteralPath $sealTarget){throw "Refusing to overwrite $sealTarget"}
}
function Seal-Directory([string]$directory){
    $records=@(Get-ChildItem -LiteralPath $directory -File | Sort-Object Name | ForEach-Object {
        (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash.ToLowerInvariant()+'  '+$_.Name
    })
    [IO.File]::WriteAllText((Join-Path $directory 'checksums.sha256'),(($records -join "`n")+"`n"),[Text.UTF8Encoding]::new($false))
    return $records.Count
}
function Check-Directory([string]$directory){
    $count=0
    foreach($line in [IO.File]::ReadAllLines((Join-Path $directory 'checksums.sha256'))){
        if($line -notmatch '^([0-9a-f]{64})  ([A-Za-z0-9_.-]+)$'){throw 'Invalid checksum entry'}
        $expected=$Matches[1];$name=$Matches[2]
        if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $directory $name)).Hash.ToLowerInvariant() -ne $expected){throw "Checksum mismatch: $name"}
        $count++
    }
    return $count
}
Push-Location $sealRoot
try{
    git diff --quiet HEAD -- project03/src project03/include project03/tests
    if($LASTEXITCODE -ne 0){throw 'Business source or tests changed'}
    $capture=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $sealCapture 'capture-status.json') | ConvertFrom-Json
    if($capture.state -ne 'completed' -or $capture.exit_code -ne 0 -or $capture.repeats -ne 5 -or $capture.records.Count -ne 20){throw 'Capture did not complete'}
    foreach($record in $capture.records){
        if($record.exit_code -ne 0 -or (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $sealCapture $record.stdout)).Hash.ToLowerInvariant() -ne $record.stdout_sha256){throw 'Captured process or stdout hash failed'}
    }
    $summary=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $sealCapture 'summary.json') | ConvertFrom-Json
    if($summary.measured_step_samples -ne 40000 -or $summary.rows.Count -ne 40 -or $summary.p999_supported -or $summary.formal_SLO_or_optimization_claim){throw 'Summary scope or counts incorrect'}
    $verification=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $sealVerification 'status.json') | ConvertFrom-Json
    if($verification.Count -ne 16 -or @($verification | Where-Object {$_.actual_exit -ne $_.expected_exit}).Count){throw 'Correctness or CLI control failed'}
    $rejections=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $sealVerification 'capture-rejection-status.json') | ConvertFrom-Json
    if(-not $rejections.passed -or -not $rejections.rejected_debug_directory_absent -or $rejections.records.Count -ne 2){throw 'Collector rejection checks incomplete'}
    $runs=@()
    foreach($runName in @('2026-12-02-path-debug-02','2026-12-02-path-release-02')){
        $runDir=Join-Path $sealRoot ('project03/evidence-local/'+$runName)
        $run=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $runDir 'run-status.json') | ConvertFrom-Json
        $manifestPath=Join-Path $runDir 'build-source-manifest.json'
        if($run.state -ne 'completed' -or $run.exit_code -ne 0 -or $run.artifacts.Count -ne 40 -or $run.source_manifest_sha256 -ne $capture.source_manifest_sha256){throw 'Final build state inconsistent'}
        if((Get-FileHash -Algorithm SHA256 -LiteralPath $manifestPath).Hash.ToLowerInvariant() -ne $run.source_manifest_sha256){throw 'Source manifest changed'}
        $sources=Get-Content -Raw -Encoding UTF8 -LiteralPath $manifestPath | ConvertFrom-Json
        foreach($source in $sources){
            foreach($sourceRoot in @((Join-Path $sealRoot 'project03'),(Join-Path $runDir 'source'))){
                if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $sourceRoot $source.path)).Hash.ToLowerInvariant() -ne $source.sha256){throw "Source mismatch: $($source.path)"}
            }
        }
        foreach($artifact in $run.artifacts){
            if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $runDir $artifact.path)).Hash.ToLowerInvariant() -ne $artifact.sha256){throw 'Build artifact changed'}
        }
        $aggregate=Select-String -LiteralPath (Join-Path $runDir 'tests.log') -Pattern '^RESULT cases=345 failed=0 assertions=93924$'
        if($aggregate.Count -ne 1){throw 'Unexpected aggregate result'}
        $runs+=[pscustomobject]@{run=$runName;source_files=$sources.Count;source_manifest_sha256=$run.source_manifest_sha256;artifact_hashes_verified=40;cases=345;assertions=93924;exit_code=0}
    }
    $binary=Join-Path $sealRoot ('project03/evidence-local/'+$capture.build_run+'/build/p03_core_path_benchmark.exe')
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $binary).Hash.ToLowerInvariant() -ne $capture.binary_sha256){throw 'Benchmark binary changed'}
    $oldNov30=Check-Directory (Join-Path $sealRoot 'project03/evidence-local/2026-11-30-resume-audit')
    $oldDec1=Check-Directory (Join-Path $sealRoot 'project03/evidence-local/2026-12-01-contract-gate')
    $documents=@('project03/docs/CORE_PATH_BASELINE_2026-12-02.md','project03/README.md') | ForEach-Object {
        [pscustomobject]@{path=$_;sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash.ToLowerInvariant()}
    }
    $closure=[ordered]@{schema='p03.core-path-baseline-closure.v1';sealed_utc=[DateTime]::UtcNow.ToString('o');closure_date='2026-12-03 Asia/Tokyo';measurement_date='2026-12-02 Asia/Tokyo';git_head=(git rev-parse HEAD);runs=$runs;step_samples=40000;timer_pairs=2500;correctness_and_CLI_processes=16;collector_rejection_controls=2;data_negative_controls_per_measurement=50;benchmark_binary_sha256=$capture.binary_sha256;documents=@($documents);older_checksum_entries_verified=@($oldNov30,$oldDec1);initial_capture='Attempt01 interrupted before measurement, 0 samples; original files preserved';not_claimed=@('Complete performance plan or M3 acceptance','P99.9 statistical support','Optimization gain or SLO','Throughput/allocation/CPU-counter/queue/Journal/end-to-end metrics','New sanitizer results','Push of this new performance change');checksum_scope='Each new checksum manifest covers only its own top-level files, excluding itself; no full build-tree or repository seal'}
    [IO.File]::WriteAllText($sealClosure,($closure | ConvertTo-Json -Depth 10),[Text.UTF8Encoding]::new($false))
    $captureFiles=Seal-Directory $sealCapture
    $verificationFiles=Seal-Directory $sealVerification
    if((Check-Directory $sealCapture) -ne $captureFiles -or (Check-Directory $sealVerification) -ne $verificationFiles){throw 'Final checksum count mismatch'}
    Write-Output "SEALED: capture=$captureFiles files; verification=$verificationFiles files; old manifests=$oldNov30+$oldDec1 entries intact; 40000 measured steps"
}finally{Pop-Location}
