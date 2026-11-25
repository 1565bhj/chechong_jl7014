#Requires -Version 5.1
# Build from the linked ELF and the preprocessed isd_config.ini (Windows Make / Code::Blocks).
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$toolsDir = (Resolve-Path "$PSScriptRoot\..\..").Path
$outputRoot = [IO.Directory]::CreateDirectory("$toolsDir\..\..\..\objs").FullName
$name = 'xianchong-{0:yyyyMMdd-HHmmss}-{1}' -f (Get-Date), [guid]::NewGuid().ToString('N').Substring(0, 8)
$staging = [IO.Directory]::CreateDirectory((Join-Path $outputRoot "$name.partial")).FullName
$output = Join-Path $outputRoot $name
$elf = Join-Path $toolsDir 'sdk.elf'
$objdump = 'C:\JL\pi32\bin\llvm-objdump.exe'
$objcopy = 'C:\JL\pi32\bin\llvm-objcopy.exe'

Push-Location -LiteralPath $staging
try {
    $headers = & $objdump -section-headers $elf
    if ($LASTEXITCODE) { throw "Could not inspect $elf" }
    $sizes = @{}
    foreach ($line in $headers) {
        if ($line -match '^\s*\d+\s+(\.\S+)\s+([0-9a-fA-F]+)\s') {
            $sizes[$Matches[1]] = [Convert]::ToInt64($Matches[2], 16)
        }
    }
    if (-not $sizes['.text']) { throw 'The ELF has no application text.' }

    # Flash load order from the BR28 linker script. Sections disabled in this image have no payload.
    $sections = '.text', '.data', '.moveable_slot', '.data_code', '.overlay_aec', '.overlay_aac',
                '.overlay_demo0', '.overlay_demo1', '.overlay_aptx', '.common', '.ps_ram_data_code'
    $app = [IO.File]::Create((Join-Path $staging 'app.bin'))
    try {
        foreach ($section in $sections) {
            if (-not $sizes[$section]) { continue }
            & $objcopy -O binary -j $section $elf section.bin
            if ($LASTEXITCODE) { throw "Could not extract $section" }
            $bytes = [IO.File]::ReadAllBytes((Join-Path $staging 'section.bin'))
            if ($bytes.Length -ne $sizes[$section]) { throw "Unexpected byte count for $section" }
            $app.Write($bytes, 0, $bytes.Length)
            Remove-Item -LiteralPath section.bin
        }
    } finally {
        $app.Dispose()
    }

    foreach ($file in 'isd_download.exe','isd_config.ini','uboot.boot','cfg_tool.bin','p11_code.bin',
                      'tone.cfg','flash_params.bin','default.key','user_api.bin','ota.bin') {
        Copy-Item -LiteralPath (Join-Path $toolsDir $file) -Destination $staging
    }
    Copy-Item -LiteralPath "$toolsDir\br28_loader_ftlv1.bin" -Destination br28loader.bin
    Copy-Item -LiteralPath "$toolsDir\effect_file\music_base.bin" -Destination eq_cfg_hw.bin

    $config = Get-Content -LiteralPath "$toolsDir\json.txt" -Raw -Encoding UTF8 | ConvertFrom-Json
    $config.items = @($config.items | Where-Object { $_.name -notin 'pilot_lamp_io','reset_io' })
    ($config.items | Where-Object name -eq 'power_io').data = 'PC00_1'
    [IO.File]::WriteAllText((Join-Path $staging 'json.txt'), ($config | ConvertTo-Json -Depth 8))
    & "$toolsDir\json_to_res.exe" json.txt
    if ($LASTEXITCODE -or -not (Get-Item config.dat).Length) { throw 'Could not create config.dat' }
    Remove-Item -LiteralPath json.txt

    $flashArgs = @('-tonorflash','-dev','br28','-boot','0x120000','-div8','-wait','300',
                   '-uboot','uboot.boot','-app','app.bin','cfg_tool.bin',
                   '-res','p11_code.bin','config.dat','tone.cfg','eq_cfg_hw.bin',
                   '-flash-params','flash_params.bin','-uboot_compress','-key','default.key',
                   '-ex_api_bin','user_api.bin')
    & .\isd_download.exe -package-only @flashArgs
    if ($LASTEXITCODE -or -not (Get-Item jl_isd.fw).Length) { throw 'Offline firmware packaging failed.' }

    # Only the separate, operator-invoked command performs a USB download.
    $flashCmd = '@echo off', 'setlocal', 'cd /d "%~dp0" || exit /b 1',
                ('.\isd_download.exe ' + ($flashArgs -join ' ')), 'exit /b %errorlevel%'
    [IO.File]::WriteAllLines((Join-Path $staging 'flash.cmd'), [string[]]$flashCmd, [Text.Encoding]::ASCII)
} finally {
    Pop-Location
}

[IO.Directory]::Move($staging, $output)
Write-Host "Xianchong firmware: $output\jl_isd.fw"
Write-Host "Manual USB programming: $output\flash.cmd"
