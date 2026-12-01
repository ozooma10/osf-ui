<# Archive helpers shared by package.ps1 and package-world-screens.ps1 (dot-source). #>

function Get-FileManifest([string]$Root) {
    @(Get-ChildItem -LiteralPath $Root -Recurse -File | Sort-Object FullName | ForEach-Object {
        [ordered]@{ path = [IO.Path]::GetRelativePath($Root, $_.FullName).Replace('\', '/'); sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
    })
}

# Zip <Data> and prove the archive holds exactly the hashed staging files under Data/.
function New-VerifiedArchive([string]$Data, [string]$Archive, $Files) {
    Compress-Archive -LiteralPath $Data -DestinationPath $Archive -CompressionLevel Optimal -Force
    $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        $entries = @{}
        foreach ($entry in $zip.Entries) {
            if (-not $entry.Name) { continue }
            $name = $entry.FullName.Replace('\', '/')
            if ($entries.ContainsKey($name)) { throw "Duplicate ZIP entry: $name" }
            $entries[$name] = $entry
        }
        if ($entries.Count -ne $Files.Count) { throw 'Archive contents differ from the verified staging tree' }
        foreach ($file in $Files) {
            $name = 'Data/' + $file.path
            if (-not $entries.ContainsKey($name)) { throw "Missing ZIP entry: $name" }
            $stream = $entries[$name].Open()
            try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
            finally { $stream.Dispose() }
            if ($hash -ne $file.sha256) { throw "ZIP content hash mismatch: $name" }
        }
    } finally { $zip.Dispose() }
}

# Write <archive>.sha256 and <archive>.manifest.json ($Fields, then sourceDirty, archiveSha256, files); returns the hash.
function Write-ArchiveRecords([string]$Archive, [string]$RepoRoot, [Collections.Specialized.OrderedDictionary]$Fields, $Files) {
    $hash = (Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash
    "$hash  $([IO.Path]::GetFileName($Archive))" | Set-Content -LiteralPath ($Archive + '.sha256') -Encoding utf8NoBOM
    $sourceChanges = @(& git -C $RepoRoot status --porcelain --untracked-files=normal --ignore-submodules=none)
    if ($LASTEXITCODE) { throw 'Cannot determine package source status' }
    $record = [ordered]@{}
    foreach ($key in $Fields.Keys) { $record[$key] = $Fields[$key] }
    $record.sourceDirty = $sourceChanges.Count -gt 0
    $record.archiveSha256 = $hash
    $record.files = $Files
    $record | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath ($Archive + '.manifest.json') -Encoding utf8NoBOM
    $hash
}
