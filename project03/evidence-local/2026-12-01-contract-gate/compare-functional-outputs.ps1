$ErrorActionPreference='Stop'
$contractRoot='D:\HFT Market Making & Execution Infrastructure'
$contractOutput=Join-Path $contractRoot 'project03/evidence-local/2026-12-01-contract-gate/functional-output-comparison.json'
if(Test-Path -LiteralPath $contractOutput){throw 'Refusing to overwrite functional comparison'}
$contractDefinition=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractRoot 'freeze-2026-11-11/TEST_RESULTS.json') | ConvertFrom-Json
$contractPrimary=@($contractDefinition.functional_outputs | ForEach-Object path)
$contractNames=@($contractPrimary)+@('demo.log','normal-demo.log')
$contractRuns=@('2026-12-01-contract-debug-01','2026-12-01-contract-release-01','2026-11-30-resume-release-01')
$contractRecords=@();$contractReference=@{}
foreach($contractRun in $contractRuns){
    $contractDirectory=Join-Path $contractRoot ('project03/evidence-local/'+$contractRun)
    $contractStatus=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractDirectory 'run-status.json') | ConvertFrom-Json
    if($contractStatus.state -ne 'completed' -or $contractStatus.exit_code -ne 0){throw "Incomplete run: $contractRun"}
    foreach($contractName in $contractNames){
        $contractActual=(Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $contractDirectory $contractName)).Hash.ToLowerInvariant()
        $contractExpected=@($contractStatus.artifacts | Where-Object path -eq $contractName)
        if($contractExpected.Count -ne 1 -or $contractExpected[0].sha256 -ne $contractActual){throw "Recorded hash mismatch: $contractRun/$contractName"}
        if(-not $contractReference.ContainsKey($contractName)){$contractReference[$contractName]=$contractActual}
        if($contractReference[$contractName] -ne $contractActual){throw "Functional output changed: $contractRun/$contractName"}
        $contractRecords+=[pscustomobject]@{run=$contractRun;path=$contractName;sha256=$contractActual}
    }
}
$contractResult=[ordered]@{schema='p03.contract-gate.functional-comparison.v1';performed_utc=[DateTime]::UtcNow.ToString('o');primary_outputs=$contractPrimary.Count;additional_demo_logs=2;runs=$contractRuns;hashes_verified=$contractRecords.Count;all_equal=$true;selection='Frozen TEST_RESULTS.json functional_outputs plus demo.log/normal-demo.log; excludes test counts, binaries and diagnostic timings';boundary='Nov30 is historical comparison only, never used as current-source test evidence';records=$contractRecords}
[IO.File]::WriteAllText($contractOutput,($contractResult | ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))
Write-Output "PASS: $($contractPrimary.Count) primary outputs + 2 demo logs, $($contractRuns.Count) runs, $($contractRecords.Count) recorded hashes identical."
