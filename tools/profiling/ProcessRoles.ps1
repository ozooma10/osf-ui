function Get-OSFUIProcessRoles([int] $GamePid, [array] $Processes)
{
    $roles = @{ $GamePid = 'Game' }
    $childRoles = @{}
    foreach ($process in $Processes) {
        if ($process.Name -notin 'osfui_webview2_host.exe', 'osfui_cef_host.exe' -or
            $process.CommandLine -notmatch "(?:^|\s)--game-pid=$GamePid(?:\s|$)" -or
            $process.CommandLine -match '(?:^|\s)--type=') { continue }
        $id = [int]$process.ProcessId
        $roles[$id] = 'OSFUIHost'
        $childRoles[$id] = if ($process.Name -eq 'osfui_cef_host.exe') { 'CEF' } else { 'WebView2' }
    }
    do {
        $added = $false
        foreach ($process in $Processes) {
            $id = [int]$process.ProcessId
            $role = $childRoles[[int]$process.ParentProcessId]
            if ($roles.ContainsKey($id) -or !$role) { continue }
            if (($role -eq 'WebView2' -and $process.Name -eq 'msedgewebview2.exe') -or
                ($role -eq 'CEF' -and $process.Name -eq 'osfui_cef_host.exe')) {
                $roles[$id] = $role
                $childRoles[$id] = $role
                $added = $true
            }
        }
    } while ($added)
    return $roles
}
