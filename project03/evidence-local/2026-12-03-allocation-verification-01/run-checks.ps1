$ErrorActionPreference='Stop'
$allocationRepo='D:\HFT Market Making & Execution Infrastructure'
$allocationResults=New-Object System.Collections.Generic.List[object]
$allocationState=[ordered]@{schema='p03.allocation-verification.v1';state='started';started_utc=[DateTime]::UtcNow.ToString('o');finished_utc=$null;records=@()}
$allocationStatus=Join-Path $PSScriptRoot 'status.json'
if(Test-Path -LiteralPath $allocationStatus){throw 'Preserve previous verification'}
function Check-Child([string]$label,[string]$file,[string[]]$arguments,[int]$expected=0,[switch]$nodeRuntime){
    $out=Join-Path $PSScriptRoot ($label+'.stdout');$err=Join-Path $PSScriptRoot ($label+'.stderr')
    if((Test-Path -LiteralPath $out) -or (Test-Path -LiteralPath $err)){throw 'Output exists'}
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=$file;$info.Arguments=($arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$allocationRepo;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    if($nodeRuntime){$info.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'}
    $started=[DateTime]::UtcNow.ToString('o');$child=[Diagnostics.Process]::Start($info)
    $stream=[IO.File]::Open($out,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try{$child.StandardOutput.BaseStream.CopyTo($stream)}finally{$stream.Dispose()}
    $errors=$child.StandardError.ReadToEnd();$child.WaitForExit()
    [IO.File]::WriteAllText($err,$errors,[Text.UTF8Encoding]::new($false))
    $record=[pscustomobject]@{label=$label;executable=$file;arguments=$arguments;expected_exit=$expected;actual_exit=$child.ExitCode;started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o')}
    $allocationResults.Add($record);$child.Dispose()
    if($record.actual_exit -ne $expected){throw "Unexpected exit: $label"}
}
try{
    $node='D:\Microsoft VS Code\Code.exe'
    $debug='2026-12-03-allocation-debug-01';$release='2026-12-03-allocation-release-01'
    $checker=Join-Path $allocationRepo 'project03/scripts/check-core-allocation-probe.cjs'
    foreach($configuration in @('debug','release')){
        $run=if($configuration -eq 'debug'){$debug}else{$release}
        $exe=Join-Path $allocationRepo "project03/evidence-local/$run/build/p03_core_allocation_probe.exe"
        Check-Child ($configuration+'-selftest') $exe @('--self-test')
        Check-Child ($configuration+'-selftest-validation') $node @($checker,'--self-test-input',(Join-Path $PSScriptRoot ($configuration+'-selftest.stdout'))) -nodeRuntime
        Check-Child ($configuration+'-contract') $node @('project03/scripts/m1a-contract-gate.cjs',$run) -nodeRuntime
        Check-Child ($configuration+'-evidence') $node @('project03/scripts/check-evidence.cjs',$run) -nodeRuntime
    }
    Check-Child 'debug-smoke' (Join-Path $allocationRepo "project03/evidence-local/$debug/build/p03_core_allocation_probe.exe") @('--warmup','1','--samples','2')
    Check-Child 'debug-smoke-validation' $node @($checker,(Join-Path $PSScriptRoot 'debug-smoke.stdout')) -nodeRuntime
    Check-Child 'legacy-path-smoke' (Join-Path $allocationRepo "project03/evidence-local/$release/build/p03_core_path_benchmark.exe") @('--warmup','1','--samples','2')
    Check-Child 'legacy-path-validation' $node @('project03/scripts/check-core-path-benchmark.cjs',(Join-Path $PSScriptRoot 'legacy-path-smoke.stdout')) -nodeRuntime
    $negative=@(@('--unknown','1'),@('--samples'),@('--samples','2','--samples','3'),@('--samples','0'),@('--warmup','-1'),@('--samples','1.5'),@('--samples','999999999999999999999999999'),@('--samples','1001'),@('--warmup','1001'),@('--samples','2x'),@('--self-test','--samples','2'),@('--warmup','+1'))
    for($i=0;$i -lt $negative.Count;$i++){
        Check-Child ('negative-'+$i) (Join-Path $allocationRepo "project03/evidence-local/$release/build/p03_core_allocation_probe.exe") $negative[$i] 2
    }
    Check-Child 'checker-missing-input' $node @($checker) 2 -nodeRuntime
    Check-Child 'checker-missing-selftest-input' $node @($checker,'--self-test-input') 2 -nodeRuntime
    $allocationState.state='completed'
    Write-Output 'PASS: Debug/Release selftests and gates, allocation/path smoke, and actual CLI negatives'
}catch{$allocationState.state='failed';$allocationState['failure']=$_.Exception.Message;throw}
finally{
    $allocationState.finished_utc=[DateTime]::UtcNow.ToString('o');$allocationState.records=$allocationResults.ToArray()
    [IO.File]::WriteAllText($allocationStatus,($allocationState | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
}
