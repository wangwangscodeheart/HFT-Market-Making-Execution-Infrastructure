param()
$ErrorActionPreference = 'Stop'
$auditRoot = 'D:\HFT Market Making & Execution Infrastructure'
$auditOutput = Join-Path $auditRoot 'project03/evidence-local/2026-11-30-resume-audit/deterministic-output-comparison.json'
if (Test-Path -LiteralPath $auditOutput) { throw "Refusing to overwrite $auditOutput" }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$auditDefinition = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $auditRoot 'freeze-2026-11-11/TEST_RESULTS.json') | ConvertFrom-Json
$auditPrimaryNames = @($auditDefinition.functional_outputs | ForEach-Object path)
$auditExtraNames = @('demo.log', 'normal-demo.log')
$auditNames = @($auditPrimaryNames + $auditExtraNames)
$auditRuns = @(
    [pscustomobject]@{name='2026-11-30-resume-debug-01'; source='current'},
    [pscustomobject]@{name='2026-11-30-resume-release-01'; source='current'},
    [pscustomobject]@{name='2026-11-11-freeze-debug'; source='archive'},
    [pscustomobject]@{name='2026-11-11-freeze-release'; source='archive'},
    [pscustomobject]@{name='2026-11-10-heartbeat-gate-debug'; source='archive'},
    [pscustomobject]@{name='2026-11-10-heartbeat-gate-release'; source='archive'}
)
$auditArchive = [System.IO.Compression.ZipFile]::OpenRead((Join-Path $auditRoot 'PROJECT03_FREEZE_2026-11-11.zip'))
try {
    $auditEntries = @{}
    foreach ($auditEntry in $auditArchive.Entries) { $auditEntries[$auditEntry.FullName] = $auditEntry }
    $auditStatuses = @{}
    foreach ($auditRun in $auditRuns) {
        $auditStatusPath = 'project03/evidence-local/' + $auditRun.name + '/run-status.json'
        if ($auditRun.source -eq 'archive') {
            $auditReader = [System.IO.StreamReader]::new($auditEntries[$auditStatusPath].Open(), [System.Text.Encoding]::UTF8)
            try { $auditStatus = $auditReader.ReadToEnd() | ConvertFrom-Json } finally { $auditReader.Dispose() }
        } else {
            $auditStatus = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $auditRoot $auditStatusPath) | ConvertFrom-Json
        }
        if ($auditStatus.state -ne 'completed' -or $auditStatus.exit_code -ne 0) { throw "Incomplete run $($auditRun.name)" }
        $auditStatuses[$auditRun.name] = $auditStatus
    }
    $auditRows = foreach ($auditName in $auditNames) {
        $auditHashes = foreach ($auditRun in $auditRuns) {
            $auditRelativePath = 'project03/evidence-local/' + $auditRun.name + '/' + $auditName
            if ($auditRun.source -eq 'archive') {
                $auditStream = $auditEntries[$auditRelativePath].Open()
                $auditAlgorithm = [System.Security.Cryptography.SHA256]::Create()
                try { $auditHash = [BitConverter]::ToString($auditAlgorithm.ComputeHash($auditStream)).Replace('-', '').ToLowerInvariant() }
                finally { $auditStream.Dispose(); $auditAlgorithm.Dispose() }
            } else {
                $auditHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $auditRoot $auditRelativePath)).Hash.ToLowerInvariant()
            }
            $auditRecorded = @($auditStatuses[$auditRun.name].artifacts | Where-Object path -eq $auditName)
            if ($auditRecorded.Count -ne 1) { throw "Missing or duplicate manifest artifact $auditRelativePath" }
            [pscustomobject]@{run=$auditRun.name; source=$auditRun.source; path=$auditRelativePath; actual_sha256=$auditHash; recorded_sha256=$auditRecorded[0].sha256; recorded_hash_verified=($auditHash -ceq $auditRecorded[0].sha256)}
        }
        $auditUnique = @($auditHashes.actual_sha256 | Sort-Object -Unique)
        [pscustomobject]@{path=$auditName; scope=$(if ($auditPrimaryNames -contains $auditName) {'frozen-14-functional-outputs'} else {'additional-demo'}); all_six_runs_byte_equal=($auditUnique.Count -eq 1); all_recorded_hashes_verified=(@($auditHashes | Where-Object { -not $_.recorded_hash_verified }).Count -eq 0); hashes=@($auditHashes)}
    }
    $auditResult = [pscustomobject][ordered]@{
        schema='p03.deterministic-output-comparison.v1'
        performed_utc=[DateTime]::UtcNow.ToString('o')
        workspace=$auditRoot
        head=(& git -C $auditRoot rev-parse HEAD).Trim()
        selection_definition='freeze-2026-11-11/TEST_RESULTS.json functional_outputs (14 names); additional demo.log and normal-demo.log are reported separately'
        historical_source='Direct read-only ZIP entry streams, not mutable local historical outputs'
        historical_round67_identification='project03/docs/HEARTBEAT_GATE_ROUND67.md and project03/WORKING_COPY.md'
        excluded='Benchmark timings, executables, configuration/toolchain, test/CTest timing logs'
        primary_output_count=$auditPrimaryNames.Count
        additional_demo_count=$auditExtraNames.Count
        total_hashes_checked=($auditRows.Count * $auditRuns.Count)
        byte_equal_primary_count=@($auditRows | Where-Object { $_.scope -eq 'frozen-14-functional-outputs' -and $_.all_six_runs_byte_equal }).Count
        byte_equal_additional_count=@($auditRows | Where-Object { $_.scope -eq 'additional-demo' -and $_.all_six_runs_byte_equal }).Count
        recorded_hash_failure_count=@($auditRows | Where-Object { -not $_.all_recorded_hashes_verified }).Count
        runs=@($auditRuns | ForEach-Object { $auditStatus=$auditStatuses[$_.name]; [pscustomobject]@{name=$_.name; source=$_.source; state=$auditStatus.state; exit_code=$auditStatus.exit_code; configuration=$auditStatus.configuration; started_utc=$auditStatus.started_utc; finished_utc=$auditStatus.finished_utc; source_manifest_sha256=$auditStatus.source_manifest_sha256} })
        outputs=@($auditRows)
    }
    $auditResult | ConvertTo-Json -Depth 12 | Set-Content -Encoding UTF8 -LiteralPath $auditOutput
    $auditResult | Select-Object schema,performed_utc,primary_output_count,additional_demo_count,total_hashes_checked,byte_equal_primary_count,byte_equal_additional_count,recorded_hash_failure_count | ConvertTo-Json
    if (@($auditRows | Where-Object { -not $_.all_six_runs_byte_equal -or -not $_.all_recorded_hashes_verified }).Count -gt 0) { exit 1 }
}
finally { $auditArchive.Dispose() }
