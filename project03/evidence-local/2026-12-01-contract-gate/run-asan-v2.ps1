$ErrorActionPreference='Stop'
$contractRoot='D:\HFT Market Making & Execution Infrastructure'
$contractDirectory=Join-Path $contractRoot 'project03/evidence-local/2026-12-01-contract-gate'
$contractAsanBuild=Join-Path $contractDirectory 'asan-v2-build'
$contractAsanLog=Join-Path $contractDirectory 'asan-v2-build-and-test.txt'
$contractAsanStatus=Join-Path $contractDirectory 'asan-v2-status.json'
$contractManifest=Join-Path $contractDirectory 'asan-v2-source-manifest.json'
foreach($contractPath in @($contractAsanBuild,$contractAsanLog,$contractAsanStatus,$contractManifest)){
    if(Test-Path -LiteralPath $contractPath){throw "Refusing to overwrite $contractPath"}
}
function Contract-Sources {
    $contractFiles=@(Join-Path $contractRoot 'project03/CMakeLists.txt')
    foreach($contractFolder in @('include','src','tests','examples','diagnostics','scripts')){
        $contractFiles+=@(Get-ChildItem -LiteralPath (Join-Path $contractRoot "project03/$contractFolder") -File -Recurse | ForEach-Object FullName)
    }
    @($contractFiles | Sort-Object | ForEach-Object {
        [pscustomobject]@{path=$_.Substring((Join-Path $contractRoot 'project03').Length+1).Replace('\','/');sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash.ToLowerInvariant()}
    })
}
$contractVswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$contractProcessInfo=New-Object Diagnostics.ProcessStartInfo
$contractProcessInfo.FileName=$contractVswhere
$contractProcessInfo.Arguments='-latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json -utf8'
$contractProcessInfo.UseShellExecute=$false
$contractProcessInfo.RedirectStandardOutput=$true
$contractProcessInfo.StandardOutputEncoding=[Text.Encoding]::UTF8
$contractProcess=[Diagnostics.Process]::Start($contractProcessInfo)
$contractVsJson=$contractProcess.StandardOutput.ReadToEnd();$contractProcess.WaitForExit()
if($contractProcess.ExitCode -ne 0){throw 'vswhere failed'}
$contractInstallation=$contractVsJson | ConvertFrom-Json | Select-Object -First 1
$contractVsDev=Join-Path $contractInstallation.installationPath 'Common7/Tools/VsDevCmd.bat'
if(-not(Test-Path -LiteralPath $contractVsDev)){throw 'MSVC developer environment missing'}
$contractStart=[DateTime]::UtcNow.ToString('o')
$contractBefore=Contract-Sources | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText($contractManifest,$contractBefore,[Text.UTF8Encoding]::new($false))
$contractRelative='project03/evidence-local/2026-12-01-contract-gate/asan-v2-build'
$contractCommand='call "'+$contractVsDev+'" -no_logo -arch=x64 -host_arch=x64 && chcp 65001 && '+
    'cmake -S project03 -B "'+$contractRelative+'" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON -DP03_SANITIZE=OFF "-DCMAKE_CXX_FLAGS=/fsanitize=address /Zi" -DCMAKE_EXE_LINKER_FLAGS=/INCREMENTAL:NO && '+
    'cmake --build "'+$contractRelative+'" --parallel 2 && '+
    'ctest --test-dir "'+$contractRelative+'" --output-on-failure --output-junit "'+($contractDirectory.Replace('\','/')+'/asan-v2-junit.xml')+'" && '+
    '"'+$contractRelative+'/p03_tests.exe" && "'+$contractRelative+'/p03_m1a_demo.exe" && "'+$contractRelative+'/p03_localsim_demo.exe"'
Push-Location $contractRoot
try{
    $ErrorActionPreference='Continue'
    & cmd.exe /d /c $contractCommand 2>&1 | Tee-Object -FilePath $contractAsanLog
    $contractExit=$LASTEXITCODE
    $ErrorActionPreference='Stop'
    $contractUnchanged=$contractBefore -eq (Contract-Sources | ConvertTo-Json -Depth 5)
    if(-not $contractUnchanged){$contractExit=1}
    $contractStatus=[ordered]@{schema='p03.manual-asan-run.v1';started_utc=$contractStart;finished_utc=[DateTime]::UtcNow.ToString('o');exit_code=$contractExit;command=$contractCommand;source_unchanged=$contractUnchanged;configuration='RelWithDebInfo';sanitizers=@('MSVC AddressSanitizer');not_claimed=@('UBSan','TSan','LSan','formal performance')}
    [IO.File]::WriteAllText($contractAsanStatus,($contractStatus | ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))
    if($contractExit -ne 0){throw "ASan verification failed: $contractExit"}
}finally{Pop-Location}
