# Activate the ESP-IDF v6.1.1 environment for this project.
# Usage (PowerShell):
#   .\idf_env.ps1        # direct run also keeps idf.py available in this session
#   . .\idf_env.ps1      # dot-source
#   .\idf_env.ps1 -IdfPath 'E:\Espressif\esp-idf-v6.1.1'
# Then:
#   idf.py menuconfig
#   idf.py build

param(
    [string]$IdfPath = $(if ($env:KNX_PANEL_IDF_PATH) { $env:KNX_PANEL_IDF_PATH } else { 'E:\Espressif\esp-idf-v6.1.1' }),
    [string]$IdfToolsPath = $(if ($env:KNX_PANEL_IDF_TOOLS_PATH) { $env:KNX_PANEL_IDF_TOOLS_PATH } else { 'E:\Espressif\tools' })
)

$ErrorActionPreference = 'Stop'

$env:IDF_PATH = $IdfPath
$env:IDF_TOOLS_PATH = $IdfToolsPath
$env:PYTHONUTF8 = '1'
# managed_components/esp_claw is put there by tools/fetch_esp_claw.py (ESP-Claw
# is third-party, managed_components is not versioned); the component manager
# only warns about such unknown directories, this silences that warning.
$env:IDF_COMPONENT_SUPPRESS_UNKNOWN_FILE_WARNINGS = '1'
if ($env:IDF_DEACTIVATE_FILE_PATH -and (Test-Path $env:IDF_DEACTIVATE_FILE_PATH)) {
    Remove-Item $env:IDF_DEACTIVATE_FILE_PATH -Force -ErrorAction SilentlyContinue
}

$exportScript = Join-Path $env:IDF_PATH 'export.ps1'
if (-not (Test-Path $exportScript)) {
    throw "ESP-IDF export script not found: $exportScript"
}
if (-not (Test-Path $env:IDF_TOOLS_PATH)) {
    throw "IDF_TOOLS_PATH not found: $($env:IDF_TOOLS_PATH)"
}

. $exportScript

# export.ps1 defines idf.py in the current script scope. Promote it to the
# global scope so it stays available even when this script is run directly
# instead of being dot-sourced.
$idfCommand = Get-Command idf.py -CommandType Function -ErrorAction SilentlyContinue
if ($idfCommand) {
    Set-Item -Path 'Function:\global:idf.py' -Value $idfCommand.ScriptBlock
}

Write-Host ''
Write-Host 'ESP-IDF environment is ready for KNX_AI_Smart_Panel_720'
Write-Host "  IDF_PATH       = $env:IDF_PATH"
Write-Host "  IDF_TOOLS_PATH = $env:IDF_TOOLS_PATH"
Write-Host "  ESP-IDF        = $env:ESP_IDF_VERSION"
Write-Host 'Run: idf.py menuconfig'
