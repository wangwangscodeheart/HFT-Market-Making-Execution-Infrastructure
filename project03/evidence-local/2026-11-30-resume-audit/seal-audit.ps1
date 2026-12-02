$ErrorActionPreference = 'Stop'
$auditRoot = 'D:\HFT Market Making & Execution Infrastructure'
$auditDirectory = Join-Path $auditRoot 'project03/evidence-local/2026-11-30-resume-audit'
$auditSummaryPath = Join-Path $auditDirectory 'audit-summary.json'
$auditChecksumPath = Join-Path $auditDirectory 'checksums.sha256'
foreach ($auditTarget in @($auditSummaryPath, $auditChecksumPath)) {
    if (Test-Path -LiteralPath $auditTarget) { throw "Refusing to overwrite $auditTarget" }
}
Push-Location $auditRoot
try {
    git diff --quiet HEAD --
    if ($LASTEXITCODE -ne 0) { throw 'Tracked files changed; inspect before sealing audit' }
    $auditDocuments = @(
        'project03/docs/ENGINEERING_RECOVERY_AUDIT_2026-11-30.md',
        'project03/docs/NEXT_IMPLEMENTATION_TASK_2026-11-30.md',
        'project03/docs/PERFORMANCE_BASELINE_PLAN_2026-11-30.md'
    )
    $auditUntracked = @(git ls-files --others --exclude-standard)
    if ($LASTEXITCODE -ne 0) { throw 'git ls-files failed' }
    if (@(Compare-Object ($auditDocuments | Sort-Object) ($auditUntracked | Sort-Object)).Count -ne 0) {
        throw 'Unexpected untracked files; inspect before sealing audit'
    }
    $auditRuns = @('2026-11-30-resume-debug-01', '2026-11-30-resume-release-01') | ForEach-Object {
        $auditRunDirectory = Join-Path $auditRoot "project03/evidence-local/$_"
        $auditRunStatus = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $auditRunDirectory 'run-status.json') | ConvertFrom-Json
        if ($auditRunStatus.state -ne 'completed' -or $auditRunStatus.exit_code -ne 0 -or $auditRunStatus.artifacts.Count -ne 40) {
            throw "Incomplete run: $_"
        }
        foreach ($auditArtifact in $auditRunStatus.artifacts) {
            $auditActualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $auditRunDirectory $auditArtifact.path)).Hash.ToLowerInvariant()
            if ($auditActualHash -ne $auditArtifact.sha256) { throw "Artifact changed: $_ / $($auditArtifact.path)" }
        }
        [pscustomobject]@{
            run = $_; state = $auditRunStatus.state; exit_code = $auditRunStatus.exit_code
            source_manifest_sha256 = $auditRunStatus.source_manifest_sha256
            artifact_hashes_verified_now = $auditRunStatus.artifacts.Count
            ctest_summary = @(Select-String -LiteralPath (Join-Path $auditRunDirectory 'ctest.log') -Pattern '100% tests passed|Total Test time' | ForEach-Object Line)
            aggregate_summary = @(Select-String -LiteralPath (Join-Path $auditRunDirectory 'tests.log') -Pattern '^RESULT ' | ForEach-Object Line)
            started_utc = $auditRunStatus.started_utc; finished_utc = $auditRunStatus.finished_utc
        }
    }
    $auditNode = 'C:\Program Files\Tuanjie\Tuanjie AI\Tuanjie Cowork\cli\bin\win32-x64\node.exe'
    foreach ($auditRun in $auditRuns) {
        $auditFinalVerifyPath = Join-Path $auditDirectory ($auditRun.run + '-final-source-verify.txt')
        if (Test-Path -LiteralPath $auditFinalVerifyPath) { throw "Refusing to overwrite $auditFinalVerifyPath" }
        $auditNodeOutput = & $auditNode 'project03/scripts/verify-run.cjs' $auditRun.run 2>&1
        $auditNodeExit = $LASTEXITCODE
        $auditNodeOutput | Out-File -LiteralPath $auditFinalVerifyPath -Encoding UTF8
        if ($auditNodeExit -ne 0) { throw "Final source validation failed: $($auditRun.run)" }
    }
    $auditAsan = @(Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $auditDirectory 'asan-direct-recheck-status.json') | ConvertFrom-Json)
    foreach ($auditRecheck in $auditAsan) {
        if ($auditRecheck.exit_code -ne 0) { throw 'ASan direct recheck failed' }
    }
    $auditSummary = [ordered]@{
        schema = 'p03.resume-audit.summary.v1'
        sealed_utc = [DateTime]::UtcNow.ToString('o')
        user_date_timezone = '2026-11-30 Asia/Tokyo'
        head = (git rev-parse HEAD)
        authorization = 'Audit and new documents only; no business source changes, acceptance, commit or push'
        tracked_changes = 0
        new_documents = @($auditDocuments | ForEach-Object {
            [pscustomobject]@{path=$_; sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash.ToLowerInvariant()}
        })
        runs = @($auditRuns)
        asan = [ordered]@{
            build = 'RelWithDebInfo; manual /fsanitize=address /Zi; P03_SANITIZE=OFF; ASan only'
            original_ctest_junit = '342 cases, no failure or skip; original long shell exit not retained'
            direct_recheck = $auditAsan
            aggregate_summary = @(Select-String -LiteralPath (Join-Path $auditDirectory 'asan-direct-recheck-p03_tests.txt') -Pattern '^RESULT ' | ForEach-Object Line)
        }
        freeze_comparison = 'freeze-source-delta.json: 123 selected files identical, 0 deltas; not full ZIP rehash'
        whole_zip_hash_execution = '2026-11-25: matches 6faed74c9f68ec8869dbb7c8c04ecef8d468d82c40118d604c8b5f55152f3e4a'
        deterministic_outputs = 'deterministic-output-comparison.json: 14 primary + 2 demos, 6 runs, 96 hashes match'
        handover_inventory = 'handover-inventory-check.json: 194 inventory files + 17 originals match; subset, not original checker'
        interrupted_runs = '2026-11-28 Debug/Release started only; ASan partial; none claimed passed'
        not_executed = @('Linux fresh tests', 'UBSan', 'TSan', 'LSan', 'original Python handover checker', 'complete four-context runtime', 'real durable Writer/crash recovery', 'external CTP/SimNow', 'formal performance suite')
        performance_boundary = 'Builds overlapped; diagnostic timing is regression evidence only'
        checksum_scope = 'Nonrecursive files in this audit directory except checksums.sha256; builds excluded; Debug/Release artifacts independently hash-verified above'
    }
    $auditUtf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($auditSummaryPath, ($auditSummary | ConvertTo-Json -Depth 12), $auditUtf8)
    $auditChecksumLines = @(Get-ChildItem -LiteralPath $auditDirectory -File |
        Where-Object Name -ne 'checksums.sha256' | Sort-Object Name | ForEach-Object {
            $auditFileHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash.ToLowerInvariant()
            "$auditFileHash  $($_.Name)"
        })
    [System.IO.File]::WriteAllText($auditChecksumPath, (($auditChecksumLines -join "`n") + "`n"), $auditUtf8)
    foreach ($auditLine in $auditChecksumLines) {
        $auditMatch = [regex]::Match($auditLine, '^([0-9a-f]{64})  (.+)$')
        if (-not $auditMatch.Success) { throw 'Invalid checksum line' }
        $auditActual = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $auditDirectory $auditMatch.Groups[2].Value)).Hash.ToLowerInvariant()
        if ($auditActual -ne $auditMatch.Groups[1].Value) { throw 'Checksum failed after seal' }
    }
    Write-Output "SEALED files=$($auditChecksumLines.Count) tracked_changes=0 new_docs=3 debug_artifacts=40 release_artifacts=40"
} finally { Pop-Location }
