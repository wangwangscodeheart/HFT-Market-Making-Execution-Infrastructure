$ErrorActionPreference='Stop'
$contractRoot='D:\HFT Market Making & Execution Infrastructure'
$contractEvidence=Join-Path $contractRoot 'project03/evidence-local/2026-12-01-contract-gate'
$contractNode='C:\Program Files\Tuanjie\Tuanjie AI\Tuanjie Cowork\cli\bin\win32-x64\node.exe'
$contractStatusPath=Join-Path $contractEvidence 'validation-exits.json'
if(Test-Path -LiteralPath $contractStatusPath){throw 'Use new output paths; previous evidence must not be overwritten'}
$contractResults=New-Object System.Collections.Generic.List[object]
function Invoke-ContractCheck([string]$label,[string[]]$arguments,[int]$expected=0){
    $outputPath=Join-Path $contractEvidence ($label+'.txt')
    if(Test-Path -LiteralPath $outputPath){throw "Refusing to overwrite $outputPath"}
    $started=[DateTime]::UtcNow.ToString('o')
    $ErrorActionPreference='Continue'
    $contractCaptured=& $contractNode @arguments 2>&1
    $actual=$LASTEXITCODE
    $ErrorActionPreference='Stop'
    $contractCaptured | Out-File -LiteralPath $outputPath -Encoding UTF8
    $contractResults.Add([pscustomobject]@{label=$label;arguments=$arguments;started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o');expected_exit=$expected;actual_exit=$actual;output=(Split-Path -Leaf $outputPath)})
    if($actual -ne $expected){throw "Unexpected exit $actual from $label (expected $expected)"}
}
Push-Location $contractRoot
try{
    foreach($contractRun in @('2026-12-01-contract-debug-01','2026-12-01-contract-release-01')){
        Invoke-ContractCheck "$contractRun-verify" @('project03/scripts/verify-run.cjs',$contractRun)
        Invoke-ContractCheck "$contractRun-evidence-controls" @('project03/scripts/check-evidence.cjs',$contractRun)
        Invoke-ContractCheck "$contractRun-core-diagnostics" @('project03/scripts/check-core-benchmark.cjs',$contractRun)
        Invoke-ContractCheck "$contractRun-funds-diagnostic" @('project03/scripts/check-funds-benchmark.cjs',$contractRun)
        $contractReport=Join-Path $contractEvidence ($contractRun+'-contracts.json')
        Invoke-ContractCheck "$contractRun-contract-map" @('project03/scripts/m1a-contract-gate.cjs',$contractRun,'--output',$contractReport)
        Invoke-ContractCheck "$contractRun-contract-controls" @('project03/scripts/check-m1a-contract-gate.cjs',$contractRun)
        $contractBefore=(Get-FileHash -Algorithm SHA256 -LiteralPath $contractReport).Hash
        Invoke-ContractCheck "$contractRun-refuse-overwrite" @('project03/scripts/m1a-contract-gate.cjs',$contractRun,'--output',$contractReport) 1
        if((Get-FileHash -Algorithm SHA256 -LiteralPath $contractReport).Hash -ne $contractBefore){throw 'Overwrite negative control changed report'}
    }
    Invoke-ContractCheck 'reject-stale-Nov30-run' @('project03/scripts/m1a-contract-gate.cjs','2026-11-30-resume-release-01') 1
    $contractDebug=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractEvidence '2026-12-01-contract-debug-01-contracts.json') | ConvertFrom-Json
    $contractRelease=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $contractEvidence '2026-12-01-contract-release-01-contracts.json') | ConvertFrom-Json
    foreach($contractField in @('source_manifest_sha256','definition_sha256','cases','assertions','linked_unique_tests','linked_test_assertions')){
        if($contractDebug.$contractField -ne $contractRelease.$contractField){throw "Debug/Release $contractField mismatch"}
    }
    if(($contractDebug.contracts | ConvertTo-Json -Depth 10 -Compress) -ne ($contractRelease.contracts | ConvertTo-Json -Depth 10 -Compress)){
        throw 'Debug/Release contract matrices differ'
    }
    Write-Output "PASS: validation commands=$($contractResults.Count), contracts=$($contractDebug.contracts.Count), cases=$($contractDebug.cases), assertions=$($contractDebug.assertions); Debug/Release matrices identical."
}finally{
    [IO.File]::WriteAllText($contractStatusPath,($contractResults.ToArray() | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
    Pop-Location
}
