$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'deploy_lan.ps1')

function Assert($Condition, [string]$Message) {
    if (!$Condition) { throw "FAIL: $Message" }
}
function Assert-Rejected([scriptblock]$Action, [string]$Message) {
    $rejected = $false
    try { & $Action | Out-Null } catch { $rejected = $true }
    Assert $rejected $Message
}
function Write-Fixture([string]$Path, [string]$Rows, [switch]$Shared, [string]$Release = '1', [string]$Debug = '0') {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::Open($Path, 'Create')
    $header = '<row r="1">'
    $labels = @('IP 주소:포트', '공유 폴더 주소', '플랫폼', '비고', '배포')
    for ($i = 0; $i -lt 5; $i++) { $header += '<c r="' + [char](65 + $i) + '1" t="inlineStr"><is><t>' + $labels[$i] + '</t></is></c>' }
    $header += '</row>'
    $entries = @{
        'xl/workbook.xml' = '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="Clients" sheetId="1" r:id="rId1"/></sheets></workbook>'
        'xl/_rels/workbook.xml.rels' = '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Target="worksheets/sheet1.xml"/></Relationships>'
        'xl/worksheets/sheet1.xml' = '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData>' + $header + $Rows + '<row r="27"><c r="H27" t="b"><v>' + $Release + '</v></c></row><row r="28"><c r="H28" t="b"><v>' + $Debug + '</v></c></row></sheetData></worksheet>'
    }
    if ($Shared) { $entries['xl/sharedStrings.xml'] = '<sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><si><t>192.168.0.30:37123</t></si><si><r><t>And</t></r><r><t>roid</t></r></si></sst>' }
    try {
        foreach ($name in $entries.Keys) {
            $writer = [IO.StreamWriter]::new($zip.CreateEntry($name).Open())
            try { $writer.Write($entries[$name]) } finally { $writer.Dispose() }
        }
    }
    finally { $zip.Dispose() }
}

$work = Join-Path $repo ('build/lan-deploy-check-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$networks = @([pscustomobject]@{ Address = [Net.IPAddress]::Parse('192.168.0.5'); Mask = [Net.IPAddress]::Parse('255.255.255.0') })
Assert (Test-OnLan '192.168.0.20' $networks) 'same LAN allowed'
foreach ($address in @('192.168.1.20', '10.0.0.20', '8.8.8.8', '127.0.0.1', '192.168.0.0', '192.168.0.255')) {
    Assert (!(Test-OnLan $address $networks)) "reject out-of-LAN/network/broadcast $address"
}
$pc = [pscustomobject]@{ Row = 2; Platform = 'Windows'; Address = '192.168.0.20:445'; Share = '\\192.168.0.20\Games'; Note = 'PC' }
$resolved = Resolve-Client $pc
Assert ($resolved.Destination -eq '\\192.168.0.20\Games\SuperTuxKart-LAN') 'dedicated portable folder'
$pc.Address = '192.168.0.20'
Assert ((Resolve-Client $pc).Port -eq 445) 'SMB default port'
foreach ($share in @('\\192.168.0.99\Games', '\\example.com\Games', '\\192.168.0.20\Games\..\Other', '\\192.168.0.20\Games\*')) {
    $pc.Share = $share
    Assert-Rejected { Resolve-Client $pc } "invalid or mismatched share $share"
}
$phone = [pscustomobject]@{ Row = 3; Platform = 'Android'; Address = '192.168.0.30:37123'; Share = ''; Note = 'Phone' }
Assert ((Resolve-Client $phone).Endpoint -eq $phone.Address) 'Android endpoint'
foreach ($address in @('192.168.0.30', '192.168.0.30:0', '192.168.0.30:65536', '999.168.0.30:1234', '192.168.000.30:1234', 'localhost:5555')) {
    $phone.Address = $address
    Assert-Rejected { Resolve-Client $phone } "invalid endpoint $address"
}
Assert (@(Read-Clients (Join-Path $PSScriptRoot 'lan-clients.template.xlsx')).Count -eq 0) 'template examples are never deployment targets'
$templateChoices = $null
Read-Clients (Join-Path $PSScriptRoot 'lan-clients.template.xlsx') ([ref]$templateChoices) | Out-Null
Assert ((Resolve-AndroidConfiguration $templateChoices) -eq 'Release') 'Release is the workbook default'
Assert ((Resolve-AndroidConfiguration @{ Release = '0'; Debug = '1' }) -eq 'Debug') 'Debug checkbox'
Assert-Rejected { Resolve-AndroidConfiguration @{ Release = '1'; Debug = '1' } } 'both Android modes rejected'
Assert-Rejected { Resolve-AndroidConfiguration @{ Release = '0'; Debug = '0' } } 'missing Android mode rejected'
Assert ((Get-AndroidApk 'Release') -like '*\release\android-release.apk') 'Release APK path'
Assert ((Get-AndroidApk 'Debug') -like '*\debug\android-debug.apk') 'Debug APK path'
$fixture = Join-Path $work 'clients.xlsx'
Write-Fixture $fixture '<row r="3"><c r="A3" t="s"><v>0</v></c><c r="C3" t="s"><v>1</v></c><c r="D3" t="inlineStr"><is><t> 테스트 폰 </t></is></c><c r="E3" t="b"><v>1</v></c></row><row r="4"><c r="D4" t="inlineStr"><is><t>note only</t></is></c></row>' -Shared
$rows = @(Read-Clients $fixture)
Assert ($rows.Count -eq 1 -and $rows[0].Platform -eq 'Android' -and $rows[0].Note -eq '테스트 폰' -and $rows[0].Row -eq 3 -and $rows[0].Enabled) 'shared/rich strings, sparse cells, blanks, Unicode and boolean checkboxes'
$formulaFile = Join-Path $work 'formula.xlsx'
Write-Fixture $formulaFile '<row r="2"><c r="A2"><f>1+1</f><v>2</v></c></row>'
Assert-Rejected { Read-Clients $formulaFile } 'formula cells rejected'

$source = Join-Path $work 'source'; $destination = Join-Path $work 'installed'
New-Item -ItemType Directory -Path $source | Out-Null
[IO.File]::WriteAllText((Join-Path $source 'game.txt'), 'first')
Copy-DeployFiles $source $destination
Assert ([IO.File]::ReadAllText((Join-Path $destination 'game.txt')) -eq 'first') 'first install creates folder and files'
[IO.File]::WriteAllText((Join-Path $source 'game.txt'), 'updated content')
[IO.File]::WriteAllText((Join-Path $destination 'user.txt'), 'keep')
Copy-DeployFiles $source $destination
Assert ([IO.File]::ReadAllText((Join-Path $destination 'game.txt')) -eq 'updated content') 'update replaces changed file'
Assert (Test-Path -LiteralPath (Join-Path $destination 'user.txt')) 'update preserves unrelated files'

$script:calls = @()
$script:producedApk = Join-Path $work 'built.apk'
$BashPath = Join-Path $work 'bash.exe'
[IO.File]::WriteAllText($BashPath, 'mock executable')
$script:produceApk = $true
function Invoke-Native([string]$File, [string[]]$Arguments) {
    $script:calls += ,$Arguments
    Assert (!(Test-Path -LiteralPath $script:producedApk)) 'previous APK removed before make.sh'
    if ($script:produceApk) { [IO.File]::WriteAllText($script:producedApk, 'new APK') }
}
[IO.File]::WriteAllText($script:producedApk, 'old APK')
Build-Android 'Release' $script:producedApk
Assert (($script:calls[0] -join '|') -eq ('--login|-i|' + (Join-Path $repo 'tools/build_android_lan.sh').Replace('\','/') + '|Release')) 'Bash login environment and make.sh launcher, Release selected'
Assert ([IO.File]::ReadAllText($script:producedApk) -eq 'new APK') 'fresh APK retained'
Build-Android 'Debug' $script:producedApk
Assert ($script:calls[1][-1] -eq 'Debug') 'Debug passed to make.sh launcher'
$script:produceApk = $false
[IO.File]::WriteAllText($script:producedApk, 'restore me')
Assert-Rejected { Build-Android 'Release' $script:producedApk } 'make.sh returning zero without an APK is rejected'
Assert ([IO.File]::ReadAllText($script:producedApk) -eq 'restore me') 'previous APK restored after failed build'
Assert (@(Get-ChildItem -LiteralPath $work -Filter '*.lan-backup-*').Count -eq 0) 'no backup files left after successful recovery'
$script:calls = @()
function Invoke-Native([string]$File, [string[]]$Arguments) { $script:calls += ,$Arguments }
$phone.Address = '192.168.0.30:37123'
Install-Android (Resolve-Client $phone) 'test.apk' 'adb.exe'
Assert ($script:calls.Count -eq 3) 'connect, check authorization, install'
Assert (($script:calls[2] -join '|') -eq '-s|192.168.0.30:37123|install|-r|-g|test.apk') 'replace install preserves data, grants runtime permissions, and selects configured device'

# Exercise failure isolation without contacting a device or starting a build.
function Get-LanAddresses { $networks }
function Test-ClientPort($Client) { return $true }
function Install-Android($Client, $Apk, $Adb) { if ($Client.Address -eq '192.168.0.30') { throw 'simulated first-device failure' }; $script:secondInstalled = $true }
$twoPhones = Join-Path $work 'two-phones.xlsx'
Write-Fixture $twoPhones '<row r="2"><c r="A2" t="inlineStr"><is><t>192.168.0.30:37123</t></is></c><c r="C2" t="inlineStr"><is><t>Android</t></is></c><c r="E2" t="b"><v>1</v></c></row><row r="3"><c r="A3" t="inlineStr"><is><t>192.168.0.31:37124</t></is></c><c r="C3" t="inlineStr"><is><t>Android</t></is></c><c r="E3" t="b"><v>1</v></c></row>'
$Clients = $twoPhones; $SkipBuild = $true; $AndroidApk = Join-Path $work 'test.apk'; $AdbPath = 'adb.exe'
[IO.File]::WriteAllText($AndroidApk, 'test artifact')
$script:secondInstalled = $false
$repo = $work
Assert ((Invoke-LanDeploy) -eq 1) 'partial failure reported as unsuccessful'
Assert $script:secondInstalled 'remaining devices continue after failure'
$SkipBuild = $false
function Build-Android { throw 'simulated build failure' }
$script:secondInstalled = $false
Assert ((Invoke-LanDeploy) -eq 1) 'build failure reported'
Assert (!$script:secondInstalled) 'stale APK is never deployed after a failed build'
$Plan = $true
function Test-ClientPort($Client) { throw 'Plan must never probe the network' }
Assert ((Invoke-LanDeploy) -eq 0) 'plan skips builds and network connections'
$unselected = Join-Path $work 'unselected.xlsx'
Write-Fixture $unselected '<row r="2"><c r="A2" t="inlineStr"><is><t>not-an-address</t></is></c><c r="C2" t="inlineStr"><is><t>Android</t></is></c><c r="E2" t="b"><v>0</v></c></row><row r="3"><c r="A3" t="inlineStr"><is><t>also-not-an-address</t></is></c><c r="E3" t="inlineStr"><is><t>FALSE</t></is></c></row><row r="4"><c r="A4" t="inlineStr"><is><t>8.8.8.8</t></is></c></row>'
$Clients = $unselected; $Plan = $false
Assert ((Invoke-LanDeploy) -eq 0) 'unchecked/blank rows cause no validation, builds or network probes'
$mixed = Join-Path $work 'mixed.xlsx'
Write-Fixture $mixed '<row r="2"><c r="A2" t="inlineStr"><is><t>192.168.0.31:37124</t></is></c><c r="C2" t="inlineStr"><is><t>Android</t></is></c><c r="E2" t="b"><v>1</v></c></row><row r="3"><c r="A3" t="inlineStr"><is><t>not-a-device</t></is></c><c r="C3" t="inlineStr"><is><t>Windows</t></is></c><c r="E3" t="b"><v>0</v></c></row>'
function Test-ClientPort($Client) { return $true }
$script:installed = @()
function Install-Android($Client, $Apk, $Adb) { $script:installed += $Client.Endpoint }
$Clients = $mixed; $SkipBuild = $true
Assert ((Invoke-LanDeploy) -eq 0) 'unchecked invalid row does not fail selected deployment'
Assert ($script:installed.Count -eq 1 -and $script:installed[0] -eq '192.168.0.31:37124') 'only checked device receives deployment'

# Run the real Bash launcher against a tiny fake make.sh, without touching game sources.
$gitBash = Join-Path $env:ProgramFiles 'Git/bin/bash.exe'
if (Test-Path -LiteralPath $gitBash) {
    $shellWork = Join-Path $work 'shell integration'
    New-Item -ItemType Directory -Path (Join-Path $shellWork 'tools'),(Join-Path $shellWork 'android') | Out-Null
    $launcher = Join-Path $shellWork 'tools/build_android_lan.sh'
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'build_android_lan.sh') -Destination $launcher
    $fakeMake = @'
#!/usr/bin/env bash
printf '%s\n' "$BUILD_TYPE" > result.txt
'@
    [IO.File]::WriteAllText((Join-Path $shellWork 'android/make.sh'), $fakeMake.Replace("`r`n", "`n"), [Text.UTF8Encoding]::new($false))
    foreach ($mode in @('Release', 'Debug')) {
        & $gitBash --login -i $launcher.Replace('\','/') $mode
        Assert ($LASTEXITCODE -eq 0) "real Bash launcher succeeds for $mode"
        Assert (([IO.File]::ReadAllText((Join-Path $shellWork 'android/result.txt'))).Trim() -eq $mode) "make.sh runs in android/ with BUILD_TYPE=$mode, including paths with spaces"
    }
}
Write-Host 'PASS: LAN filtering, XLSX/build selection, Bash/make.sh launcher, fresh APK checks, install -r -g, failure isolation, plan, and selected-only deployment.' -ForegroundColor Green
