# Dot-source only. Host-specific identities and credentials stay in the lab.
# Never start a task on import, on logon, or after a previous attempt.
Set-StrictMode -Version Latest

function Test-PairInputs([string]$Directory, [string]$Expected, [string]$Media) {
    $manifest = Join-Path $Directory 'SHA256SUMS'
    if ($Expected -cnotmatch '^[a-f0-9]{64}$' -or
        (Get-FileHash -LiteralPath $manifest).Hash -ne $Expected) {
        throw 'Wrong preparation manifest'
    }
    $pending = @('Local-Run.ps1','Run-Pilot.ps1','assisted_pair_prepare.ps1',
                 'assisted_pair_ready.py','pilot.py','tools.iso')
    foreach ($line in [IO.File]::ReadAllLines($manifest)) {
        if ($line -cnotmatch '^([0-9a-f]{64})  ([A-Za-z0-9_.-]+)$' -or
            $Matches[2] -cnotin $pending) {throw 'Unexpected preparation file'}
        $name = $Matches[2]
        $hash = $Matches[1]
        $pending = @($pending | Where-Object {$_ -cne $name})
        $file = if ($name -eq 'tools.iso') {$Media} else {Join-Path $Directory $name}
        if ((Get-Item -LiteralPath $file).Attributes -band [IO.FileAttributes]::ReparsePoint -or
            (Get-FileHash -LiteralPath $file).Hash -ne $hash) {throw 'Wrong preparation file'}
        if ($name.EndsWith('.ps1')) {
            $issues = $null
            [void][System.Management.Automation.Language.Parser]::ParseFile($file,[ref]$null,[ref]$issues)
            if ($issues) {throw 'Invalid preparation script'}
        }
    }
    if ($pending.Count) {throw 'Missing preparation file'}
}

function Write-PairMark([string]$Path, [string]$Event, [string]$Plan = '') {
    # QueryPerformanceCounter uses the same monotonic time base in both host processes.
    $ms = [long][Math]::Floor(([Diagnostics.Stopwatch]::GetTimestamp() * 1000.0) /
                             [Diagnostics.Stopwatch]::Frequency)
    $mark = [ordered]@{event=$Event; tick_ms=$ms}
    if ($Plan) {$mark.plan=$Plan}
    $mode = if ($Event -ceq 'start') {[IO.FileMode]::CreateNew} else {[IO.FileMode]::Append}
    $file = [IO.File]::Open($Path,$mode,[IO.FileAccess]::Write,[IO.FileShare]::Read)
    try {
        $line = [Text.Encoding]::ASCII.GetBytes(($mark | ConvertTo-Json -Compress) + [char]10)
        $file.Write($line,0,$line.Length)
    } finally {$file.Dispose()}
}

function Get-PairReceipt([string]$Plan, [string]$Hash, [string]$Entry, [string]$Role,
                         [hashtable]$States) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $actual = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($Plan))).Replace('-','').ToLowerInvariant()
    } finally {$sha.Dispose()}
    $data = $Plan | ConvertFrom-Json
    $now = [DateTimeOffset]::UtcNow
    if ($Role -cnotin @('host','viewer') -or $actual -cne $Hash -or
        $Entry -cnotmatch '^[a-f0-9]{64}$' -or $data.batch -cnotmatch '^[a-f0-9]{32}$' -or
        $data.task -cne 'windows-direct-159' -or $States.Count -ne 2 -or
        [DateTimeOffset]$data.start -gt $now -or [DateTimeOffset]$data.end -le $now -or
        ([DateTimeOffset]$data.end - [DateTimeOffset]$data.start).TotalSeconds -gt 300) {
        throw 'Wrong pair or window'
    }
    foreach ($side in 'host','viewer') {
        $state = $States[$side]
        if ($state.State -cne 'prepared' -or $state.Reply -cne 'none' -or
            $state.Role -cne $side -or $state.Client -cne $data.client -or
            $state.Checked -cne $Hash -or $state.Digest -cne 'none' -or
            [Math]::Abs(([DateTimeOffset]$state.Expires - [DateTimeOffset]$data.end).Ticks) -gt 10) {
            throw 'Check paired preparation'
        }
    }
    return ([ordered]@{batch=$data.batch;plan=$Hash;entry=$Entry;role=$Role;prepared=@('host','viewer');transfer='local-pipe'} |
            ConvertTo-Json -Compress)
}

function Test-PairBound([hashtable]$States, [string]$Batch, [string]$Hash) {
    if ($States.Count -ne 2 -or $Batch -cnotmatch '^[a-f0-9]{32}$' -or
        $Hash -cnotmatch '^[a-f0-9]{64}$') {throw 'Wrong pair'}
    $complete = $true
    foreach ($side in 'host','viewer') {
        $state = $States[$side]
        if ($state.Role -cne $side -or $state.Reply -cne 'none' -or
            $state.State -cnotin @('prepared','bound') -or $state.Checked -cne $Hash) {
            throw 'Unexpected role state'
        }
        if ($state.State -ceq 'prepared') {$complete = $false}
        elseif ($state.Plan -cne $Hash -or $state.Batch -cne $Batch -or $state.BoundRole -cne $side) {
            throw 'Wrong binding'
        }
    }
    return $complete
}

# The trusted lab controller runs these blocks via its existing guest sessions.
# Use only the already logged-in standard account. No saved password or trigger.
$StartPairEntry = {
    param($tag,$account,$kit,$directory,$pilotHash,$entryHash)
    $ErrorActionPreference = 'Stop'
    $user = Get-LocalUser -Name $account
    $device = Get-CimInstance Win32_ComputerSystem
    $groups = @(Get-LocalGroup | Where-Object {
        @(Get-LocalGroupMember -Group $_ | Where-Object {$_.SID.Value -eq $user.SID.Value}).Count
    })
    if ($groups.Count -ne 1 -or $groups[0].SID.Value -ne 'S-1-5-32-545' -or
        !$user.Enabled -or $device.PartOfDomain -or $device.UserName -ne ($device.Name+'\'+$account) -or
        $tag -cnotmatch '^wRD-A35-[0-9a-f]{32}$' -or $directory -ne (Join-Path $env:ProgramFiles $tag) -or
        $kit -notmatch '^[A-Z]:\\A3$' -or (Get-Item -LiteralPath $directory).Attributes -band [IO.FileAttributes]::ReparsePoint -or
        (Get-FileHash -LiteralPath "$directory\pilot.py").Hash -ne $pilotHash -or
        (Get-FileHash -LiteralPath "$directory\assisted_pair_ready.py").Hash -ne $entryHash -or
        (Get-ScheduledTask -TaskPath '\' -TaskName $tag -ErrorAction SilentlyContinue)) {
        throw 'Unexpected local launcher'
    }
    $action = New-ScheduledTaskAction -Execute "$kit\runtime\python.exe" -Argument ('-B "'+$directory+'\pilot.py"') -WorkingDirectory $directory
    $principal = New-ScheduledTaskPrincipal -UserId $user.SID.Value -LogonType Interactive -RunLevel Limited
    $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Minutes 15) -MultipleInstances IgnoreNew
    $task = New-ScheduledTask -Action $action -Principal $principal -Settings $settings
    Register-ScheduledTask -TaskPath '\' -TaskName $tag -InputObject $task | Out-Null
    Start-ScheduledTask -TaskPath '\' -TaskName $tag
}

$RemovePairEntry = {
    param($tag,$account,$kit,$directory)
    $ErrorActionPreference = 'Stop'
    if ($tag -cnotmatch '^wRD-A35-[0-9a-f]{32}$' -or $directory -ne (Join-Path $env:ProgramFiles $tag)) {
        throw 'Wrong local launcher'
    }
    $task = Get-ScheduledTask -TaskPath '\' -TaskName $tag -ErrorAction SilentlyContinue
    if ($task) {
        if ($task.Actions.Count -ne 1 -or $task.Actions[0].Execute -ne "$kit\runtime\python.exe" -or
            $task.Actions[0].Arguments -cne ('-B "'+$directory+'\pilot.py"') -or
            $task.Principal.UserId -notin @((Get-LocalUser -Name $account).SID.Value,($env:COMPUTERNAME+'\'+$account),$account)) {
            throw 'Changed local launcher'
        }
        Unregister-ScheduledTask -TaskPath '\' -TaskName $tag -Confirm:$false
    }
    if (Get-ScheduledTask -TaskPath '\' | Where-Object TaskName -eq $tag) {throw 'Check launcher cleanup'}
}

# An ephemeral viewer key keeps the code out of the management channel.
$NewPairRecipient = {
    param($pin)
    $ErrorActionPreference = 'Stop'
    if ($pin -cnotmatch '^[0-9a-f]{64}$' -or (Get-Variable wrdRecipient -Scope Global -ErrorAction SilentlyContinue)) {
        throw 'Unexpected recipient'
    }
    $key = [Security.Cryptography.RSACng]::new(2048)
    $global:wrdRecipient = @{Key=$key;Plan=$pin}
    return [Convert]::ToBase64String($key.Key.Export([Security.Cryptography.CngKeyBlobFormat]::GenericPublicBlob))
}

# One local pipe per verified test process. Only a sealed payload crosses PowerShell Direct.
$TransferPairCode = {
    param($side, $pin, $folder, $python, $userSid, [string]$payload)
    $ErrorActionPreference = 'Stop'
    if ($side -cnotin @('host','viewer') -or $pin -cnotmatch '^[0-9a-f]{64}$' -or
        !$payload -or
        [IO.File]::ReadAllText("$folder\inbox\both-bound") -cne $pin) {throw 'Wrong transfer scope'}
    if (!('WrdLocal.Peer' -as [type])) {
        Add-Type -Namespace WrdLocal -Name Peer -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError=true)]
public static extern bool GetNamedPipeClientProcessId(Microsoft.Win32.SafeHandles.SafePipeHandle pipe, out uint pid);
'@
    }
    $ProtectPairValue = {
        param([byte[]]$buffer,[string]$recipient)
        $ErrorActionPreference = 'Stop'
        $public = [Security.Cryptography.CngKey]::Import([Convert]::FromBase64String($recipient),
            [Security.Cryptography.CngKeyBlobFormat]::GenericPublicBlob)
        try {
            $sender = [Security.Cryptography.RSACng]::new($public)
            try {
                return [Convert]::ToBase64String($sender.Encrypt($buffer,[Security.Cryptography.RSAEncryptionPadding]::OaepSHA256))
            } finally {$sender.Dispose()}
        } finally {$public.Dispose()}
    }

    $ReadPairValue = {
        param([string]$pin,[string]$sealed)
        $ErrorActionPreference = 'Stop'
        $recipient = $global:wrdRecipient
        Remove-Variable wrdRecipient -Scope Global
        try {
            if ($pin -cne $recipient.Plan) {throw 'Wrong recipient'}
            return ,($recipient.Key.Decrypt([Convert]::FromBase64String($sealed),[Security.Cryptography.RSAEncryptionPadding]::OaepSHA256))
        } finally {$recipient.Key.Dispose()}
    }
    $nonce = [guid]::NewGuid().ToString('N')
    $acl = [IO.Pipes.PipeSecurity]::new()
    $acl.SetAccessRuleProtection($true,$false)
    foreach ($principal in @('S-1-5-2',$userSid)) {
        $sid = [Security.Principal.SecurityIdentifier]::new($principal)
        $mode = if ($principal -eq 'S-1-5-2') {'Deny'} else {'Allow'}
        $acl.AddAccessRule([IO.Pipes.PipeAccessRule]::new($sid,'FullControl',$mode))
    }
    $pipe = [IO.Pipes.NamedPipeServerStream]::new("wrd-transfer-$nonce",'InOut',1,'Byte','Asynchronous',256,256,$acl)
    $buffer = [byte[]]::new(12)
    $value = $null
    try {
        function Read-Exact([int]$n) {
            $i = 0
            while ($i -lt $n) {
                $read = $pipe.ReadAsync($buffer,$i,($n-$i))
                if (!$read.Wait(5000) -or $read.Result -le 0) {throw 'Check incomplete transfer'}
                $i += $read.Result
            }
        }
        $connect = $pipe.WaitForConnectionAsync()
        [IO.File]::WriteAllText("$folder\inbox\pipe.part","$side|$pin|$nonce",[Text.Encoding]::ASCII)
        [IO.File]::Move("$folder\inbox\pipe.part","$folder\inbox\pipe.txt")
        if (!$connect.Wait(14000)) {throw 'Timed out waiting for local pipe'}
        [uint32]$peerId = 0
        if (![WrdLocal.Peer]::GetNamedPipeClientProcessId($pipe.SafePipeHandle,[ref]$peerId)) {
            throw 'Check transfer process'
        }
        $peer = Get-CimInstance Win32_Process -Filter "ProcessId=$peerId"
        $line = $peer.CommandLine
        if ($peer.ExecutablePath -ne $python -or !$line.Contains("$folder\assisted_pair_ready.py") -or
            !$line.Contains("--authorize $side ") -or !$line.Contains("--plan-sha256 $pin ") -or
            !$line.Contains('--transfer local-pipe')) {throw 'Wrong transfer process'}
        $pipe.WriteByte(82)
        if ($side -ceq 'host') {
            Read-Exact 12
            if (@($buffer | Where-Object {$_ -lt 48 -or $_ -gt 57}).Count) {throw 'Wrong format'}
            $value = & $ProtectPairValue $buffer $payload
            $pipe.WriteByte(65)
        } else {
            $buffer = & $ReadPairValue $pin $payload
            if ($buffer.Length -ne 12 -or @($buffer | Where-Object {$_ -lt 48 -or $_ -gt 57}).Count) {
                throw 'Wrong protected transfer'
            }
            $pipe.Write($buffer,0,12)
        }
        $pipe.Flush()
        Read-Exact 1
        if ($buffer[0] -ne 75) {throw 'Missing local receipt'}
        if ($side -ceq 'host') {return $value}
    } finally {
        [Array]::Clear($buffer,0,$buffer.Length)
        $pipe.Dispose()
    }
}

# A new client never changes the approved helper files. The local pipe carries
# a fixed length digest before each non-probe request, never a path or script.
function Read-PairClientDigest([IO.Stream]$Stream) {
    $bytes = [byte[]]::new(64)
    for ($i = 0; $i -lt $bytes.Length; $i++) {
        $value = $Stream.ReadByte()
        if ($value -lt 0) {throw 'Missing client digest'}
        $bytes[$i] = $value
    }
    $digest = [Text.Encoding]::ASCII.GetString($bytes)
    if ($digest -cnotmatch '\A[0-9a-f]{64}\z') {throw 'Invalid client digest'}
    return $digest
}

function Test-PairClientSlot([string]$Directory, [string]$Expected) {
    $file = Get-Item -LiteralPath (Join-Path $Directory 'client.bin') -ErrorAction Stop
    if ($Expected -cnotmatch '\A[0-9a-f]{64}\z' -or $file.PSIsContainer -or
        $file.Attributes -band [IO.FileAttributes]::ReparsePoint -or
        $file.Length -lt 2 -or $file.Length -gt 128MB -or
        (Get-FileHash -LiteralPath $file.FullName).Hash -ne $Expected) {
        throw 'Wrong staged client'
    }
}

# Only inside a fresh guest suite owned by the administrator. The existing
# unprivileged guest test process checks the digest again before launching.
$InstallPairClient = {
    param([string]$Directory, [string]$Package, [string]$Expected)
    $ErrorActionPreference = 'Stop'
    if ($Package -cnotmatch '\An[1-9]\d{1,3}\z' -or
        $Expected -cnotmatch '\A[0-9a-f]{64}\z') {throw 'Bad client identity'}
    $source = Join-Path $Directory 'client.bin'
    $suite = Join-Path $Directory 'suite'
    $target = Join-Path $suite $Package
    foreach ($path in @($source, $suite, $target)) {
        if ((Get-Item -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw 'Unexpected guest link'
        }
    }
    if ((Get-FileHash -LiteralPath $source).Hash -ne $Expected) {
        throw 'Guest client digest mismatch'
    }
    $manifest = Join-Path $suite 'digests.json'
    $hashes = [IO.File]::ReadAllText($manifest) | ConvertFrom-Json
    if ($hashes.PSObject.Properties.Name -cnotcontains $Package -or
        $hashes.$Package -cne 'pending') {throw 'Client slot already used or unknown'}
    [IO.File]::Move($source, (Join-Path $target 'wRemoteDesktop.exe'))
    $hashes.$Package = $Expected
    [IO.File]::WriteAllText($manifest, ($hashes | ConvertTo-Json -Compress), [Text.Encoding]::ASCII)
}
