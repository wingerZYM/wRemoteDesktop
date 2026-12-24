# Synthetic files only. No elevation, real task registration or guest access.
param([string]$Python)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\assisted_pair_prepare.ps1"

function Assert-Rejected([scriptblock]$case) {
    try {& $case} catch {return}
    throw 'Unexpected success'
}

function Test-LocalTransfer([string]$root, [string]$python) {
    $python = (Get-Item -LiteralPath $python).FullName
    $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $pin = 'b'*64
    $payload = & $NewPairRecipient $pin
    Assert-Rejected {& $NewPairRecipient $pin}
    $fake = @'
from pathlib import Path
import sys
import time

sys.path.insert(0, sys.argv[-1])
from assisted_pair_ready import transfer_once

deadline = time.monotonic() + 18
def guard():
    if time.monotonic() > deadline:
        raise RuntimeError("timeout")

role, pin = sys.argv[2], sys.argv[4]
synthetic = "0"*11 + "1"
value = transfer_once(Path(__file__).parent / "inbox", role, pin, guard,
                      synthetic if role == "host" else None)
if value != (None if role == "host" else synthetic):
    raise RuntimeError("unexpected synthetic transfer")
'@
    foreach ($role in 'host','viewer') {
        $folder = Join-Path $root $role
        [void](New-Item -ItemType Directory -Path "$folder\inbox")
        [IO.File]::WriteAllText("$folder\inbox\both-bound",$pin)
        $entry = "$folder\assisted_pair_ready.py"
        [IO.File]::WriteAllText($entry,$fake)
        $options = '-B "'+$entry+'" --authorize '+$role+' --plan-sha256 '+$pin+' --transfer local-pipe "'+$PSScriptRoot+'"'
        $proc = Start-Process -FilePath $python -ArgumentList $options -NoNewWindow -PassThru
        try {
            [void]$proc.Handle
            $result = & $TransferPairCode $role $pin $folder $python $sid $payload
            if ($role -eq 'host') {
                if ($result -isnot [string] -or $result.Length -ne 344) {throw 'Wrong envelope'}
                $payload = $result
            } elseif ($null -ne $result) {throw 'Unexpected output'}
            if (!$proc.WaitForExit(4000) -or $proc.ExitCode -ne 0) {throw 'Mock transfer failed'}
        } finally {
            if (!$proc.HasExited) {$proc.Kill(); $proc.WaitForExit()}
            $proc.Dispose()
        }
    }
    if (Get-Variable wrdRecipient -Scope Global -ErrorAction SilentlyContinue) {throw 'Recipient retained'}
}

function Test-TemporaryEntry([string]$root) {
    # Local fakes. Never contact a scheduler, account database or guest.
    $model = @{Task=$null;Starts=0;Group='S-1-5-32-545';Removed=0}
    function Get-LocalUser($Name) {return @{SID=@{Value='offline'};Enabled=$true}}
    function Get-LocalGroup {return @{SID=@{Value=$model.Group}}}
    function Get-LocalGroupMember($Group) {return @{SID=@{Value='offline'}}}
    function Get-CimInstance($ClassName) {return @{Name='VM';PartOfDomain=$false;UserName='VM\demo'}}
    function Get-ScheduledTask($TaskName,$TaskPath) {if ($model.Task) {return $model.Task}}
    function New-ScheduledTaskAction($Execute,$Argument,$WorkingDirectory) {
        return @{Execute=$Execute;Arguments=$Argument;WorkingDirectory=$WorkingDirectory}
    }
    function New-ScheduledTaskPrincipal($UserId,$LogonType,$RunLevel) {
        if ($LogonType -ne 'Interactive' -or $RunLevel -ne 'Limited') {throw 'Wrong account'}
        return @{UserId=$UserId}
    }
    function New-ScheduledTaskSettingsSet($ExecutionTimeLimit,$MultipleInstances) {
        if ($ExecutionTimeLimit.TotalMinutes -ne 15 -or $MultipleInstances -ne 'IgnoreNew') {
            throw 'Wrong task limit'
        }
        return @{}
    }
    function New-ScheduledTask($Action,$Principal,$Settings) {
        if ($args.Count) {throw 'Unexpected task options'}
        return @{Actions=@($Action);Principal=$Principal}
    }
    function Register-ScheduledTask($TaskPath,$TaskName,$InputObject) {
        if ($model.Task -or $args.Count) {throw 'Unexpected registration'}
        $model.Task = [pscustomobject]@{TaskName=$TaskName;Actions=$InputObject.Actions;Principal=$InputObject.Principal}
    }
    function Start-ScheduledTask($TaskPath,$TaskName) {$model.Starts++}
    function Unregister-ScheduledTask($TaskPath,$TaskName,[switch]$Confirm) {
        $model.Removed++
        $model.Task = $null
    }
    $previous = $env:ProgramFiles
    try {
        $env:ProgramFiles = $root
        $tag = 'wRD-A35-' + 'e'*32
        $folder = Join-Path $root $tag
        [void](New-Item -ItemType Directory -Path $folder)
        foreach ($file in 'pilot.py','assisted_pair_ready.py') {
            [IO.File]::WriteAllText("$folder\$file",'# mock')
        }
        $hash = (Get-FileHash -LiteralPath "$folder\pilot.py").Hash
        $inputArgs = @($tag, 'demo', 'Z:\A3', $folder)
        $model.Group = 'wrong'
        Assert-Rejected {& $StartPairEntry @inputArgs $hash $hash}
        $model.Group = 'S-1-5-32-545'
        Assert-Rejected {& $StartPairEntry @inputArgs $hash ('0'*64)}
        & $StartPairEntry @inputArgs $hash $hash
        Assert-Rejected {& $StartPairEntry @inputArgs $hash $hash}
        $model.Task.Actions[0].Execute = 'different'
        Assert-Rejected {& $RemovePairEntry @inputArgs}
        $model.Task.Actions[0].Execute = 'Z:\A3\runtime\python.exe'
        & $RemovePairEntry @inputArgs
        & $RemovePairEntry @inputArgs
        if ($model.Starts -ne 1 -or $model.Removed -ne 1 -or $model.Task) {throw 'Bad task lifecycle'}
    } finally {$env:ProgramFiles = $previous}
}

$dir = Join-Path ([IO.Path]::GetTempPath()) ('pair-check-'+[Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $dir)
try {
    foreach ($sample in 'first','second') {
        $path = Join-Path $dir $sample
        [void](New-Item -Path "$path\suite\n159" -ItemType Directory -Force)
        [IO.File]::WriteAllText("$path\suite\digests.json",'{"n159":"pending","o159":"old"}')
        [IO.File]::WriteAllText("$path\client.bin",$sample)
        $expected = (Get-FileHash -LiteralPath "$path\client.bin").Hash.ToLowerInvariant()
        $stream = [IO.MemoryStream]::new([Text.Encoding]::ASCII.GetBytes($expected+'X'))
        if ((Read-PairClientDigest $stream) -cne $expected -or $stream.ReadByte() -ne 88) {
            throw 'Wrong receipt boundary'
        }
        Assert-Rejected {Read-PairClientDigest $stream}
        Assert-Rejected {Read-PairClientDigest ([IO.MemoryStream]::new([byte[]]::new(64)))}
        Test-PairClientSlot $path $expected
        Assert-Rejected {Test-PairClientSlot $path ('0'*64)}
        Assert-Rejected {& $InstallPairClient $path '..\other' $expected}
        Assert-Rejected {& $InstallPairClient $path 'n159' ('0'*64)}
        & $InstallPairClient $path 'n159' $expected
        $result = [IO.File]::ReadAllText("$path\suite\digests.json") | ConvertFrom-Json
        if ($result.n159 -cne $expected -or $result.o159 -cne 'old' -or
            (Get-FileHash -LiteralPath "$path\suite\n159\wRemoteDesktop.exe").Hash -ne $expected) {
            throw 'Wrong guest copy'
        }
        [IO.File]::WriteAllText("$path\client.bin",$sample)
        Assert-Rejected {& $InstallPairClient $path 'n159' $expected}
    }
    Write-Output 'Two client changes, fixed framing, guest digests and failure checks passed'

    $sums = foreach ($name in 'Local-Run.ps1','Run-Pilot.ps1','assisted_pair_prepare.ps1','pilot.py','assisted_pair_ready.py','tools.iso') {
        [IO.File]::WriteAllText("$dir\$name",'# offline')
        (Get-FileHash -LiteralPath "$dir\$name").Hash.ToLowerInvariant()+'  '+$name
    }
    [IO.File]::WriteAllLines("$dir\SHA256SUMS",[string[]]$sums)
    $manifest = (Get-FileHash -LiteralPath "$dir\SHA256SUMS").Hash.ToLowerInvariant()
    Test-PairInputs $dir $manifest "$dir\tools.iso"
    Assert-Rejected {Test-PairInputs $dir ('0'*64) "$dir\tools.iso"}
    [IO.File]::WriteAllText("$dir\pilot.py",'# changed')
    Assert-Rejected {Test-PairInputs $dir $manifest "$dir\tools.iso"}

    $marks = Join-Path $dir 'marks.jsonl'
    Write-PairMark $marks start
    Assert-Rejected {Write-PairMark $marks start}
    Write-PairMark $marks aborted
    $rows = @(Get-Content -LiteralPath $marks | ForEach-Object {$_ | ConvertFrom-Json})
    if ($rows.Count -ne 2 -or $rows[1].tick_ms -lt $rows[0].tick_ms) {throw 'Bad timer'}

    $now = [DateTimeOffset]::UtcNow
    $plan = @{task='windows-direct-159';batch='a'*32;client='c'*64;
        start=$now.AddSeconds(-2).ToString('o');end=$now.AddSeconds(60).ToString('o')} | ConvertTo-Json -Compress
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $pin = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($plan))).Replace('-','').ToLowerInvariant()
    } finally {$sha.Dispose()}
    $states = @{}
    foreach ($role in 'host','viewer') {
        $states[$role] = @{Role=$role;State='prepared';Reply='none';Digest='none';Client='c'*64;Checked=$pin
                           Expires=$now.AddSeconds(60).ToString('o');Plan=$pin;Batch='a'*32;BoundRole=$role}
    }
    foreach ($role in 'host','viewer') {
        $receipt = Get-PairReceipt $plan $pin ('b'*64) $role $states | ConvertFrom-Json
        if ($receipt.plan -cne $pin -or $receipt.role -cne $role -or $receipt.transfer -cne 'local-pipe' -or
            ($receipt.prepared -join ',') -cne 'host,viewer') {
            throw 'Invalid receipt'
        }
    }
    Assert-Rejected {Get-PairReceipt $plan ('f'*64) ('b'*64) host $states}
    foreach ($field in 'Checked','Client','State','Role','Digest','Reply') {
        $saved = $states.viewer[$field]
        $states.viewer[$field] = 'mismatch'
        Assert-Rejected {Get-PairReceipt $plan $pin ('b'*64) host $states}
        $states.viewer[$field] = $saved
    }
    $states.host.State = 'bound'
    if (Test-PairBound $states ('a'*32) $pin) {throw 'Early release'}
    $states.viewer.State = 'bound'
    if (!(Test-PairBound $states ('a'*32) $pin)) {throw 'Missing release'}
    foreach ($field in 'Batch','Plan','BoundRole','State') {
        $saved = $states.viewer[$field]
        $states.viewer[$field] = 'stopped'
        Assert-Rejected {Test-PairBound $states ('a'*32) $pin}
        $states.viewer[$field] = $saved
    }
    $states.Remove('host')
    Assert-Rejected {Get-PairReceipt $plan $pin ('b'*64) viewer $states}
    Write-Output 'Preflight, clock, both receipts, binding and 15 negative checks passed'
    Test-TemporaryEntry $dir
    Write-Output 'Mock launcher started and removed once. Four invalid cases rejected.'
    if ($Python) {
        Test-LocalTransfer $dir $Python
        Write-Output 'Synthetic local transfer, both process checks and recipient disposal passed.'
    }
} finally {
    Remove-Item -LiteralPath $dir -Recurse
}
