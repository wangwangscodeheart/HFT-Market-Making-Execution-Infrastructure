$ErrorActionPreference='Stop'
$allocationRepo='D:\HFT Market Making & Execution Infrastructure'
$allocationCapture=Join-Path $allocationRepo 'project03/evidence-local/2026-12-03-allocation-capture-01'
$allocationRecords=New-Object System.Collections.Generic.List[object]
$allocationResult=Join-Path $PSScriptRoot 'capture-rejection-status.json'
if(Test-Path -LiteralPath $allocationResult){throw 'Preserve prior rejection evidence'}
function Inventory([string]$directory){
    @(Get-ChildItem -LiteralPath $directory -File | Sort-Object Name | ForEach-Object {
        [pscustomobject]@{name=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
    })
}
function Reject-Capture([string]$label,[string]$run,[string]$output){
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName='powershell.exe';$info.Arguments='-NoProfile -ExecutionPolicy Bypass -File project03/scripts/capture-core-allocation.ps1 -BuildRun '+$run+' -OutputName '+$output+' -NodeExecutable "D:\Microsoft VS Code\Code.exe" -ElectronNode'
    $info.WorkingDirectory=$allocationRepo;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    $child=[Diagnostics.Process]::Start($info);$stdout=$child.StandardOutput.ReadToEnd();$stderr=$child.StandardError.ReadToEnd();$child.WaitForExit()
    foreach($entry in @(@('stdout',$stdout),@('stderr',$stderr))){
        $path=Join-Path $PSScriptRoot ($label+'.'+$entry[0]);if(Test-Path -LiteralPath $path){throw 'Output exists'}
        [IO.File]::WriteAllText($path,$entry[1],[Text.UTF8Encoding]::new($false))
    }
    $record=[pscustomobject]@{label=$label;arguments=$info.Arguments;expected_exit=1;actual_exit=$child.ExitCode};$allocationRecords.Add($record);$child.Dispose()
    if($record.actual_exit -ne 1){throw 'Collector unexpectedly accepted rejected request'}
}
$before=Inventory $allocationCapture
Reject-Capture 'capture-existing-output' '2026-12-03-allocation-release-01' '2026-12-03-allocation-capture-01'
$after=Inventory $allocationCapture
if(($before | ConvertTo-Json -Compress) -cne ($after | ConvertTo-Json -Compress)){throw 'Existing capture changed'}
$debugOutput=Join-Path $allocationRepo 'project03/evidence-local/2026-12-03-allocation-debug-rejected-01'
if(Test-Path -LiteralPath $debugOutput){throw 'Debug rejected target already exists'}
Reject-Capture 'capture-debug-build' '2026-12-03-allocation-debug-01' '2026-12-03-allocation-debug-rejected-01'
if(Test-Path -LiteralPath $debugOutput){throw 'Debug rejection created a capture directory'}
$result=[ordered]@{schema='p03.allocation-capture-rejections.v1';state='completed';records=$allocationRecords.ToArray();existing_capture_file_count=$before.Count;existing_capture_unchanged=$true;debug_output_not_created=$true}
[IO.File]::WriteAllText($allocationResult,($result | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
Write-Output 'PASS: existing evidence preserved and Debug rejected before capture directory creation'
