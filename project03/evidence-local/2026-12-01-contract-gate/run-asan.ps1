$ErrorActionPreference='Stop'
$contractRoot='D:\HFT Market Making & Execution Infrastructure'
$contractDirectory=Join-Path $contractRoot 'project03/evidence-local/2026-12-01-contract-gate'
$contractAsanBuild=Join-Path $contractDirectory 'asan-build'
$contractAsanLog=Join-Path $contractDirectory 'asan-build-and-test.txt'
$contractAsanStatus=Join-Path $contractDirectory 'asan-status.json'
foreach($contractPath in @($contractAsanBuild,$contractAsanLog,$contractAsanStatus)){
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
$contractStart=[DateTime]::UtcNow.ToString('o')
$contractBefore=Contract-Sources | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText((Join-Path $contractDirectory 'asan-source-manifest.json'),$contractBefore,[Text.UTF8Encoding]::new($false))
$contractRelative='project03/evidence-local/2026-12-01-contract-gate/asan-build'
$contractCommand='call "D:\新言的vs2022\Common7\Tools\VsDevCmd.bat" -no_logo -arch=x64 -host_arch=x64 && chcp 65001 && '+
    'cmake -S project03 -B "'+$contractRelative+'" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON -DP03_SANITIZE=OFF "-DCMAKE_CXX_FLAGS=/fsanitize=address /Zi" -DCMAKE_EXE_LINKER_FLAGS=/INCREMENTAL:NO && '+
    'cmake --build "'+$contractRelative+'" --parallel 2 && '+
    'ctest --test-dir "'+$contractRelative+'" --output-on-failure --output-junit "'+($contractDirectory.Replace('\','/')+'/asan-junit.xml')+'" && '+
    '"'+$contractRelative+'/p03_tests.exe" && "'+$contractRelative+'/p03_m1a_demo.exe" && "'+$contractRelative+'/p03_localsim_demo.exe"'
Push-Location $contractRoot
try{
    & cmd.exe /d /c $contractCommand 2>&1 | Tee-Object -FilePath $contractAsanLog
    $contractExit=$LASTEXITCODE
    $contractUnchanged=$contractBefore -eq (Contract-Sources | ConvertTo-Json -Depth 5)
    if(-not $contractUnchanged){$contractExit=1}
    $contractStatus=[ordered]@{schema='p03.manual-asan-run.v1';started_utc=$contractStart;finished_utc=[DateTime]::UtcNow.ToString('o');exit_code=$contractExit;command=$contractCommand;source_unchanged=$contractUnchanged;configuration='RelWithDebInfo';sanitizers=@('MSVC AddressSanitizer');not_claimed=@('UBSan','TSan','LSan','formal performance')}
    [IO.File]::WriteAllText($contractAsanStatus,($contractStatus | ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))
    if($contractExit -ne 0){throw "ASan verification failed: $contractExit"}
}finally{Pop-Location}
