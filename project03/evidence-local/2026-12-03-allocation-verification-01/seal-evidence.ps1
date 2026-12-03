$ErrorActionPreference='Stop'
$allocationProject=Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$allocationUtf8=[Text.UTF8Encoding]::new($false)
function Read-AllocationJson([string]$path){Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json}
function Hash-AllocationFile([string]$path){(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
function Check-Manifest([string]$directory){
    $records=[IO.File]::ReadAllLines((Join-Path $directory 'checksums.sha256'))
    foreach($record in $records){
        if($record -notmatch '^([0-9a-f]{64})  (.+)$'){throw 'Malformed checksum record'}
        if((Hash-AllocationFile (Join-Path $directory $Matches[2])) -cne $Matches[1]){throw 'Historical checksum changed'}
    }
    return $records.Count
}
$closure=Join-Path $PSScriptRoot 'closure-2026-12-03.json'
if(Test-Path -LiteralPath $closure){throw 'Preserve previous closure'}
$allocationRepo=Split-Path -Parent $allocationProject
git -C $allocationRepo diff --quiet HEAD -- project03/src project03/include project03/tests
if($LASTEXITCODE -ne 0){throw 'Business implementation or tests changed from HEAD'}
$builds=@()
foreach($run in @('2026-12-03-allocation-debug-01','2026-12-03-allocation-release-01')){
    $root=Join-Path $allocationProject ('evidence-local/'+$run)
    $status=Read-AllocationJson (Join-Path $root 'run-status.json')
    if($status.state -ne 'completed' -or $status.exit_code -ne 0){throw 'Incomplete build'}
    $sources=Read-AllocationJson (Join-Path $root 'build-source-manifest.json')
    if((Hash-AllocationFile (Join-Path $root 'build-source-manifest.json')) -cne $status.source_manifest_sha256){throw 'Source manifest fingerprint differs'}
    foreach($record in $sources){
        if((Hash-AllocationFile (Join-Path $allocationProject $record.path)) -cne $record.sha256){throw 'Current source differs'}
        if((Hash-AllocationFile (Join-Path (Join-Path $root 'source') $record.path)) -cne $record.sha256){throw 'Archived source differs'}
    }
    foreach($artifact in $status.artifacts){
        if((Hash-AllocationFile (Join-Path $root $artifact.path)) -cne $artifact.sha256){throw 'Build artifact differs'}
    }
    $builds+=@([ordered]@{run=$run;source_count=$sources.Count;source_manifest_sha256=$status.source_manifest_sha256;legacy_artifacts_verified=$status.artifacts.Count;probe_sha256=Hash-AllocationFile (Join-Path $root 'build/p03_core_allocation_probe.exe')})
}
if($builds[0].source_manifest_sha256 -cne $builds[1].source_manifest_sha256){throw 'Debug/Release source input differs'}
$verification=Read-AllocationJson (Join-Path $PSScriptRoot 'status.json')
if($verification.state -ne 'completed' -or @($verification.records | Where-Object {$_.actual_exit -ne $_.expected_exit}).Count){throw 'Verification incomplete'}
$captureRoot=Join-Path $allocationProject 'evidence-local/2026-12-03-allocation-capture-01'
$capture=Read-AllocationJson (Join-Path $captureRoot 'capture-status.json')
if($capture.state -ne 'completed' -or $capture.exit_code -ne 0 -or @($capture.records | Where-Object {$_.exit_code -ne 0}).Count){throw 'Capture incomplete'}
foreach($record in $capture.records){
    if((Hash-AllocationFile (Join-Path $captureRoot $record.stdout)) -cne $record.stdout_sha256){throw 'Raw process stdout changed'}
}
if($capture.binary_sha256 -cne $builds[1].probe_sha256){throw 'Captured executable differs'}
$summary=Read-AllocationJson (Join-Path $captureRoot 'summary.json')
if($summary.measured_steps -ne 2000 -or $summary.profiles -ne 20){throw 'Allocation observations incomplete'}
$rejections=Read-AllocationJson (Join-Path $PSScriptRoot 'capture-rejection-status.json')
if($rejections.state -ne 'completed' -or -not $rejections.existing_capture_unchanged -or -not $rejections.debug_output_not_created){throw 'Collector rejection evidence incomplete'}
$historical=@()
foreach($run in @('2026-11-30-resume-audit','2026-12-01-contract-gate','2026-12-02-path-baseline-02','2026-12-02-path-verification-02')){
    $historical+=@([ordered]@{run=$run;verified_files=Check-Manifest (Join-Path $allocationProject ('evidence-local/'+$run))})
}
$result=[ordered]@{schema='p03.allocation-closure.v1';date_asia_tokyo='2026-12-03';state='completed';builds=$builds;verification_processes=$verification.records.Count;capture_processes=$capture.records.Count;release_measured_steps=$summary.measured_steps;profiles=$summary.profiles;historical_manifests=$historical;new_sanitizer_run=$false;production_source_modified=$false}
[IO.File]::WriteAllText($closure,($result | ConvertTo-Json -Depth 10),$allocationUtf8)
foreach($directory in @($captureRoot,$PSScriptRoot)){
    $manifest=Join-Path $directory 'checksums.sha256';if(Test-Path -LiteralPath $manifest){throw 'Preserve existing seal'}
    $lines=@(Get-ChildItem -LiteralPath $directory -File | Sort-Object Name | ForEach-Object {(Hash-AllocationFile $_.FullName)+'  '+$_.Name})
    [IO.File]::WriteAllText($manifest,(($lines -join "`n")+"`n"),[Text.Encoding]::ASCII)
    $verified=Check-Manifest $directory
    Write-Output "PASS: $verified exact-byte hashes in $directory"
}
