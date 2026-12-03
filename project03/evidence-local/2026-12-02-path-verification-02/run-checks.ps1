$ErrorActionPreference='Stop'
$verificationRoot='D:\HFT Market Making & Execution Infrastructure'
$verificationResults=New-Object System.Collections.Generic.List[object]
$verificationStatus=Join-Path $PSScriptRoot 'status.json'
if(Test-Path -LiteralPath $verificationStatus){throw 'Preserve previous verification'}
function Verify-Child([string]$label,[string]$file,[string[]]$arguments,[int]$expected=0,[switch]$nodeRuntime){
    $out=Join-Path $PSScriptRoot ($label+'.stdout');$err=Join-Path $PSScriptRoot ($label+'.stderr')
    if((Test-Path -LiteralPath $out) -or (Test-Path -LiteralPath $err)){throw 'Output exists'}
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=$file;$info.Arguments=($arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$verificationRoot;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    if($nodeRuntime){$info.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'}
    $started=[DateTime]::UtcNow.ToString('o');$child=[Diagnostics.Process]::Start($info)
    $stream=[IO.File]::Open($out,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try{$child.StandardOutput.BaseStream.CopyTo($stream)}finally{$stream.Dispose()}
    $errors=$child.StandardError.ReadToEnd();$child.WaitForExit()
    [IO.File]::WriteAllText($err,$errors,[Text.UTF8Encoding]::new($false))
    $record=[pscustomobject]@{label=$label;file=$file;arguments=$arguments;expected_exit=$expected;actual_exit=$child.ExitCode;started_utc=$started;finished_utc=[DateTime]::UtcNow.ToString('o')}
    $verificationResults.Add($record);$child.Dispose()
    if($record.actual_exit -ne $expected){throw "Unexpected exit: $label"}
}
try{
    $node='D:\Microsoft VS Code\Code.exe'
    $debug='2026-12-02-path-debug-02';$release='2026-12-02-path-release-02'
    Verify-Child 'debug-smoke' (Join-Path $verificationRoot "project03/evidence-local/$debug/build/p03_core_path_benchmark.exe") @('--warmup','1','--samples','2')
    Verify-Child 'debug-raw-validation' $node @('project03/scripts/check-core-path-benchmark.cjs',(Join-Path $PSScriptRoot 'debug-smoke.stdout')) -nodeRuntime
    foreach($run in @($debug,$release)){
        Verify-Child ($run+'-contract') $node @('project03/scripts/m1a-contract-gate.cjs',$run) -nodeRuntime
        Verify-Child ($run+'-evidence') $node @('project03/scripts/check-evidence.cjs',$run) -nodeRuntime
    }
    $negative=@(@('--unknown','1'),@('--samples'),@('--samples','2','--samples','3'),@('--samples','0'),@('--warmup','-1'),@('--samples','1.5'),@('--samples','999999999999999999999999999'),@('--samples','10001'),@('--warmup','1001'),@('--samples','2x'))
    for($i=0;$i -lt $negative.Count;$i++){
        Verify-Child ('negative-'+$i) (Join-Path $verificationRoot "project03/evidence-local/$release/build/p03_core_path_benchmark.exe") $negative[$i] 2
    }
    Write-Output 'PASS: 02 Debug real-data smoke/50 data controls, current contract/evidence checks, 10 actual CLI controls'
}finally{
    [IO.File]::WriteAllText($verificationStatus,($verificationResults.ToArray() | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
}
