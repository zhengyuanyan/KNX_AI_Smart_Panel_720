<#
.SYNOPSIS
Regenerates the full-coverage LVGL .bin fonts stored in resources/fs/fonts.

.DESCRIPTION
Rasterises Noto Sans SC Regular (plus one DejaVu Sans glyph, U+2252, which Noto
Sans SC does not contain) into three LVGL binary fonts:

    ui_font_16.bin  16 px, 2 bpp
    ui_font_20.bin  20 px, 4 bpp
    ui_font_28.bin  28 px, 2 bpp

Each file covers 23,205 code points, i.e. ASCII, Latin/Greek/Cyrillic, common
symbols, CJK punctuation/kana and the whole CJK Unified Ideographs block
(GB2312 and GBK are 100 % covered). The three files together use 8,034,216 bytes
of the 16 MB W25Q128 font volume.

.PARAMETER WorkDir
Directory that contains NotoSansSC-Regular.otf and DejaVuSans.ttf. lv_font_conv
is installed there with npm when node_modules/lv_font_conv is missing.

.PARAMETER OutputDir
Target directory, defaults to resources/fs/fonts of the project.

.EXAMPLE
powershell tools/gen_fonts.ps1 -WorkDir C:\fonts
#>
param(
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [string]$OutputDir = ''
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrEmpty($OutputDir)) {
    $OutputDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'resources\fs\fonts'
}

if (-not (Test-Path (Join-Path $WorkDir 'NotoSansSC-Regular.otf'))) {
    throw "NotoSansSC-Regular.otf not found in $WorkDir"
}
if (-not (Test-Path (Join-Path $WorkDir 'DejaVuSans.ttf'))) {
    throw "DejaVuSans.ttf not found in $WorkDir"
}
if (-not (Test-Path (Join-Path $WorkDir 'node_modules\lv_font_conv'))) {
    Write-Host 'Installing lv_font_conv...'
    Push-Location $WorkDir
    & npm install --no-save lv_font_conv@1.5.3
    Pop-Location
}

$ranges = @(
    '0x20-0x7E', '0xA0-0xFF', '0x100-0x17F', '0x180-0x2FF', '0x370-0x3FF', '0x400-0x4FF',
    '0x2000-0x206F', '0x20A0-0x20CF', '0x2100-0x214F', '0x2150-0x218F', '0x2190-0x21FF',
    '0x2200-0x22FF', '0x2300-0x23FF', '0x2460-0x24FF', '0x2500-0x257F', '0x2580-0x259F',
    '0x25A0-0x25FF', '0x2600-0x26FF', '0x2700-0x27BF', '0x3000-0x303F', '0x3040-0x309F',
    '0x30A0-0x30FF', '0x3100-0x312F', '0x3200-0x32FF', '0x3300-0x33FF', '0x4E00-0x9FFF',
    '0xF900-0xFAFF', '0xFE30-0xFE4F', '0xFE50-0xFE6F', '0xFF00-0xFFEF'
)

# size / bpp pairs; keep in sync with ui_theme.c (FONT_PATH_SMALL/BODY/TITLE).
$variants = @(@(16, 2), @(20, 4), @(28, 2))

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
Push-Location $WorkDir
try {
    foreach ($variant in $variants) {
        $size = $variant[0]
        $bpp = $variant[1]
        $out = Join-Path $OutputDir "ui_font_$size.bin"
        $args = @('lv_font_conv', '--font', 'NotoSansSC-Regular.otf')
        foreach ($range in $ranges) {
            $args += @('-r', $range)
        }
        $args += @('--font', 'DejaVuSans.ttf', '-r', '0x2252')
        $args += @('--size', "$size", '--bpp', "$bpp", '--format', 'bin', '--no-kerning', '-o', $out)
        & npx @args
        if ($LASTEXITCODE -ne 0) {
            throw "lv_font_conv failed for ${size}px/${bpp}bpp"
        }
        Write-Host ("ui_font_$size.bin: $size px, $bpp bpp, $((Get-Item $out).Length) bytes")
    }
} finally {
    Pop-Location
}
