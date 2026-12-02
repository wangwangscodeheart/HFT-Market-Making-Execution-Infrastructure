$ErrorActionPreference='Stop'
$contractRoot='D:\HFT Market Making & Execution Infrastructure'
$contractDirectory=Join-Path $contractRoot 'project03/evidence-local/2026-12-01-contract-gate'
$contractSummary=Join-Path $contractDirectory 'summary.json'
$contractChecksums=Join-Path $contractDirectory 'checksums.sha256'
foreach($contractTarget in @($contractSummary,$contractChecksums)){
    if(Test-Path -LiteralPath $contractTarget){throw "Refusing to overwrite $contractTarget"}
}
function Verify-Checksums([string]$directory){
    $verified=0
    foreach($line in Get-Content -LiteralPath (Join-Path $directory 'checksums.sha256')){
        if($line -notmatch '^([0-9a-f]{64})  ([A-Za-z0-9_.-]+)$'){throw 'Invalid nonrecursive checksum line'}
        $expected=$Matches[1];$name=$Matches[2]
        if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $directory $name)).Hash.ToLowerInvariant() -ne $expected){throw "Checksum mismatch: $name"}
        $verified++
    }
    return $verified
}
Push-Location $contractRoot
try{
    git diff --quiet HEAD -- project03/src project03/include project03/CMakeLists.txt project03/examples project03/diagnostics
    if($LASTEXITCODE -ne 0){throw 'Business/build-design source changed outside this work package'}
    $contractChanged=@(git diff --name-only)
    if(@(Compare-Object ($contractChanged | Sort-Object) (@('project03/README.md','project03/tests/oms_tests.cpp') | Sort-Object)).Count){throw 'Unexpected tracked changes'}
    $contractPrevious=Verify-Checksums (Join-Path $contractRoot 'project03/evidence-local/2026-11-30-resume-audit')
    $contractRuns=@()
    foreach($contractRun in @('2026-12-01-contract-debug-01','2026-12-01-contract-release-01')){
        $contractBuild=Join-Path $contractRoot ('project03/evidence-local/'+$contractRun)
        $contractStatus=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractBuild 'run-status.json') | ConvertFrom-Json
        if($contractStatus.state -ne 'completed' -or $contractStatus.exit_code -ne 0 -or $contractStatus.artifacts.Count -ne 40){throw 'Build incomplete'}
        foreach($contractArtifact in $contractStatus.artifacts){
            if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $contractBuild $contractArtifact.path)).Hash.ToLowerInvariant() -ne $contractArtifact.sha256){throw 'Build artifact changed'}
        }
        $contractReport=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory ($contractRun+'-contracts.json')) | ConvertFrom-Json
        if($contractReport.result -ne 'LOCAL_CONTRACT_TRACEABILITY_CHECK_PASSED' -or $contractReport.cases -ne 345 -or $contractReport.assertions -ne 93924 -or $contractReport.contracts.Count -ne 24){throw 'Contract report unexpected'}
        if($contractReport.source_manifest_sha256 -ne $contractStatus.source_manifest_sha256){throw 'Contract report belongs to another source build'}
        $contractSources=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractBuild 'build-source-manifest.json') | ConvertFrom-Json
        foreach($contractSource in $contractSources){
            if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path (Join-Path $contractRoot 'project03') $contractSource.path)).Hash.ToLowerInvariant() -ne $contractSource.sha256){throw 'Current build input changed after verification'}
        }
        $contractRuns+=[pscustomobject]@{run=$contractRun;configuration=$contractStatus.configuration;source_manifest_sha256=$contractStatus.source_manifest_sha256;source_files=$contractSources.Count;artifact_hashes_verified=40;cases=$contractReport.cases;assertions=$contractReport.assertions;contracts=$contractReport.contracts.Count;linked_unique_tests=$contractReport.linked_unique_tests;linked_test_assertions=$contractReport.linked_test_assertions;formal_acceptance=$contractReport.boundaries.formal_acceptance;external_validation=$contractReport.boundaries.external_validation}
    }
    $contractValidation=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory 'validation-exits.json') | ConvertFrom-Json
    if($contractValidation.Count -ne 15 -or @($contractValidation | Where-Object {$_.actual_exit -ne $_.expected_exit}).Count){throw 'Validation commands did not match expected exits'}
    $contractAsan=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory 'asan-v2-status.json') | ConvertFrom-Json
    if($contractAsan.exit_code -ne 0 -or -not $contractAsan.source_unchanged){throw 'ASan run not clean'}
    [xml]$contractJunit=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory 'asan-v2-junit.xml')
    if($contractJunit.testsuite.tests -ne '345' -or $contractJunit.testsuite.failures -ne '0' -or $contractJunit.testsuite.skipped -ne '0'){throw 'ASan CTest results unexpected'}
    $contractAsanFlags=@(Select-String -LiteralPath (Join-Path $contractDirectory 'asan-v2-build/build.ninja') -Pattern '^  FLAGS =')
    if($contractAsanFlags.Count -ne 65 -or @($contractAsanFlags | Where-Object Line -match '/fsanitize=address').Count -ne 65){throw 'ASan compile flags not confirmed'}
    $contractAsanSources=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory 'asan-v2-source-manifest.json') | ConvertFrom-Json
    if($contractAsanSources.Count -ne $contractSources.Count){throw 'ASan source set differs'}
    foreach($contractSource in $contractAsanSources){
        if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path (Join-Path $contractRoot 'project03') $contractSource.path)).Hash.ToLowerInvariant() -ne $contractSource.sha256){throw 'ASan source changed'}
    }
    $contractDocs=@('project03/README.md','project03/docs/M1A_CONTRACT_EVIDENCE_2026-12-01.md') | ForEach-Object {
        [pscustomobject]@{path=$_;sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash.ToLowerInvariant()}
    }
    $contractResult=[ordered]@{schema='p03.contract-work-package.v1';sealed_utc=[DateTime]::UtcNow.ToString('o');user_date_timezone='2026-12-01 Asia/Tokyo';head=(git rev-parse HEAD);business_source_changes=0;tracked_changes=$contractChanged;documentation_hashes=@($contractDocs);runs=$contractRuns;validation_commands=15;negative_contract_controls_each_run=34;asan_state='passed MSVC address-only, source unchanged, CTest345/345 and aggregate345/93924, full command exit0';asan_compile_flags_verified=65;failed_attempt='Initial ASan path bootstrap failure preserved; not a business test or ASan pass';historical_Nov30_checksum_files_reverified=$contractPrevious;functional_outputs='14 primary + 2 demo logs; 3 runs; 48 hashes identical';boundaries=@('No formal user acceptance','No external CTP/SimNow validation','No new Linux/UBSan/LSan/TSan results','No formal performance result; builds overlapped','No business feature/runtime/Writer/Bridge implementation','No commit or push');checksum_scope='Nonrecursive files in this directory except checksums.sha256; build tree excluded. Debug/Release40 artifacts independently verified.'}
    $contractUtf8=[Text.UTF8Encoding]::new($false)
    [IO.File]::WriteAllText($contractSummary,($contractResult | ConvertTo-Json -Depth 10),$contractUtf8)
    $contractLines=@(Get-ChildItem -LiteralPath $contractDirectory -File | Where-Object Name -ne 'checksums.sha256' | Sort-Object Name | ForEach-Object {
        (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash.ToLowerInvariant()+'  '+$_.Name
    })
    [IO.File]::WriteAllText($contractChecksums,(($contractLines -join "`n")+"`n"),$contractUtf8)
    $contractVerified=Verify-Checksums $contractDirectory
    Write-Output "SEALED: today=$contractVerified checksum files; prior_Nov30=$contractPrevious unchanged; Debug/Release40 artifacts each; business changes=0"
}finally{Pop-Location}
