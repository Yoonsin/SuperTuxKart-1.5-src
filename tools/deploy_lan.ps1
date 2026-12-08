[CmdletBinding()]
param(
    [string]$Clients = '',
    [string]$WindowsBuildDirectory = 'build',
    [ValidateSet('Release', 'RelWithDebInfo')]
    [string]$Configuration = 'Release',
    [string]$AndroidApk = '',
    [ValidateSet('', 'Release', 'Debug')]
    [string]$AndroidConfiguration = '',
    [string]$BashPath = '',
    [string]$AdbPath = '',
    [switch]$SkipBuild,
    [switch]$Plan
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent

function Resolve-RepoPath([string]$Path) {
    if ([IO.Path]::IsPathRooted($Path)) { return [IO.Path]::GetFullPath($Path) }
    return [IO.Path]::GetFullPath((Join-Path $repo $Path))
}

function Read-ZipXml($Zip, [string]$Name) {
    $entry = $Zip.GetEntry($Name)
    if (!$entry) { throw "Missing XLSX entry: $Name" }
    $reader = [IO.StreamReader]::new($entry.Open())
    try {
        $xml = [xml]::new()
        $xml.XmlResolver = $null
        $xml.LoadXml($reader.ReadToEnd())
        return ,$xml
    }
    finally { $reader.Dispose() }
}

function Read-Clients([string]$Path, [ref]$AndroidChoices) {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $stream = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite')
    $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read)
    try {
        $workbook = Read-ZipXml $zip 'xl/workbook.xml'
        $spreadsheetNs = 'http://schemas.openxmlformats.org/spreadsheetml/2006/main'
        $sheet = @($workbook.GetElementsByTagName('sheet', $spreadsheetNs) | Where-Object { $_.GetAttribute('name') -eq 'Clients' })
        if ($sheet.Count -ne 1) { throw 'The workbook must have a sheet named Clients.' }
        $relationId = $sheet[0].GetAttribute('id', 'http://schemas.openxmlformats.org/officeDocument/2006/relationships')
        $relations = Read-ZipXml $zip 'xl/_rels/workbook.xml.rels'
        $relation = @($relations.DocumentElement.ChildNodes | Where-Object { $_.GetAttribute('Id') -eq $relationId })
        if ($relation.Count -ne 1) { throw 'Invalid Clients worksheet relationship.' }
        $target = $relation[0].GetAttribute('Target')
        $entryName = if ($target.StartsWith('/')) { $target.TrimStart('/') } else { 'xl/' + $target }
        $sheetXml = Read-ZipXml $zip $entryName
        $ns = [Xml.XmlNamespaceManager]::new($sheetXml.NameTable)
        $ns.AddNamespace('s', 'http://schemas.openxmlformats.org/spreadsheetml/2006/main')
        $strings = @()
        if ($zip.GetEntry('xl/sharedStrings.xml')) {
            $shared = Read-ZipXml $zip 'xl/sharedStrings.xml'
            $strings = @($shared.GetElementsByTagName('si', $spreadsheetNs) | ForEach-Object {
                ($_.GetElementsByTagName('t', $spreadsheetNs) | ForEach-Object { $_.InnerText }) -join ''
            })
        }
        $headerFound = $false
        $choices = @{ Release = ''; Debug = '' }
        foreach ($row in $sheetXml.SelectNodes('//s:sheetData/s:row', $ns)) {
            $values = @('', '', '', '', '')
            foreach ($cell in $row.SelectNodes('s:c', $ns)) {
                $address = $cell.GetAttribute('r')
                $choice = switch ($address) { 'H27' { 'Release' } 'H28' { 'Debug' } default { '' } }
                if ($address -match '^([A-E])[0-9]+$') { $column = [int][char]$Matches[1] - [int][char]'A' }
                elseif (!$choice) { continue }
                if ($cell.SelectSingleNode('s:f', $ns)) { throw "Use text, not formulas, in $($cell.GetAttribute('r'))." }
                $value = $cell.SelectSingleNode('s:v', $ns)
                $text = ''
                if ($cell.GetAttribute('t') -eq 's' -and $null -ne $value) {
                    $text = $strings[[int]$value.InnerText]
                }
                elseif ($cell.GetAttribute('t') -eq 'inlineStr') {
                    $text = ($cell.SelectNodes('s:is//s:t', $ns) | ForEach-Object { $_.InnerText }) -join ''
                }
                elseif ($null -ne $value) { $text = $value.InnerText }
                if ($choice) { $choices[$choice] = $text.Trim() }
                else { $values[$column] = $text.Trim() }
            }
            if ($row.GetAttribute('r') -eq '1') {
                $expected = @('IP 주소:포트', '공유 폴더 주소', '플랫폼', '비고', '배포')
                if (($values -join '|') -ne ($expected -join '|')) { throw 'Use the current Clients template with the A1:E1 headers, including the deployment checkbox column.' }
                $headerFound = $true
                continue
            }
            if (($values[0..2] -join '').Length -eq 0) { continue }
            if ($values[4] -notin @('', '0', '1', 'FALSE', 'TRUE')) { throw "Invalid deployment checkbox value in E$($row.GetAttribute('r')). Use TRUE or FALSE." }
            [pscustomobject]@{
                Row = [int]$row.GetAttribute('r'); Address = $values[0]
                Share = $values[1]; Platform = $values[2]; Note = $values[3]
                Enabled = $values[4] -in @('1', 'TRUE')
            }
        }
        if (!$headerFound) { throw 'Missing Clients sheet headers.' }
        if ($null -ne $AndroidChoices) { $AndroidChoices.Value = $choices }
    }
    finally { $zip.Dispose(); $stream.Dispose() }
}

function Get-LanAddresses {
    foreach ($adapter in [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
        if ($adapter.OperationalStatus -ne 'Up' -or $adapter.NetworkInterfaceType -eq 'Loopback') { continue }
        foreach ($address in $adapter.GetIPProperties().UnicastAddresses) {
            if ($address.Address.AddressFamily -eq 'InterNetwork' -and $address.IPv4Mask.ToString() -ne '0.0.0.0') {
                [pscustomobject]@{ Address = $address.Address; Mask = $address.IPv4Mask }
            }
        }
    }
}

function Test-OnLan([string]$Address, [object[]]$Networks) {
    $bytes = ([Net.IPAddress]::Parse($Address)).GetAddressBytes()
    $private = $bytes[0] -eq 10 -or ($bytes[0] -eq 172 -and $bytes[1] -ge 16 -and $bytes[1] -le 31) -or
        ($bytes[0] -eq 192 -and $bytes[1] -eq 168)
    if (!$private) { return $false }
    foreach ($network in $Networks) {
        $local = $network.Address.GetAddressBytes()
        $mask = $network.Mask.GetAddressBytes()
        $same = $true; $isBase = $true; $isBroadcast = $true
        for ($i = 0; $i -lt 4; $i++) {
            if (($bytes[$i] -band $mask[$i]) -ne ($local[$i] -band $mask[$i])) { $same = $false }
            $hostBits = $bytes[$i] -band (255 -bxor $mask[$i])
            if ($hostBits -ne 0) { $isBase = $false }
            if ($hostBits -ne (255 -bxor $mask[$i])) { $isBroadcast = $false }
        }
        if ($same -and !$isBase -and !$isBroadcast) { return $true }
    }
    return $false
}

function Resolve-Client($Client) {
    if ($Client.Platform -notin @('Windows', 'Android')) { throw 'Platform must be Windows or Android.' }
    if ($Client.Address -notmatch '^([0-9]{1,3}(?:\.[0-9]{1,3}){3})(?::([0-9]{1,5}))?$') {
        throw 'Use an IPv4 address, with a port for Android (for example 192.168.0.30:37123).'
    }
    $address = $Matches[1]; $portText = $Matches[2]
    $parsed = $null
    if (![Net.IPAddress]::TryParse($address, [ref]$parsed) -or $parsed.ToString() -ne $address) { throw 'Invalid IPv4 address.' }
    $port = if ($portText) { [int]$portText } elseif ($Client.Platform -eq 'Windows') { 445 } else { 0 }
    if ($port -lt 1 -or $port -gt 65535) { throw 'Port must be between 1 and 65535.' }
    $destination = ''
    if ($Client.Platform -eq 'Windows') {
        if ($port -ne 445) { throw 'Windows file sharing uses port 445.' }
        if ($Client.Share -notmatch '^\\\\([^\\]+)\\([^\\]+)(?:\\.*)?$' -or $Matches[1] -ne $address) {
            throw 'The UNC share must use the same IP as the address column (for example \\192.168.0.20\Games).'
        }
        $segments = $Client.Share.Substring(2).TrimEnd('\').Split('\')
        foreach ($segment in $segments) {
            if (!$segment -or $segment -in @('.', '..') -or $segment -match '[<>:"/|?*\x00-\x1f]' -or $segment -match '[. ]$') {
                throw 'Invalid shared folder path.'
            }
        }
        $destination = $Client.Share.TrimEnd('\') + '\SuperTuxKart-LAN'
    }
    elseif ($Client.Share) { throw 'Leave the shared folder blank for Android.' }
    [pscustomobject]@{
        Row = $Client.Row; Platform = $Client.Platform; Address = $address; Port = $port
        Endpoint = "${address}:$port"; Destination = $destination; Note = $Client.Note
    }
}

function Invoke-Native([string]$File, [string[]]$Arguments) {
    & $File @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$File failed (exit $LASTEXITCODE)." }
}

function Copy-DeployFiles([string]$Source, [string]$Destination, [string[]]$Files = @('*')) {
    # ponytail: copy-only updates retain removed files; use versioned installs if removal becomes necessary.
    & robocopy.exe $Source $Destination @Files /E /COPY:DAT /DCOPY:DAT /R:1 /W:1 /XJ /NP /NFL /NDL /NJH | Out-Host
    if ($LASTEXITCODE -ge 8) { throw "File copy failed (robocopy exit $LASTEXITCODE). Close the game and check share write access." }
}

function Get-RuntimeDirectory {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio C++ redistributable files not found.' }
    $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $runtime = @(Get-ChildItem -Path (Join-Path $installation 'VC/Redist/MSVC/*/x64/Microsoft.VC143.CRT') -Directory |
        Sort-Object FullName -Descending | Select-Object -First 1)
    if (!$runtime) { throw 'Install the Visual Studio x64 C++ runtime/redist component before deploying Windows builds.' }
    return $runtime[0].FullName
}

function Resolve-AndroidConfiguration($Choices) {
    if ($AndroidConfiguration) { return $AndroidConfiguration }
    foreach ($name in @('Release', 'Debug')) {
        if ($Choices[$name] -notin @('', '0', '1', 'FALSE', 'TRUE')) { throw "Invalid Android $name checkbox. Use TRUE or FALSE." }
    }
    $release = $Choices.Release -in @('1', 'TRUE')
    $debug = $Choices.Debug -in @('1', 'TRUE')
    if ($release -eq $debug) { throw 'Check exactly one Android build mode: Release (H27) or Debug (H28).' }
    if ($release) { return 'Release' }
    return 'Debug'
}

function Get-AndroidApk([string]$BuildType) {
    if ($AndroidApk) { return Resolve-RepoPath $AndroidApk }
    $variant = $BuildType.ToLowerInvariant()
    return Resolve-RepoPath "android/build/outputs/apk/$variant/android-$variant.apk"
}

function Build-Android([string]$BuildType, [string]$Apk) {
    $bash = $BashPath
    if (!$bash) {
        $bash = Join-Path $env:ProgramFiles 'Git/bin/bash.exe'
        if (!(Test-Path -LiteralPath $bash)) { throw 'Git Bash was not found. Set -BashPath to the Bash used for android/make.sh.' }
    }
    # make.sh can exit 0 on an early error. Removing the old output from its path
    # forces packaging and lets us verify a new APK before any device receives it.
    $backup = ''
    if (Test-Path -LiteralPath $Apk) {
        $backup = $Apk + '.lan-backup-' + [guid]::NewGuid().ToString('N')
        Move-Item -LiteralPath $Apk -Destination $backup
    }
    try {
        $launcher = (Resolve-RepoPath 'tools/build_android_lan.sh').Replace('\', '/')
        Invoke-Native $bash @('--login', '-i', $launcher, $BuildType)
        if (!(Test-Path -LiteralPath $Apk) -or (Get-Item -LiteralPath $Apk).Length -eq 0) {
            throw "make.sh did not produce $Apk. Check the existing Bash build environment."
        }
    }
    catch {
        if ($backup) { Copy-Item -LiteralPath $backup -Destination $Apk -Force; Remove-Item -LiteralPath $backup }
        throw
    }
    if ($backup) { Remove-Item -LiteralPath $backup }
}

function Test-ClientPort($Client) {
    $socket = [Net.Sockets.TcpClient]::new()
    try {
        $pending = $socket.BeginConnect($Client.Address, $Client.Port, $null, $null)
        if (!$pending.AsyncWaitHandle.WaitOne(1500)) { return $false }
        $socket.EndConnect($pending)
        return $true
    }
    catch { return $false }
    finally { $socket.Dispose() }
}

function Install-Android($Client, [string]$Apk, [string]$Adb) {
    Invoke-Native $Adb @('connect', $Client.Endpoint)
    Invoke-Native $Adb @('-s', $Client.Endpoint, 'get-state')
    # -r installs missing apps and replaces existing ones, preserving data. Never uninstall on signature errors.
    Invoke-Native $Adb @('-s', $Client.Endpoint, 'install', '-r', '-g', $Apk)
}

function Invoke-LanDeploy {
    $clientFile = if ($Clients) { Resolve-RepoPath $Clients } else { Join-Path $repo 'LAN-Clients.xlsx' }
    if (!(Test-Path -LiteralPath $clientFile)) {
        if ($Plan) { throw 'Create LAN-Clients.xlsx from tools/lan-clients.template.xlsx first.' }
        Copy-Item -LiteralPath (Join-Path $repo 'tools/lan-clients.template.xlsx') -Destination $clientFile
        Write-Host "Created $clientFile. Fill the Clients sheet, save it, then run again."
        return 0
    }
    $networks = @(Get-LanAddresses)
    $results = [Collections.Generic.List[object]]::new()
    $androidChoices = $null
    $rows = @(Read-Clients $clientFile ([ref]$androidChoices))
    if (!$rows.Count) { throw "No clients configured. Fill A:D on the Clients sheet in $clientFile, check E for deployment, and save it." }
    $targets = @(
        foreach ($row in $rows) {
            if (!$row.Enabled) { Write-Host "[OFF] Row $($row.Row): not selected for deployment."; continue }
            try {
                $client = Resolve-Client $row
                if (!(Test-OnLan $client.Address $networks)) { throw 'Outside the active private IPv4 LAN subnet; skipped.' }
                $client
            }
            catch {
                $results.Add([pscustomobject]@{ Row = $row.Row; Platform = $row.Platform; Address = $row.Address; Note = $row.Note; Status = 'SKIPPED'; Message = $_.Exception.Message })
                Write-Host "[SKIP] Row $($row.Row): $($_.Exception.Message)" -ForegroundColor Yellow
            }
        }
    )
    if (!$targets.Count -and !$results.Count) { Write-Host 'No devices selected. Nothing was built or deployed.'; return 0 }
    foreach ($client in $targets) { Write-Host "[TARGET] $($client.Platform) $($client.Endpoint) $($client.Destination) $($client.Note)" }
    if ($Plan) {
        if ($targets.Platform -contains 'Android') {
            try {
                $mode = Resolve-AndroidConfiguration $androidChoices
                Write-Host "[ANDROID] $mode : $(Get-AndroidApk $mode)"
            }
            catch { Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red; return 1 }
        }
        Write-Host "Plan only: $($targets.Count) LAN targets, $($results.Count) skipped. No build or network connection performed."
        if ($results.Count) { return 1 }
        return 0
    }

    $windowsBin = Resolve-RepoPath "$WindowsBuildDirectory/bin/$Configuration"
    $apk = ''
    $windowsReady = $false; $androidReady = $false; $runtime = ''; $adb = $AdbPath
    $buildErrors = @{}
    foreach ($platform in @($targets.Platform | Select-Object -Unique)) {
        try {
            if ($platform -eq 'Windows') {
                if (!$SkipBuild) { Invoke-Native 'cmake.exe' @('--build', (Resolve-RepoPath $WindowsBuildDirectory), '--config', $Configuration, '--parallel') }
                if (!(Test-Path -LiteralPath (Join-Path $windowsBin 'supertuxkart.exe'))) { throw "Missing $windowsBin/supertuxkart.exe" }
                if (!(Test-Path -LiteralPath (Join-Path $repo 'data/tracks')) -or !(Test-Path -LiteralPath (Join-Path $repo 'data/karts'))) { throw 'Missing full Windows game assets in data/.' }
                $runtime = Get-RuntimeDirectory
                $windowsReady = $true
            }
            else {
                $mode = Resolve-AndroidConfiguration $androidChoices
                $apk = Get-AndroidApk $mode
                Write-Host "[ANDROID] $mode : $apk"
                if (!$SkipBuild) { Build-Android $mode $apk }
                if (!(Test-Path -LiteralPath $apk)) { throw "Missing APK: $apk" }
                if (!$adb) {
                    $sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { $env:ANDROID_HOME }
                    if ($sdk -and (Test-Path -LiteralPath (Join-Path $sdk 'platform-tools/adb.exe'))) { $adb = Join-Path $sdk 'platform-tools/adb.exe' }
                    else { $adb = (Get-Command adb.exe -ErrorAction Stop).Source }
                }
                $androidReady = $true
            }
        }
        catch { $buildErrors[$platform] = $_.Exception.Message; Write-Host "[BUILD FAILED] ${platform}: $($_.Exception.Message)" -ForegroundColor Red }
    }
    foreach ($client in $targets) {
        $status = 'OK'; $message = ''
        try {
            if ($buildErrors.ContainsKey($client.Platform)) { throw $buildErrors[$client.Platform] }
            if (!(Test-ClientPort $client)) { throw 'Device is offline or its sharing/debugging port is closed.' }
            if ($client.Platform -eq 'Windows' -and $windowsReady) {
                $isUpdate = Test-Path -LiteralPath ($client.Destination + '\supertuxkart.exe')
                Copy-DeployFiles $windowsBin $client.Destination @('*.exe', '*.dll')
                Copy-DeployFiles $runtime $client.Destination @('*.dll')
                Copy-DeployFiles (Join-Path $repo 'data') ($client.Destination + '\data')
                $message = if ($isUpdate) { 'Updated Windows portable installation.' } else { 'Installed Windows portable application.' }
            }
            elseif ($client.Platform -eq 'Android' -and $androidReady) {
                Install-Android $client $apk $adb
                $message = 'Installed/updated APK, preserving app data.'
            }
            else { throw 'Build inputs are not ready.' }
            Write-Host "[OK] $($client.Endpoint): $message" -ForegroundColor Green
        }
        catch { $status = 'FAILED'; $message = $_.Exception.Message; Write-Host "[FAILED] $($client.Endpoint): $message" -ForegroundColor Red }
        $results.Add([pscustomobject]@{ Row = $client.Row; Platform = $client.Platform; Address = $client.Endpoint; Note = $client.Note; Status = $status; Message = $message })
    }
    $logDirectory = Join-Path $repo 'out/lan-deploy'
    New-Item -ItemType Directory -Path $logDirectory -Force | Out-Null
    $log = Join-Path $logDirectory ("results-{0}.csv" -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    $results | Export-Csv -LiteralPath $log -Encoding UTF8 -NoTypeInformation
    $results | Format-Table Row, Platform, Address, Status, Note -AutoSize | Out-Host
    Write-Host "Results: $log"
    if (@($results | Where-Object { $_.Status -ne 'OK' }).Count) { return 1 }
    return 0
}

if ($MyInvocation.InvocationName -ne '.') {
    try { exit (Invoke-LanDeploy) }
    catch { Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red; exit 1 }
}
