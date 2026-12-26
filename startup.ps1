param([Parameter(Mandatory)][ValidateSet('install','status','uninstall')][string]$Operation)
$ErrorActionPreference = 'Stop'
$service = New-Object -ComObject Schedule.Service
$service.Connect()
$folder = $service.GetFolder('\')
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$name = "ORC Buddy - $sid"
$marker = 'ORC Buddy wireless bridge v1'
$task = $folder.GetTasks(1) | Where-Object Name -eq $name
if ($task) {
    $owner = $task.Definition.Principal.UserId
    if ($owner -ne $sid) {
        $owner = ([Security.Principal.NTAccount]$owner).Translate([Security.Principal.SecurityIdentifier]).Value
    }
    if ($owner -ne $sid -or $task.Definition.RegistrationInfo.Description -ne $marker) {
        throw 'A different task already owns this name.'
    }
}

if ($Operation -eq 'status') {
    if (!$task) { Write-Output 'Buddy startup is not installed.'; return }
    $running = $task.State -eq 4
    Write-Output "Startup enabled = $($task.Enabled). Running = $running."
    if (!$running) {
        Write-Output "Last exit code = $($task.LastTaskResult)."
        return
    }
    $path = Join-Path $HOME '.orc\buddy-status.json'
    if (Test-Path -LiteralPath $path) {
        $state = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
        $age = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() - [Math]::Floor($state.time)
        # IgnoreNew still advances LastRunTime on each one-minute recovery tick.
        # Only accept a report from a live worker in the current launcher lifetime.
        $instance = $task.GetInstances(0) | Select-Object -First 1
        $current = $false
        if ($instance.EnginePID -gt 0 -and $state.pid -gt 0) {
            $launcher = Get-Process -Id $instance.EnginePID -ErrorAction SilentlyContinue
            $worker = Get-Process -Id $state.pid -ErrorAction SilentlyContinue
            if ($launcher -and $worker -and $worker.StartTime -ge $launcher.StartTime) {
                $current = $state.time -ge ([DateTimeOffset]$worker.StartTime).ToUnixTimeSeconds()
            }
        }
        if ($current -and $age -ge 0 -and $age -lt 30 -and $state.event -eq 'ack') {
            Write-Output "Online over $($state.link). Board acknowledged a feed $age seconds ago ($($state.ms) ms)."
            return
        }
        if ($current) { Write-Output "Last event = $($state.event) on $($state.link), $age seconds ago." }
    }
    Write-Output 'Waiting for a fresh board acknowledgment.'
    return
}

if ($Operation -eq 'uninstall') {
    if ($task) {
        $task.Enabled = $false
        if ($task.State -eq 4) { $task.Stop(0) }
        $folder.DeleteTask($name, 0)
    }
    Write-Output 'Buddy startup disabled. Pairing and settings preserved.'
    return
}

$def = $service.NewTask(0)
$def.RegistrationInfo.Description = $marker
$def.Principal.UserId = $sid
$def.Principal.LogonType = 3 # Interactive user, no stored password.
$def.Principal.RunLevel = 0
$trigger = $def.Triggers.Create(9) # At logon.
$trigger.UserId = $sid
# A terminated process can leave a task Ready without a failure retry.
# IgnoreNew below keeps these recovery ticks from starting a second bridge.
$watchdog = $def.Triggers.Create(1)
$watchdog.StartBoundary = (Get-Date).AddMinutes(1).ToString("yyyy-MM-dd'T'HH:mm:ss")
$watchdog.Repetition.Interval = 'PT1M'
$watchdog.Repetition.StopAtDurationEnd = $false
$settings = $def.Settings
$settings.Enabled = $true
$settings.DisallowStartIfOnBatteries = $false
$settings.StopIfGoingOnBatteries = $false
$settings.ExecutionTimeLimit = 'PT0S'
$settings.RestartInterval = 'PT1M'
$settings.RestartCount = 999
$settings.MultipleInstances = 2 # Ignore duplicate starts.
$settings.StartWhenAvailable = $true
$action = $def.Actions.Create(0)
$action.Path = $env:BUDDY_PYTHON
$action.WorkingDirectory = $PSScriptRoot
$worker = Join-Path $PSScriptRoot 'background.py'
$arguments = '-E -s "' + $worker + '" --bun "' + $env:BUDDY_BUN + '"'
if ($env:BUDDY_WIFI) { $arguments += ' --wifi ' + $env:BUDDY_WIFI }
if ($env:BUDDY_PROJECT) { $arguments += ' --project ' + $env:BUDDY_PROJECT }
$action.Arguments = $arguments
$registered = $folder.RegisterTaskDefinition($name, $def, 6, $sid, $null, 3)
if ($task -and $task.State -eq 4) { $registered.Stop(0); Start-Sleep -Seconds 1 }
$null = $registered.Run($null)
Write-Output 'Buddy startup installed for this Windows user. Run buddy status to check the connection.'
