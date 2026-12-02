$ErrorActionPreference = 'Stop'
$workspace = 'D:\HFT Market Making & Execution Infrastructure'
$packageRoot = Join-Path $workspace 'handover_review/PROJECT03_CODEX_HANDOVER'
$outputPath = Join-Path $workspace 'project03/evidence-local/2026-11-30-resume-audit/handover-inventory-check.json'
if (Test-Path -LiteralPath $outputPath) { throw "Refusing to overwrite $outputPath" }
$started = (Get-Date).ToUniversalTime().ToString('o')
$inventory = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $packageRoot 'manifest/FILES.json') | ConvertFrom-Json
$provenance = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $packageRoot 'manifest/ORIGINALS_PROVENANCE.json') | ConvertFrom-Json
$digestCache = @{}
function Check-Record($record, $sizeField) {
    $resolvedPath = [IO.Path]::GetFullPath((Join-Path $packageRoot $record.path))
    if (-not $resolvedPath.StartsWith($packageRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { throw 'Inventory path escapes package' }
    $exists = Test-Path -LiteralPath $resolvedPath -PathType Leaf
    $actualBytes = $null
    $actualHash = $null
    if ($exists) {
        $actualBytes = (Get-Item -LiteralPath $resolvedPath).Length
        if (-not $digestCache.ContainsKey($record.path)) {
            $digestCache[$record.path] = (Get-FileHash -Algorithm SHA256 -LiteralPath $resolvedPath).Hash.ToLowerInvariant()
        }
        $actualHash = $digestCache[$record.path]
    }
    [pscustomobject]@{
        path = $record.path
        exists = $exists
        expected_bytes = $record.$sizeField
        actual_bytes = $actualBytes
        expected_sha256 = $record.sha256
        actual_sha256 = $actualHash
        passed = ($exists -and $actualBytes -eq $record.$sizeField -and $actualHash -ceq $record.sha256)
    }
}
$fileResults = @($inventory.files | ForEach-Object { Check-Record $_ 'bytes' })
$originalResults = @($provenance | ForEach-Object { Check-Record $_ 'size_bytes' })
$excludedResults = @($inventory.excluded_outputs | ForEach-Object {
    $excludedPath = Join-Path $packageRoot $_
    $excludedExists = Test-Path -LiteralPath $excludedPath -PathType Leaf
    [pscustomobject]@{ path = $_; exists = $excludedExists; nonempty = ($excludedExists -and (Get-Item -LiteralPath $excludedPath).Length -gt 0); scope = 'Presence/nonempty only; excluded from self-referential inventory hashes' }
})
$currentPaths = @(Get-ChildItem -LiteralPath $packageRoot -File -Recurse | ForEach-Object {
    $relative = $_.FullName.Substring($packageRoot.Length + 1).Replace('\', '/')
    if ($relative -notmatch '(^|/)(build|__pycache__)(/|$)' -and $relative -notin $inventory.excluded_outputs) { $relative }
})
$expectedPaths = @($inventory.files | ForEach-Object { $_.path })
$unlisted = @($currentPaths | Where-Object { $_ -notin $expectedPaths })
$missing = @($expectedPaths | Where-Object { $_ -notin $currentPaths })
$duplicates = @($expectedPaths | Group-Object | Where-Object Count -gt 1 | Select-Object -ExpandProperty Name)
$fileFailures = @($fileResults | Where-Object { -not $_.passed })
$originalFailures = @($originalResults | Where-Object { -not $_.passed })
$excludedFailures = @($excludedResults | Where-Object { -not $_.exists -or -not $_.nonempty })
$passed = ($fileFailures.Count -eq 0 -and $originalFailures.Count -eq 0 -and $excludedFailures.Count -eq 0 -and $unlisted.Count -eq 0 -and $missing.Count -eq 0 -and $duplicates.Count -eq 0)
$result = [pscustomobject]@{
    schema = 'p03.resume-audit.handover-inventory-subset.v1'
    started_utc = $started
    finished_utc = (Get-Date).ToUniversalTime().ToString('o')
    scope = 'New read-only SHA-256, size and file-set coverage subset; NOT execution of official verify_handover.py; no XML/ZIP/CRC/Markdown-link/semantic checks or business tests; historical manifests untouched'
    package_root = $packageRoot
    inventory_records = $fileResults.Count
    current_inventory_covered_files = $currentPaths.Count
    inventory_failures = $fileFailures.Count
    originals_records = $originalResults.Count
    originals_failures = $originalFailures.Count
    excluded_outputs = $excludedResults
    unlisted_paths = $unlisted
    missing_paths = $missing
    duplicate_manifest_paths = $duplicates
    passed = $passed
    files = $fileResults
    originals = $originalResults
}
$result | ConvertTo-Json -Depth 7 | Set-Content -Encoding UTF8 -LiteralPath $outputPath
[pscustomobject]@{ passed=$passed; inventory=$fileResults.Count; inventory_failures=$fileFailures.Count; originals=$originalResults.Count; originals_failures=$originalFailures.Count; excluded=$excludedResults.Count; excluded_failures=$excludedFailures.Count; unlisted=$unlisted.Count; missing=$missing.Count; duplicates=$duplicates.Count; output=$outputPath } | ConvertTo-Json
if (-not $passed) { exit 1 }
