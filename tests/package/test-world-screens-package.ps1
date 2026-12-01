[CmdletBinding()]
param([Parameter(Mandatory)][string]$DataRoot)
$ErrorActionPreference = 'Stop'
# Copied files come from the list the xmake payload module installs from.
$payload = (Get-Content -LiteralPath (Join-Path $PSScriptRoot '../../tools/xmake/payload_files.json') -Raw |
    ConvertFrom-Json -AsHashtable).worldScreens.Keys
$required = @('SFSE/Plugins/OSFUIWorldScreens.dll') + @($payload)
$allowed = $required + 'SFSE/Plugins/OSFUIWorldScreens.pdb'
foreach ($name in $required) {
    $file = Get-Item -LiteralPath (Join-Path $DataRoot $name)
    if (-not $file.Length) { throw "Empty extension payload: $name" }
}
foreach ($file in Get-ChildItem -LiteralPath $DataRoot -File -Recurse) {
    $relative = [IO.Path]::GetRelativePath($DataRoot, $file.FullName).Replace('\','/')
    if ($relative -notin $allowed) { throw "Unexpected file in optional extension: $relative" }
}
Write-Host 'World Screens package: extension present; no core DLL or host runtime.'
