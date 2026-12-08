$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'ProcessRoles.ps1')
function ProcessRow($Id, $Parent, $Name, $CommandLine) {
    [pscustomobject]@{ ProcessId=$Id; ParentProcessId=$Parent; Name=$Name; CommandLine=$CommandLine }
}
$cef = 'osfui_cef_host.exe'
$edge = 'msedgewebview2.exe'
$rows = @(
    ProcessRow 8 6 $cef '--type=renderer'
    ProcessRow 7 5 $edge ''
    ProcessRow 6 4 $cef '--type=utility --game-pid=42'
    ProcessRow 5 3 $edge ''
    ProcessRow 4 1 $cef '--game-pid=42'
    ProcessRow 3 1 'osfui_webview2_host.exe' '--game-pid=42 --log=x'
    ProcessRow 9 1 $cef '--game-pid=420'
    ProcessRow 10 9 $cef '--type=renderer'
    ProcessRow 11 42 $edge ''
    ProcessRow 42 1 'Starfield.exe' ''
)
$roles = Get-OSFUIProcessRoles 42 $rows
if ($roles.Count -ne 7 -or $roles[42] -ne 'Game' -or $roles[3] -ne 'OSFUIHost' -or
    $roles[4] -ne 'OSFUIHost' -or $roles[5] -ne 'WebView2' -or $roles[7] -ne 'WebView2' -or
    $roles[6] -ne 'CEF' -or $roles[8] -ne 'CEF') { throw 'Incorrect browser process attribution' }
