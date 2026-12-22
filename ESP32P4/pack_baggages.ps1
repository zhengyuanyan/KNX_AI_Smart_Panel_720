<#
    pack_baggages.ps1

    Packages the Baggages declared in KNX_Smart_Panel_720.xml into standalone
    Baggages packages that can be added to the ETS directory.

    Output (default: .\dist\baggages):
      knxprod\                               standard knxprod baggage layout
        M-00FA\Baggages.xml
        M-00FA\Baggages\<TargetPath>\<Name>
      ets\                                   overlay for <EtsPath> (default C:\ProgramData\KNX\ETS6)
        ProductStore\M-00FA\B                merged BGS metadata (keeps existing entries)
        ProductStore\M-00FA\Baggages\<TargetPath>\B<Name>
      common\                                overlay for the ETS shared Baggage directory
        250\<TargetPath>\<Name>              ETS UI preview/icon lookup (manufacturer number 250 = 0x00FA)
                                             copy to C:\Program Files (x86)\Common Files\EIBA sc\Baggage
      KNX_Smart_Panel_720_baggages.zip       zip of knxprod\
      KNX_Smart_Panel_720_baggages_ets.zip   zip of ets\
      KNX_Smart_Panel_720_baggages_common.zip zip of common\

    Notes:
      - Source files are read from the source Baggages directory (flat or TargetPath subfolder).
      - If a declared *.zip baggage is missing but a folder with the same base name exists
        (for example Baggages\DD_Icons\), the folder is packed into the zip automatically.
      - -InstallToEts copies the baggage files into <EtsPath>\ProductStore\M-00FA, merges the
        BGS metadata file "B" and removes stale .ets5hash cache files so ETS reloads them
        after a restart. It also installs the shared Baggage files (elevating via UAC if needed).
      - ETS displays parameter preview images from C:\Program Files (x86)\Common Files\
        EIBA sc\Baggage\<manufacturer number>\<TargetPath>\<Name> (no "B" prefix).
        Use -InstallToCommonBaggage to install only that part.

    Usage:
      .\pack_baggages.ps1
      .\pack_baggages.ps1 -InstallToEts
      .\pack_baggages.ps1 -InstallToCommonBaggage
      .\pack_baggages.ps1 -EtsPath "C:\ProgramData\KNX\ETS6" -OutputDir ".\dist\baggages"
#>
param(
    [string]$XmlPath   = (Join-Path $PSScriptRoot 'KNX_Smart_Panel_720.xml'),
    [string]$SourceDir = (Join-Path $PSScriptRoot 'Baggages'),
    [string]$OutputDir = (Join-Path $PSScriptRoot 'dist\baggages'),
    [string]$EtsPath   = 'C:\ProgramData\KNX\ETS6',
    [string]$CommonBaggageDir = 'C:\Program Files (x86)\Common Files\EIBA sc\Baggage',
    [switch]$InstallToEts,
    [switch]$InstallToCommonBaggage,
    [switch]$NoZip
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression

if (-not (Test-Path -LiteralPath $XmlPath)) { throw "XML file not found: $XmlPath" }
if (-not (Test-Path -LiteralPath $SourceDir)) { throw "Baggages source directory not found: $SourceDir" }

$baseName = [System.IO.Path]::GetFileNameWithoutExtension($XmlPath)
$inv = [System.Globalization.CultureInfo]::InvariantCulture

function Escape-Xml([string]$value) {
    return [System.Security.SecurityElement]::Escape($value)
}

function Get-TargetRel([string]$targetPath) {
    if ([string]::IsNullOrWhiteSpace($targetPath)) { return '' }
    $p = ($targetPath -replace '[\\/]+', '\').Trim('\')
    if ($p -match '(^|\\)\.\.(\\|$)') { throw "Invalid baggage TargetPath: $targetPath" }
    return $p
}

function Join-TargetFile([string]$baseDir, [string]$targetRel, [string]$fileName) {
    if ([string]::IsNullOrEmpty($targetRel)) { return (Join-Path $baseDir $fileName) }
    return (Join-Path (Join-Path $baseDir $targetRel) $fileName)
}

function New-ZipFromFolder([string]$folder, [string]$zipPath) {
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    $zip = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        $root = (Resolve-Path -LiteralPath $folder).Path.TrimEnd('\') + '\'
        foreach ($file in (Get-ChildItem -LiteralPath $folder -Recurse -File)) {
            $rel = ($file.FullName.Substring($root.Length) -replace '\\', '/')
            $entry = $zip.CreateEntry($rel)
            $out = $entry.Open()
            $in = [System.IO.File]::OpenRead($file.FullName)
            try { $in.CopyTo($out) } finally { $in.Close(); $out.Close() }
        }
    } finally {
        $zip.Dispose()
    }
}

function Write-BaggagesXml([string]$path, [string]$manuId, $entries) {
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('<?xml version="1.0" encoding="utf-8"?>' + "`r`n")
    [void]$sb.Append('<KNX xmlns="http://knx.org/xml/project/20">' + "`r`n")
    [void]$sb.Append('  <ManufacturerData>' + "`r`n")
    [void]$sb.Append('    <Manufacturer RefId="' + (Escape-Xml $manuId) + '">' + "`r`n")
    [void]$sb.Append('      <Baggages>' + "`r`n")
    foreach ($e in $entries) {
        [void]$sb.Append('        <Baggage TargetPath="' + (Escape-Xml $e.TargetPathRaw) + '" Name="' + (Escape-Xml $e.Name) + '" Id="' + (Escape-Xml $e.Id) + '">' + "`r`n")
        [void]$sb.Append('          <FileInfo TimeInfo="' + (Escape-Xml $e.TimeInfo) + '"/>' + "`r`n")
        [void]$sb.Append('        </Baggage>' + "`r`n")
    }
    [void]$sb.Append('      </Baggages>' + "`r`n")
    [void]$sb.Append('    </Manufacturer>' + "`r`n")
    [void]$sb.Append('  </ManufacturerData>' + "`r`n")
    [void]$sb.Append('</KNX>' + "`r`n")
    $dir = Split-Path -Parent $path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllText($path, $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
}

function Merge-BgsXml([string]$path, [string]$seedPath, $entries) {
    $doc = New-Object System.Xml.XmlDocument
    if ($seedPath -and (Test-Path -LiteralPath $seedPath)) {
        $doc.Load($seedPath)
    } else {
        $decl = $doc.CreateXmlDeclaration('1.0', 'utf-8', $null)
        [void]$doc.AppendChild($decl)
        $rootNode = $doc.CreateElement('BGS')
        [void]$doc.AppendChild($rootNode)
    }
    $root = $doc.DocumentElement
    foreach ($e in $entries) {
        $remove = @($root.SelectNodes('BG') | Where-Object {
            $_.GetAttribute('Id') -eq $e.Id -or
            ($_.GetAttribute('TargetPath') -eq $e.TargetPathRaw -and $_.GetAttribute('Name') -eq $e.Name)
        })
        foreach ($old in $remove) { [void]$root.RemoveChild($old) }
        $bg = $doc.CreateElement('BG')
        $bg.SetAttribute('TargetPath', $e.TargetPathRaw)
        $bg.SetAttribute('Name', $e.Name)
        $bg.SetAttribute('Id', $e.Id)
        $fi = $doc.CreateElement('FI')
        $fi.SetAttribute('TimeInfo', $e.TimeInfo)
        [void]$bg.AppendChild($fi)
        [void]$root.AppendChild($bg)
    }
    $dir = Split-Path -Parent $path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $settings = New-Object System.Xml.XmlWriterSettings
    $settings.Indent = $true
    $settings.IndentChars = '  '
    $settings.Encoding = New-Object System.Text.UTF8Encoding($true)
    $settings.NewLineChars = "`r`n"
    $writer = [System.Xml.XmlWriter]::Create($path, $settings)
    try { $doc.Save($writer) } finally { $writer.Close() }
}

function Install-CommonBaggageLayer([string]$sourceRoot, [string]$targetRoot) {
    if (-not $targetRoot -or -not (Test-Path -LiteralPath $targetRoot)) {
        throw "Common Baggage directory not found: $targetRoot"
    }
    $needsElevation = $false
    $testFile = Join-Path $targetRoot ('.write_test_' + [Guid]::NewGuid().ToString('N'))
    try {
        [System.IO.File]::WriteAllText($testFile, 'x')
        Remove-Item -LiteralPath $testFile -Force
    } catch {
        $needsElevation = $true
    }
    if (-not $needsElevation) {
        Copy-Item -Path (Join-Path $sourceRoot '*') -Destination $targetRoot -Recurse -Force
        Write-Host "Installed ETS shared Baggages into $targetRoot" -ForegroundColor Green
        return
    }
    $isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($isAdmin) {
        Copy-Item -Path (Join-Path $sourceRoot '*') -Destination $targetRoot -Recurse -Force
        Write-Host "Installed ETS shared Baggages into $targetRoot" -ForegroundColor Green
        return
    }
    Write-Host "Administrator rights are required for $targetRoot - requesting elevation..." -ForegroundColor Yellow
    $srcEsc = $sourceRoot.Replace("'", "''")
    $dstEsc = $targetRoot.Replace("'", "''")
    $cmd = "Copy-Item -Path '$srcEsc\*' -Destination '$dstEsc' -Recurse -Force"
    try {
        $proc = Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -PassThru -WindowStyle Hidden -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', $cmd)
        if ($proc.ExitCode -ne 0) { throw "Elevated copy failed with exit code $($proc.ExitCode)" }
    } catch {
        throw "Could not write to $targetRoot. Run an elevated PowerShell and execute: .\pack_baggages.ps1 -InstallToCommonBaggage"
    }
    Write-Host "Installed ETS shared Baggages into $targetRoot" -ForegroundColor Green
}

# ---- read <Baggages> declarations from the product XML
$xmlDoc = New-Object System.Xml.XmlDocument
$xmlDoc.Load($XmlPath)
$manuNode = $xmlDoc.SelectSingleNode("/*[local-name()='KNX']/*[local-name()='ManufacturerData']/*[local-name()='Manufacturer']")
if (-not $manuNode) { throw "Manufacturer element not found in $XmlPath" }
$manuId = $manuNode.GetAttribute('RefId')
if ([string]::IsNullOrWhiteSpace($manuId)) { throw 'Manufacturer RefId not found in XML' }
$manuHex = ($manuId -replace '^M-', '')
if ($manuHex -notmatch '^[0-9A-Fa-f]{4}$') { throw "Unsupported manufacturer id: $manuId" }
$manuNumber = [Convert]::ToInt32($manuHex, 16).ToString([System.Globalization.CultureInfo]::InvariantCulture)

$bagNodes = @($manuNode.SelectNodes("./*[local-name()='Baggages']/*[local-name()='Baggage']"))
if ($bagNodes.Count -eq 0) { throw "No <Baggage> declarations found in $XmlPath" }

if (Test-Path -LiteralPath $OutputDir) { New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null } else { New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null }
$knxRoot = Join-Path $OutputDir 'knxprod'
$etsRoot = Join-Path $OutputDir 'ets'
$commonRoot = Join-Path $OutputDir 'common'
foreach ($sub in @($knxRoot, $etsRoot, $commonRoot)) {
    if (Test-Path -LiteralPath $sub) { Remove-Item -LiteralPath $sub -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $sub | Out-Null
}

$tmpRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('knx_baggages_' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmpRoot | Out-Null

$entries = @()
try {
    foreach ($node in $bagNodes) {
        $id = $node.GetAttribute('Id')
        $name = $node.GetAttribute('Name')
        $targetRaw = $node.GetAttribute('TargetPath')
        if ([string]::IsNullOrWhiteSpace($id)) { throw 'Baggage Id is empty' }
        if ([string]::IsNullOrWhiteSpace($name)) { throw "Baggage Name is empty for Id '$id'" }
        $targetRel = Get-TargetRel $targetRaw
        $fiNode = $node.SelectSingleNode("./*[local-name()='FileInfo']")
        $timeInfo = if ($fiNode) { $fiNode.GetAttribute('TimeInfo') } else { '' }

        $candidates = @()
        $candidates += (Join-Path $SourceDir $name)
        if ($targetRel) { $candidates += (Join-TargetFile $SourceDir $targetRel $name) }
        $sourceFile = $null
        foreach ($cand in $candidates) {
            if ($cand -and (Test-Path -LiteralPath $cand -PathType Leaf)) { $sourceFile = (Resolve-Path -LiteralPath $cand).Path; break }
        }
        if (-not $sourceFile -and $name -match '\.zip$') {
            $folderName = [System.IO.Path]::GetFileNameWithoutExtension($name)
            $folderCand = @((Join-Path $SourceDir $folderName))
            if ($targetRel) { $folderCand += (Join-TargetFile $SourceDir $targetRel $folderName) }
            foreach ($folder in $folderCand) {
                if ($folder -and (Test-Path -LiteralPath $folder -PathType Container)) {
                    $sourceFile = Join-Path $tmpRoot $name
                    New-ZipFromFolder $folder $sourceFile
                    break
                }
            }
        }
        if (-not $sourceFile) { throw "Baggage source not found for '$name' (Id '$id') in $SourceDir" }
        if ([string]::IsNullOrWhiteSpace($timeInfo)) {
            $timeInfo = (Get-Item -LiteralPath $sourceFile).LastWriteTimeUtc.ToString('yyyy-MM-ddTHH:mm:ss.fffffffZ', $inv)
        }
        $entries += [pscustomobject]@{
            Id            = $id
            Name          = $name
            TargetPathRaw = $targetRaw
            TargetRel     = $targetRel
            TimeInfo      = $timeInfo
            SourceFile    = $sourceFile
        }
    }

    # validate baggage references from the application XML
    $declaredIds = @($entries | ForEach-Object { $_.Id })
    $apNode = $manuNode.SelectSingleNode("./*[local-name()='ApplicationPrograms']/*[local-name()='ApplicationProgram']")
    if ($apNode) {
        $iconFile = $apNode.GetAttribute('IconFile')
        if ($iconFile -and ($declaredIds -notcontains $iconFile)) {
            throw "IconFile '$iconFile' is not declared in <Baggages>"
        }
    }
    foreach ($tp in $xmlDoc.SelectNodes("//*[local-name()='TypePicture'][@RefId]")) {
        $rid = $tp.GetAttribute('RefId')
        if ($declaredIds -notcontains $rid) { throw "TypePicture RefId '$rid' is not declared in <Baggages>" }
    }

    # ---- standard knxprod baggage layout
    $knxManuDir = Join-Path $knxRoot $manuId
    $knxBagDir = Join-Path $knxManuDir 'Baggages'
    New-Item -ItemType Directory -Force -Path $knxBagDir | Out-Null
    Write-BaggagesXml (Join-Path $knxManuDir 'Baggages.xml') $manuId $entries
    foreach ($e in $entries) {
        $dest = Join-TargetFile $knxBagDir $e.TargetRel $e.Name
        $dir = Split-Path -Parent $dest
        if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $e.SourceFile -Destination $dest -Force
    }

    # ---- ETS ProductStore overlay layout
    $etsStoreDir = Join-Path (Join-Path $etsRoot 'ProductStore') $manuId
    $etsBagDir = Join-Path $etsStoreDir 'Baggages'
    New-Item -ItemType Directory -Force -Path $etsBagDir | Out-Null
    foreach ($e in $entries) {
        $dest = Join-TargetFile $etsBagDir $e.TargetRel ('B' + $e.Name)
        $dir = Split-Path -Parent $dest
        if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $e.SourceFile -Destination $dest -Force
    }
    $existingB = Join-Path (Join-Path (Join-Path $EtsPath 'ProductStore') $manuId) 'B'
    Merge-BgsXml (Join-Path $etsStoreDir 'B') $existingB $entries

    # ---- ETS shared Baggage overlay layout (ETS UI icon/preview lookup)
    # ETS reads C:\Program Files (x86)\Common Files\EIBA sc\Baggage\<manuNumber>\<TargetPath>\<Name>
    $commonManuDir = Join-Path $commonRoot $manuNumber
    foreach ($e in $entries) {
        $dest = Join-TargetFile $commonManuDir $e.TargetRel $e.Name
        $dir = Split-Path -Parent $dest
        if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $e.SourceFile -Destination $dest -Force
    }

    # ---- optional install into the ETS directory (ProductStore) and shared Baggage directory
    if ($InstallToEts) {
        if (-not (Test-Path -LiteralPath $EtsPath)) { throw "ETS directory not found: $EtsPath" }
        $storeDir = Join-Path (Join-Path $EtsPath 'ProductStore') $manuId
        $bagDir = Join-Path $storeDir 'Baggages'
        New-Item -ItemType Directory -Force -Path $bagDir | Out-Null
        foreach ($e in $entries) {
            $dest = Join-TargetFile $bagDir $e.TargetRel ('B' + $e.Name)
            $dir = Split-Path -Parent $dest
            if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
            Copy-Item -LiteralPath $e.SourceFile -Destination $dest -Force
            $hashFile = $dest + '.ets5hash'
            if (Test-Path -LiteralPath $hashFile) { Remove-Item -LiteralPath $hashFile -Force }
        }
        $bPath = Join-Path $storeDir 'B'
        Merge-BgsXml $bPath $bPath $entries
        $bHash = $bPath + '.ets5hash'
        if (Test-Path -LiteralPath $bHash) { Remove-Item -LiteralPath $bHash -Force }
        Write-Host "Installed Baggages into $storeDir - restart ETS to reload the catalog/baggages." -ForegroundColor Yellow
        if ($CommonBaggageDir -and (Test-Path -LiteralPath $CommonBaggageDir)) {
            Install-CommonBaggageLayer $commonRoot $CommonBaggageDir
        }
    } elseif ($InstallToCommonBaggage) {
        Install-CommonBaggageLayer $commonRoot $CommonBaggageDir
    }

    # ---- zip outputs
    if (-not $NoZip) {
        $zipKnx = Join-Path $OutputDir ($baseName + '_baggages.zip')
        $zipEts = Join-Path $OutputDir ($baseName + '_baggages_ets.zip')
        $zipCommon = Join-Path $OutputDir ($baseName + '_baggages_common.zip')
        New-ZipFromFolder $knxRoot $zipKnx
        New-ZipFromFolder $etsRoot $zipEts
        New-ZipFromFolder $commonRoot $zipCommon
    }

    Write-Host "Baggages package created: $OutputDir"
    Write-Host "  entries: $($entries.Count)"
    Write-Host "  knxprod layout: $knxRoot"
    Write-Host "  ETS ProductStore overlay: $etsRoot  (copy to $EtsPath)"
    Write-Host "  ETS shared Baggage overlay: $commonRoot  (copy to $CommonBaggageDir)"
    if (-not $NoZip) {
        Write-Host "  zip: $(Join-Path $OutputDir ($baseName + '_baggages.zip'))"
        Write-Host "  zip: $(Join-Path $OutputDir ($baseName + '_baggages_ets.zip'))"
        Write-Host "  zip: $(Join-Path $OutputDir ($baseName + '_baggages_common.zip'))"
    }
} finally {
    if (Test-Path -LiteralPath $tmpRoot) { Remove-Item -LiteralPath $tmpRoot -Recurse -Force }
}