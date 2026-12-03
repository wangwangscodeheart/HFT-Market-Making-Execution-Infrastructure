$ErrorActionPreference='Stop'
$rejectRoot='D:\HFT Market Making & Execution Infrastructure'
$rejectData=Join-Path $rejectRoot 'project03/evidence-local/2026-12-02-path-baseline-02'
$rejectOutput=Join-Path $PSScriptRoot 'capture-rejection-status.json'
if(Test-Path -LiteralPath $rejectOutput){throw 'Refusing to overwrite rejection evidence'}
$rejectBefore=@{}
foreach($file in Get-ChildItem -LiteralPath $rejectData -File){$rejectBefore[$file.Name]=(Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash}
$rejectCases=@(
    @{label='existing-directory';build='2026-12-02-path-release-02';output='2026-12-02-path-baseline-02';message='Output directory exists'},
    @{label='debug-not-performance';build='2026-12-02-path-debug-02';output='2026-12-02-rejected-debug-capture';message='Completed Release build required'}
)
$rejectRecords=@()
foreach($case in $rejectCases){
    $info=New-Object Diagnostics.ProcessStartInfo
    $info.FileName=(Join-Path $env:SystemRoot 'System32/WindowsPowerShell/v1.0/powershell.exe')
    $args=@('-NoProfile','-ExecutionPolicy','Bypass','-File','project03/scripts/capture-core-path-baseline.ps1','-BuildRun',$case.build,'-OutputName',$case.output,'-NodeExecutable','D:\Microsoft VS Code\Code.exe','-ElectronNode')
    $info.Arguments=($args | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.WorkingDirectory=$rejectRoot;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    $process=[Diagnostics.Process]::Start($info)
    $stdout=$process.StandardOutput.ReadToEnd();$stderr=$process.StandardError.ReadToEnd();$process.WaitForExit()
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot ($case.label+'.stdout')),$stdout,[Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot ($case.label+'.stderr')),$stderr,[Text.UTF8Encoding]::new($false))
    if($process.ExitCode -eq 0 -or -not $stderr.Contains($case.message)){throw 'Expected capture rejection was not observed'}
    $rejectRecords+=[pscustomobject]@{label=$case.label;exit_code=$process.ExitCode;expected_message=$case.message;message_matched=$true}
    $process.Dispose()
}
foreach($file in Get-ChildItem -LiteralPath $rejectData -File){if(-not $rejectBefore.ContainsKey($file.Name) -or $rejectBefore[$file.Name] -ne (Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash){throw 'Successful capture changed during rejection control'}}
if((Get-ChildItem -LiteralPath $rejectData -File).Count -ne $rejectBefore.Count){throw 'Capture file set changed'}
if(Test-Path -LiteralPath (Join-Path $rejectRoot 'project03/evidence-local/2026-12-02-rejected-debug-capture')){throw 'Rejected Debug run created a capture directory'}
[IO.File]::WriteAllText($rejectOutput,([ordered]@{schema='p03.capture-rejection-controls.v1';passed=$true;successful_capture_files_unchanged=$rejectBefore.Count;rejected_debug_directory_absent=$true;records=$rejectRecords} | ConvertTo-Json -Depth 5),[Text.UTF8Encoding]::new($false))
Write-Output 'PASS: existing output rejected without changing bytes; non-Release rejected before directory creation'
