<#
    Build wrapper for KNX_Smart_Panel_720.xml (OpenKNX 智慧屏)

    - Computes a content hash of the XML ignoring the auto-generated version data
      (ApplicationVersion, ReplacesVersions, RegistrationNumber, the version segment
      of the AD04-<ver>-0000 IDs and the OpenKNX InlineData="0000AD04<ver>00" load procedure value).
    - On the first run the build state is initialised with the current version.
    - If the content changed since the last build:
        * ApplicationVersion is incremented by one,
        * the previous version is added to ReplacesVersions,
        * all AD04-<ver>-0000 IDs and InlineData="0000AD04<ver>00" are moved to the new version,
        * the Hardware2Program RegistrationNumber is updated to 0001/<hw><app>,
      so ETS recognises the file as an update.
    - Validates Baggages, TypePicture references and Icons.zip entries.
    - Runs OpenKNXproducer create on a prepared copy for full validation and header (.h)
      generation, then OpenKNXproducer knxprod on the real XML together with the
      Baggages directory to build the final knxprod package.
    - Re-signs the generated knxprod with the ETS XmlSigning assembly and verifies the
      M-00FA.signature, because OpenKNXproducer's knxprod verb can leave an invalid
      signature when baggage files are present (ETS would reject the import with
      "project file has no valid signature").

    - Regenerates the firmware device model from the XML (tools\gen_device_model.py):
      rooms (function pages), devices (KNX channels / internal sensor) and their
      fields bound to the KNX group object numbers and DPTs of the application
      (components\device_model\device_model_xml.c / include\device_model_xml.h).

    Note on the validation copy:
      * Baggages/IconFile/Icon/TypePicture are removed/replaced because OpenKNXproducer
        create deletes <xml>.baggages before checking Baggage-File-Existence and cannot
        evaluate TypePicture-only parameter types without baggage files.
      * Module ComObjects use KNX module-relative numbering (Number 0..n-1 + BaseNumber),
        while OpenKNXproducer's ComObject-Number-Uniqueness check expects globally unique
        numbers. The validation copy therefore renumbers module ComObjects (BaseNumber set)
        starting at 5000; the real XML and the knxprod package keep the KNX module-relative
        numbering required by ETS.

    Usage:  .\build.ps1 [-NoBuild]
#>
param(
    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'

$dir         = Split-Path -Parent $MyInvocation.MyCommand.Path
$baseName    = 'KNX_Smart_Panel_720'
$xmlName     = "$baseName.xml"
$xmlPath     = Join-Path $dir $xmlName
$hPath       = Join-Path $dir "$baseName.h"
$packagePath = Join-Path $dir "$baseName.knxprod"
$statePath   = Join-Path $dir '.build-state.json'
$baggageDir  = Join-Path $dir 'Baggages'
$utf8        = New-Object System.Text.UTF8Encoding($false)

$producer = $env:OPENKNXPRODUCER
if (-not $producer) { $producer = Join-Path $env:USERPROFILE 'bin\OpenKNXproducer.exe' }
if (-not (Test-Path $producer)) { $producer = 'OpenKNXproducer.exe' }

if (-not (Test-Path $xmlPath)) {
    Write-Host "xml file not found: $xmlPath" -ForegroundColor Red
    exit 1
}

function Get-NormalizedXml([string]$xml) {
    $n = [regex]::Replace($xml, '(<ApplicationProgram\b[^>]*\bApplicationVersion=")\d+(")', '$1#${2}')
    $n = [regex]::Replace($n, '(<ApplicationProgram\b[^>]*\bReplacesVersions=")[^"]*(")', '$1#${2}')
    $n = [regex]::Replace($n, '\s+ReplacesVersions="[^"]*"', '')
    $n = [regex]::Replace($n, '(<RegistrationInfo\b[^>]*\bRegistrationNumber=")[^"]*(")', '$1#${2}')
    $n = [regex]::Replace($n, 'AD04-[0-9A-Fa-f]{2}-0000', 'AD04-##-0000')
    $n = [regex]::Replace($n, 'InlineData="0000AD04[0-9A-Fa-f]{2}00"', 'InlineData="0000AD04##00"')
    $n = [regex]::Replace($n, 'InlineData="AD04[0-9A-Fa-f]{2}"', 'InlineData="AD04##"')
    $n = [regex]::Replace($n, '(\bTargetPath=")[0-9A-Fa-f]{2}[\\/][0-9A-Fa-f]{2}[\\/][0-9A-Fa-f]{2}(")', '${1}##\##\##${2}')
    $n = [regex]::Replace($n, '(M-00FA_BG-[0-9A-Fa-f]{2}(?:\.2F|\.5C)[0-9A-Fa-f]{2}(?:\.2F|\.5C))[0-9A-Fa-f]{2}-', '${1}##-')
    return $n
}

function Get-ContentHash([string]$xml) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $bytes = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes((Get-NormalizedXml $xml)))
    return ([BitConverter]::ToString($bytes) -replace '-', '')
}

function Assert-Baggages([string]$xml) {
    $baggageAttrs = @([regex]::Matches($xml, '<Baggage\b([^>]*)>') | ForEach-Object { $_.Groups[1].Value })
    $baggageIds = @()
    $baggageByName = @{}
    foreach ($b in $baggageAttrs) {
        $idm = [regex]::Match($b, '\bId="([^"]+)"')
        $nm = [regex]::Match($b, '\bName="([^"]+)"')
        if ($idm.Success) { $baggageIds += $idm.Groups[1].Value }
        if ($nm.Success) {
            $file = Join-Path $baggageDir $nm.Groups[1].Value
            if (-not (Test-Path $file)) {
                throw "Baggage file not found: $file"
            }
            if ($idm.Success) { $baggageByName[$idm.Groups[1].Value] = $nm.Groups[1].Value }
        }
    }
    foreach ($tp in [regex]::Matches($xml, '<TypePicture\b[^>]*\bRefId="([^"]+)"')) {
        $rid = $tp.Groups[1].Value
        if ($baggageIds -notcontains $rid) {
            throw "TypePicture RefId '$rid' is not declared in <Baggages>"
        }
    }
    $iconFileMatch = [regex]::Match($xml, '<ApplicationProgram\b[^>]*\bIconFile="([^"]+)"')
    $iconNames = @([regex]::Matches($xml, '\bIcon="([^"]+)"') | ForEach-Object { $_.Groups[1].Value } | Where-Object { $_ -ne '' } | Sort-Object -Unique)
    if ($iconFileMatch.Success) {
        $iconId = $iconFileMatch.Groups[1].Value
        if ($baggageIds -notcontains $iconId) {
            throw "IconFile baggage '$iconId' is not declared in <Baggages>"
        }
        $archiveName = $baggageByName[$iconId]
        $archive = Join-Path $baggageDir $archiveName
        if (-not (Test-Path $archive)) { throw "Icon archive not found: $archive" }
        if ($iconNames.Count -gt 0) {
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $zip = [System.IO.Compression.ZipFile]::OpenRead($archive)
            try {
                $entries = @{}
                foreach ($e in $zip.Entries) { $entries[$e.FullName] = $true }
                foreach ($icon in $iconNames) {
                    $png = "$icon.png"
                    if (-not $entries.ContainsKey($png)) {
                        throw "Icon '$icon' referenced by the XML is missing from $archiveName (expected '$png')"
                    }
                }
            } finally {
                $zip.Dispose()
            }
        }
    }
}

function Copy-BaggagesForPackage([string]$xml, [string]$sourceDir, [string]$destDir) {
    $bagNodes = [regex]::Matches($xml, '<Baggage\b([^>]*)>')
    if ($bagNodes.Count -eq 0) { throw 'No <Baggage> declarations found in XML' }
    foreach ($bag in $bagNodes) {
        $attrs = $bag.Groups[1].Value
        $nmMatch = [regex]::Match($attrs, '\bName="([^"]+)"')
        $tpMatch = [regex]::Match($attrs, '\bTargetPath="([^"]*)"')
        if (-not $nmMatch.Success) { throw 'Baggage Name attribute not found' }
        $name = $nmMatch.Groups[1].Value
        $targetRel = ''
        if ($tpMatch.Success) { $targetRel = ($tpMatch.Groups[1].Value -replace '[\\/]+', '\').Trim('\') }
        $sourceFile = $null
        $flat = Join-Path $sourceDir $name
        if (Test-Path -LiteralPath $flat -PathType Leaf) {
            $sourceFile = $flat
        } elseif ($targetRel) {
            $nested = Join-Path (Join-Path $sourceDir $targetRel) $name
            if (Test-Path -LiteralPath $nested -PathType Leaf) { $sourceFile = $nested }
        }
        if (-not $sourceFile) { throw "Baggage source file not found: $name" }
        if ($targetRel) {
            $dest = Join-Path (Join-Path $destDir $targetRel) $name
        } else {
            $dest = Join-Path $destDir $name
        }
        $dir = Split-Path -Parent $dest
        if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $sourceFile -Destination $dest -Force
    }
}

function Get-ValidationXml([string]$xml) {
    $s = [regex]::Replace($xml, '(?s)\s*<Baggages>.*?</Baggages>', '')
    $s = [regex]::Replace($s, '\s+IconFile="[^"]*"', '')
    $s = [regex]::Replace($s, '\s+Icon="[^"]*"', '')
    $s = [regex]::Replace($s, '(?s)<TypePicture\b[^>]*/>|<TypePicture\b[^>]*>.*?</TypePicture>', '<TypeText SizeInBit="8"/>')

    $koCounter = @(5000)
    $evaluator = [System.Text.RegularExpressions.MatchEvaluator] {
        param($m)
        $tag = $m.Value
        if ($tag -notmatch 'BaseNumber="') { return $tag }
        $n = $koCounter[0]
        $koCounter[0] = $n + 1
        return ($tag -replace '\bNumber="\d+"', "Number=`"$n`"")
    }
    $s = [regex]::Replace($s, '<ComObject\b[^>]*>', $evaluator)
    return $s
}

function Find-EtsPath {
    $candidates = @()
    if ($env:OPENKNXPRODUCER_ETS) { $candidates += $env:OPENKNXPRODUCER_ETS }
    $candidates += @(
        'C:\Program Files (x86)\ETS6',
        'C:\Program Files\ETS6',
        'C:\Program Files (x86)\ETS5',
        'C:\Program Files\ETS5'
    )
    if ($producer -and (Test-Path $producer)) {
        $binDir = Split-Path -Parent $producer
        if ($binDir) { $candidates += $binDir }
    }
    $cvDir = Join-Path $env:USERPROFILE 'bin\CV'
    if (Test-Path $cvDir) {
        $candidates += @(Get-ChildItem $cvDir -Directory | Sort-Object Name -Descending | ForEach-Object { $_.FullName })
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c 'Knx.Ets.XmlSigning.dll'))) { return $c }
    }
    throw 'ETS installation with Knx.Ets.XmlSigning.dll not found (set OPENKNXPRODUCER_ETS to the ETS folder)'
}

function Repair-KnxprodSignature([string]$knxprod, [string]$tempRoot, [string]$etsPath) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $resignDir = Join-Path $tempRoot 'resign'
    if (Test-Path $resignDir) { Remove-Item $resignDir -Recurse -Force }
    [System.IO.Compression.ZipFile]::ExtractToDirectory($knxprod, $resignDir)
    $manuDir = Join-Path $resignDir 'M-00FA'
    if (-not (Test-Path $manuDir)) { throw "Cannot find M-00FA folder in knxprod: $knxprod" }

    $asm = [Reflection.Assembly]::LoadFrom((Join-Path $etsPath 'Knx.Ets.XmlSigning.dll'))
    $signType = $asm.GetType('Knx.Ets.XmlSigning.XmlSigning')
    if (-not $signType) { throw 'Could not load Knx.Ets.XmlSigning.XmlSigning' }
    $signMethod = $signType.GetMethod('SignDirectory', [Reflection.BindingFlags]'NonPublic,Static')
    if (-not $signMethod) { throw 'Could not find ETS XmlSigning.SignDirectory' }
    $signArgs = New-Object object[] 3
    $signArgs[0] = [string]$manuDir
    $signArgs[1] = [bool]$false
    $signArgs[2] = [string[]]@()
    $signMethod.Invoke($null, $signArgs) | Out-Null

    $sigFile = Join-Path $resignDir 'M-00FA.signature'
    if (-not (Test-Path $sigFile)) { throw 'ETS XmlSigning did not create M-00FA.signature' }
    $sigBytes = [System.IO.File]::ReadAllBytes($sigFile)

    $zip = [System.IO.Compression.ZipFile]::Open($knxprod, [System.IO.Compression.ZipArchiveMode]::Update)
    try {
        $entry = $zip.Entries | Where-Object { $_.FullName -match '(^|/)M-00FA\.signature$' } | Select-Object -First 1
        if ($entry) { $entry.Delete() }
        $newEntry = $zip.CreateEntry('M-00FA.signature')
        $stream = $newEntry.Open()
        try { $stream.Write($sigBytes, 0, $sigBytes.Length) } finally { $stream.Close() }
    } finally {
        $zip.Dispose()
    }

    $verifyDir = Join-Path $tempRoot 'verify'
    if (Test-Path $verifyDir) { Remove-Item $verifyDir -Recurse -Force }
    [System.IO.Compression.ZipFile]::ExtractToDirectory($knxprod, $verifyDir)
    $dirType = $asm.GetType('Knx.Ets.XmlSigning.DirectorySigner')
    if (-not $dirType) { throw 'Could not load Knx.Ets.XmlSigning.DirectorySigner' }
    $verifyMethod = $dirType.GetMethod('VerifyDirectorySignature', [Reflection.BindingFlags]'Public,NonPublic,Static')
    if (-not $verifyMethod) { throw 'Could not find ETS DirectorySigner.VerifyDirectorySignature' }
    $verifyArgs = New-Object object[] 3
    $verifyArgs[0] = [string](Join-Path $verifyDir 'M-00FA')
    $verifyArgs[1] = [bool]$false
    $verifyArgs[2] = $null
    $verifyResult = $verifyMethod.Invoke($null, $verifyArgs)
    if ("$verifyResult" -ne 'SignatureFoundAndValid') {
        throw "Knxprod signature verification failed: $verifyResult"
    }
}

$text = [System.IO.File]::ReadAllText($xmlPath, [System.Text.Encoding]::UTF8)
$hash = Get-ContentHash $text

$state = $null
if (Test-Path $statePath) {
    try { $state = Get-Content $statePath -Raw | ConvertFrom-Json } catch { }
}

if (-not $state) {
    $am0 = [regex]::Match($text, '<ApplicationProgram\b[^>]*\bApplicationVersion="(\d+)"')
    if (-not $am0.Success) { throw 'ApplicationVersion attribute not found' }
    $ver0 = [int]$am0.Groups[1].Value
    $stateObj = [ordered]@{
        contentHash = $hash
        version     = $ver0
        updatedAt   = (Get-Date).ToString('o')
    }
    [System.IO.File]::WriteAllText($statePath, ($stateObj | ConvertTo-Json), $utf8)
    Write-Host "Initialized build state (ApplicationVersion $ver0)"
} elseif ($state.contentHash -ne $hash) {
    $m = [regex]::Match($text, '<ApplicationProgram\b[^>]*>')
    if (-not $m.Success) { throw 'ApplicationProgram element not found' }
    $tag = $m.Value

    $vm = [regex]::Match($tag, '\bApplicationVersion="(\d+)"')
    if (-not $vm.Success) { throw 'ApplicationVersion attribute not found' }
    $oldVer = [int]$vm.Groups[1].Value
    $newVer = $oldVer + 1
    if ($newVer -gt 255) { throw "ApplicationVersion overflow: $newVer" }
    $newHex = '{0:X2}' -f $newVer

    $cm = [regex]::Match($tag, '\bReplacesVersions="([^"]*)"')
    $replList = @()
    if ($cm.Success -and $cm.Groups[1].Value.Trim() -ne '') {
        $replList = @($cm.Groups[1].Value.Trim() -split '\s+' | Where-Object { $_ -ne '' -and $_ -ne '0' })
    }
    $replList = @($replList + $oldVer | Sort-Object -Unique)
    $repl = ($replList -join ' ')

    $newTag = [regex]::Replace($tag, '\bApplicationVersion="\d+"', "ApplicationVersion=`"$newVer`"")
    if ($cm.Success) {
        $newTag = [regex]::Replace($newTag, '\bReplacesVersions="[^"]*"', "ReplacesVersions=`"$repl`"")
    } else {
        $newTag = $newTag.Substring(0, $newTag.Length - 1).TrimEnd() + " ReplacesVersions=`"$repl`">"
    }
    $text = $text.Substring(0, $m.Index) + $newTag + $text.Substring($m.Index + $m.Length)

    $idCount = ([regex]::Matches($text, 'AD04-[0-9A-Fa-f]{2}-0000')).Count
    if ($idCount -eq 0) { throw 'No AD04-<ver>-0000 application IDs found to update' }
    $text = [regex]::Replace($text, 'AD04-[0-9A-Fa-f]{2}-0000', "AD04-$newHex-0000")
    $text = [regex]::Replace($text, 'InlineData="0000AD04[0-9A-Fa-f]{2}00"', "InlineData=`"0000AD04${newHex}00`"")
    $text = [regex]::Replace($text, 'InlineData="AD04[0-9A-Fa-f]{2}"', "InlineData=`"AD04$newHex`"")

    $nm = [regex]::Match($tag, '\bApplicationNumber="(\d+)"')
    if (-not $nm.Success) { throw 'ApplicationNumber attribute not found' }
    $appNumHex = '{0:X4}' -f [int]$nm.Groups[1].Value
    $highByte = $appNumHex.Substring(0, 2)
    $lowByte = $appNumHex.Substring(2, 2)
    $targetPattern = '(?i)(\bTargetPath=")' + $highByte + '[\\/]' + $lowByte + '[\\/][0-9A-Fa-f]{2}(")'
    $text = [regex]::Replace($text, $targetPattern, "`${1}$highByte\$lowByte\$newHex`${2}")
    $bagIdPattern = '(?i)(M-00FA_BG-' + $highByte + '(?:\.2F|\.5C)' + $lowByte + '(?:\.2F|\.5C))[0-9A-Fa-f]{2}-'
    $text = [regex]::Replace($text, $bagIdPattern, "`${1}$newHex-")

    $hm = [regex]::Match($text, '<Hardware\b[^>]*\bVersionNumber="(\d+)"')
    if (-not $hm.Success) { throw 'Hardware VersionNumber attribute not found' }
    $hwVer = $hm.Groups[1].Value
    $regNum = "0001/$hwVer$newVer"
    if (-not [regex]::IsMatch($text, '<RegistrationInfo\b[^>]*\bRegistrationNumber="[^"]*"')) {
        throw 'RegistrationInfo RegistrationNumber attribute not found'
    }
    $text = [regex]::Replace($text, '(<RegistrationInfo\b[^>]*\bRegistrationNumber=")[^"]*(")', "`${1}$regNum`${2}")

    [System.IO.File]::WriteAllText($xmlPath, $text, $utf8)

    $hash = Get-ContentHash $text
    $stateObj = [ordered]@{
        contentHash = $hash
        version     = $newVer
        updatedAt   = (Get-Date).ToString('o')
    }
    [System.IO.File]::WriteAllText($statePath, ($stateObj | ConvertTo-Json), $utf8)
    Write-Host "XML changed: ApplicationVersion $oldVer -> $newVer (AD04-$newHex), ReplacesVersions=`"$repl`", RegistrationNumber=$regNum" -ForegroundColor Yellow
} else {
    Write-Host "XML unchanged since last build (ApplicationVersion $($state.version))"
}

$am = [regex]::Match($text, '<ApplicationProgram\b[^>]*\bApplicationVersion="(\d+)"')
if (-not $am.Success) { throw 'ApplicationVersion attribute not found' }
$currentVer = [int]$am.Groups[1].Value
$verHex = '{0:X2}' -f $currentVer

$prefixes = @([regex]::Matches($text, 'AD04-([0-9A-Fa-f]{2})-') | ForEach-Object { $_.Groups[1].Value.ToUpper() } | Sort-Object -Unique)
$mismatch = @($prefixes | Where-Object { $_ -ne $verHex })
if ($mismatch.Count -gt 0) {
    throw ("Application ID version prefix mismatch: found AD04-" + ($mismatch -join ', AD04-') + " but ApplicationVersion=$currentVer requires AD04-$verHex")
}
foreach ($im in [regex]::Matches($text, 'InlineData="(?:0000)?AD04([0-9A-Fa-f]{2})(?:00)?"')) {
    if ($im.Groups[1].Value.ToUpper() -ne $verHex) {
        throw "InlineData application version 'AD04$($im.Groups[1].Value)' does not match ApplicationVersion=$currentVer (AD04$verHex)"
    }
}

$anm = [regex]::Match($text, '<ApplicationProgram\b[^>]*\bApplicationNumber="(\d+)"')
if (-not $anm.Success) { throw 'ApplicationNumber attribute not found' }
$appNumHex = '{0:X4}' -f [int]$anm.Groups[1].Value
$expectedBagPath = $appNumHex.Substring(0, 2) + '\' + $appNumHex.Substring(2, 2) + '\' + $verHex
$bagPaths = @([regex]::Matches($text, '<Baggage\b[^>]*\bTargetPath="([^"]*)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
foreach ($bp in $bagPaths) {
    if ($bp -ne $expectedBagPath) {
        throw "Baggage TargetPath '$bp' does not match expected '$expectedBagPath'"
    }
}

Assert-Baggages $text

if ($NoBuild) { exit 0 }

$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("knx_build_" + [Guid]::NewGuid().ToString('N'))
$checkDir = Join-Path $tempRoot 'check'
$packDir  = Join-Path $tempRoot 'pack'
New-Item -ItemType Directory -Force $checkDir | Out-Null
New-Item -ItemType Directory -Force $packDir | Out-Null

try {
    # 1) validation and header generation on the prepared copy
    $checkXml = Join-Path $checkDir $xmlName
    $tmpHeader = Join-Path $checkDir 'header.h'
    $checkPkg = Join-Path $checkDir 'check.knxprod'
    [System.IO.File]::WriteAllText($checkXml, (Get-ValidationXml $text), $utf8)

    & $producer create --NoXsd --NoRenumber "--HeaderFileName=$tmpHeader" "--Output=$checkPkg" $checkXml
    if ($LASTEXITCODE -ne 0) { throw "OpenKNXproducer create failed with exit code $LASTEXITCODE" }
    if (-not (Test-Path $tmpHeader)) { throw 'Header file (.h) was not generated' }
    if (-not (Test-Path $checkPkg)) { throw 'Validation knxprod was not generated' }

    # 2) final knxprod package with baggages/icons
    $packXml = Join-Path $packDir $xmlName
    $packBaggages = Join-Path $packDir "$baseName.baggages"
    New-Item -ItemType Directory -Force $packBaggages | Out-Null
    [System.IO.File]::WriteAllText($packXml, $text, $utf8)
    if (Test-Path $baggageDir) {
        Copy-BaggagesForPackage $text $baggageDir $packBaggages
    }
    $packOut = Join-Path $packDir "$baseName.knxprod"
    & $producer knxprod --NoXsd "--Output=$packOut" $packXml
    if ($LASTEXITCODE -ne 0) { throw "OpenKNXproducer knxprod failed with exit code $LASTEXITCODE" }
    if (-not (Test-Path $packOut)) { throw 'Final knxprod was not generated' }

    # 2b) repair and verify the knxprod signature with ETS XmlSigning
    $etsPath = Find-EtsPath
    Repair-KnxprodSignature $packOut $tempRoot $etsPath

    # 3) verify package contents before publishing
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($packOut)
    try {
        $names = @($zip.Entries | ForEach-Object { $_.FullName -replace '\\', '/' })
    } finally {
        $zip.Dispose()
    }
    $appEntries = @($names | Where-Object { $_ -match "_A-AD04-$verHex-[0-9A-F]{4}\.xml$" })
    if ($appEntries.Count -ne 1) {
        throw "Knxprod must contain exactly one AD04-$verHex application XML (found: $($appEntries -join ', '))"
    }
    if (-not ($names -match 'Baggages\.xml$')) { throw 'Knxprod is missing Baggages.xml' }
    foreach ($bag in [regex]::Matches($text, '<Baggage\b([^>]*)>')) {
        $attrs = $bag.Groups[1].Value
        $nmMatch = [regex]::Match($attrs, '\bName="([^"]+)"')
        $tpMatch = [regex]::Match($attrs, '\bTargetPath="([^"]*)"')
        if (-not $nmMatch.Success) { throw 'Baggage Name attribute not found' }
        $nm = $nmMatch.Groups[1].Value
        $tp = ''
        if ($tpMatch.Success) { $tp = ($tpMatch.Groups[1].Value -replace '[\\/]+', '/').Trim('/') }
        if ($tp) { $expect = "M-00FA/Baggages/$tp/$nm" } else { $expect = "M-00FA/Baggages/$nm" }
        if ($names -notcontains $expect) {
            throw "Knxprod is missing baggage file $expect"
        }
    }

    Copy-Item $tmpHeader $hPath -Force
    Copy-Item $packOut $packagePath -Force

    # 4) regenerate the panel device model (rooms / devices / fields / group object bindings)
    $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
    if ($pythonCmd) {
        & $pythonCmd.Source (Join-Path $dir 'tools\gen_device_model.py') --xml $xmlPath
        if ($LASTEXITCODE -ne 0) { throw "gen_device_model.py failed with exit code $LASTEXITCODE" }
        Write-Host 'Device model regenerated: components\device_model\device_model_xml.c/.h' -ForegroundColor Green
    } else {
        Write-Host 'python not found - components\device_model\device_model_xml.c/.h were not regenerated' -ForegroundColor Yellow
    }

    Write-Host "Build succeeded: ApplicationVersion=$currentVer (AD04-$verHex), header=$hPath, package=$packagePath" -ForegroundColor Green
} finally {
    if (Test-Path $tempRoot) { Remove-Item $tempRoot -Recurse -Force -ErrorAction SilentlyContinue }
}