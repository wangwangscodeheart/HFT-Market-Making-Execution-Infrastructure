param()
$ErrorActionPreference = 'Stop'
$auditRoot = 'D:\HFT Market Making & Execution Infrastructure'
$auditOutput = Join-Path $auditRoot 'project03/evidence-local/2026-11-30-resume-audit/freeze-source-delta.json'
if (Test-Path -LiteralPath $auditOutput) { throw "Refusing to overwrite $auditOutput" }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$auditArchivePath = Join-Path $auditRoot 'PROJECT03_FREEZE_2026-11-11.zip'
$auditScope = '^(project03/(CMakeLists\.txt|(?:include|src|tests|examples|diagnostics|scripts)/.*|docs/architecture/V1\.1-approved\.md)|handover_review/PROJECT03_CODEX_HANDOVER/adr/ADR\d{3}\.md)$'
$auditCurrent = @{}
Get-ChildItem -LiteralPath (Join-Path $auditRoot 'project03') -File -Recurse |
    Where-Object { $_.FullName -notmatch '\\evidence-local\\' } |
    ForEach-Object {
        $auditRelative = $_.FullName.Substring($auditRoot.Length + 1).Replace('\', '/')
        if ($auditRelative -match $auditScope) { $auditCurrent[$auditRelative] = $_.FullName }
    }
Get-ChildItem -LiteralPath (Join-Path $auditRoot 'handover_review/PROJECT03_CODEX_HANDOVER/adr') -File |
    ForEach-Object {
        $auditRelative = $_.FullName.Substring($auditRoot.Length + 1).Replace('\', '/')
        if ($auditRelative -match $auditScope) { $auditCurrent[$auditRelative] = $_.FullName }
    }
$auditArchive = [System.IO.Compression.ZipFile]::OpenRead($auditArchivePath)
try {
    $auditArchived = @{}
    foreach ($auditEntry in $auditArchive.Entries) {
        if (-not $auditEntry.FullName.EndsWith('/') -and $auditEntry.FullName -match $auditScope) {
            if ($auditArchived.ContainsKey($auditEntry.FullName)) { throw "Duplicate archive entry $($auditEntry.FullName)" }
            $auditArchived[$auditEntry.FullName] = $auditEntry
        }
    }
    $auditPaths = @(@($auditArchived.Keys) + @($auditCurrent.Keys) | Sort-Object -Unique)
    $auditRows = foreach ($auditPath in $auditPaths) {
        $auditFrozenHash = $null
        $auditCurrentHash = $null
        $auditLength = $null
        if ($auditArchived.ContainsKey($auditPath)) {
            $auditStream = $auditArchived[$auditPath].Open()
            $auditAlgorithm = [System.Security.Cryptography.SHA256]::Create()
            try { $auditFrozenHash = [BitConverter]::ToString($auditAlgorithm.ComputeHash($auditStream)).Replace('-', '').ToLowerInvariant() }
            finally { $auditStream.Dispose(); $auditAlgorithm.Dispose() }
            $auditLength = $auditArchived[$auditPath].Length
        }
        if ($auditCurrent.ContainsKey($auditPath)) {
            $auditCurrentHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $auditCurrent[$auditPath]).Hash.ToLowerInvariant()
        }
        $auditStatus = if ($null -eq $auditFrozenHash) { 'current-only' } elseif ($null -eq $auditCurrentHash) { 'archive-only' } elseif ($auditFrozenHash -ceq $auditCurrentHash) { 'identical-bytes' } else { 'changed-bytes' }
        [ordered]@{path=$auditPath; status=$auditStatus; archive_length=$auditLength; archive_sha256=$auditFrozenHash; current_sha256=$auditCurrentHash}
    }
    $auditResult = [ordered]@{
        schema='p03.freeze-source-delta.v1'
        performed_utc=[DateTime]::UtcNow.ToString('o')
        workspace=$auditRoot
        head=(& git -C $auditRoot rev-parse HEAD).Trim()
        archive='PROJECT03_FREEZE_2026-11-11.zip'
        archive_length=(Get-Item -LiteralPath $auditArchivePath).Length
        archive_sha256_prior_verified='6faed74c9f68ec8869dbb7c8c04ecef8d468d82c40118d604c8b5f55152f3e4a'
        archive_sha256_verification_evidence='project03/evidence-local/2026-11-25-resume-audit/freeze-zip-checksum.txt'
        archive_sha256_recomputed_this_run=$false
        method='SHA-256 of selected ZIP entry streams compared with current files; ZIP is read-only, not extracted'
        scope_regex=$auditScope
        archive_total_entries=$auditArchive.Entries.Count
        archive_scoped_files=$auditArchived.Count
        current_scoped_files=$auditCurrent.Count
        identical_count=@($auditRows | Where-Object { $_.status -eq 'identical-bytes' }).Count
        changed_count=@($auditRows | Where-Object { $_.status -eq 'changed-bytes' }).Count
        current_only_count=@($auditRows | Where-Object { $_.status -eq 'current-only' }).Count
        archive_only_count=@($auditRows | Where-Object { $_.status -eq 'archive-only' }).Count
        bridge_drafts=@($auditRows | Where-Object { $_.path -match 'local_view_bridge\.(hpp|cpp)$' })
        files=@($auditRows)
    }
    $auditResult | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 -LiteralPath $auditOutput
    [pscustomobject]$auditResult | Select-Object schema,performed_utc,head,archive_total_entries,archive_scoped_files,current_scoped_files,identical_count,changed_count,current_only_count,archive_only_count | ConvertTo-Json
    $auditResult.bridge_drafts | ConvertTo-Json
    if ($auditResult.changed_count -ne 0 -or $auditResult.current_only_count -ne 0 -or $auditResult.archive_only_count -ne 0) { exit 1 }
}
finally { $auditArchive.Dispose() }
