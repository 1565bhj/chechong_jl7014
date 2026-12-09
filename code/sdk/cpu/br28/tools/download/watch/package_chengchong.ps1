#Requires -Version 5.1
# Build from the linked ELF and the preprocessed isd_config.ini (Windows Make / Code::Blocks).
# After packaging, wait for the JL download device (the "** UBOOT1.00 USB Device" disk) and
# program it automatically. CHENGCHONG_AUTO_FLASH=0 restores package-only behaviour;
# CHENGCHONG_FLASH_WAIT=<seconds> bounds the wait, 0 waits until cancelled.
[CmdletBinding()]
param()

function Test-JlDownloadDevice {
    # Download mode makes the chip enumerate as a small USB disk named e.g.
    # "BR28 UBOOT1.00 USB Device"; that is the same handle isd_download talks to.
    try {
        $disks = Get-CimInstance -ClassName Win32_DiskDrive -ErrorAction Stop
    } catch {
        return $false
    }
    foreach ($disk in $disks) {
        if (('{0} {1}' -f $disk.Caption, $disk.Model) -match '(?i)uboot') {
            return $true
        }
    }
    return $false
}

function Invoke-JlFlash {
    param(
        [string] $Dir,
        [string[]] $FlashArgs,
        [string] $LogPath,
        [bool] $Echo
    )
    $savedEap = $ErrorActionPreference
    Push-Location -LiteralPath $Dir
    try {
        # isd_download reports progress on stderr; keep those lines from aborting the build.
        $ErrorActionPreference = 'Continue'
        if ($Echo) {
            & .\isd_download.exe @FlashArgs 2>&1 | Tee-Object -FilePath $LogPath | ForEach-Object { Write-Host $_ }
        } else {
            & .\isd_download.exe @FlashArgs 2>&1 > $LogPath
        }
        $rc = $LASTEXITCODE
    } finally {
        Pop-Location
        $ErrorActionPreference = $savedEap
    }
    $offline = (Test-Path -LiteralPath $LogPath) -and (Select-String -LiteralPath $LogPath -Pattern 'Device offline' -Quiet)
    return (($rc -eq 0) -and (-not $offline))
}

$ErrorActionPreference = 'Stop'
$toolsDir = (Resolve-Path "$PSScriptRoot\..\..").Path
$outputRoot = [IO.Directory]::CreateDirectory("$toolsDir\..\..\..\objs").FullName
$name = 'chengchong-{0:yyyyMMdd-HHmmss}-{1}' -f (Get-Date), [guid]::NewGuid().ToString('N').Substring(0, 8)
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

    # Offline package is always kept; the same command line is what the auto programmer runs.
    $flashCmd = '@echo off', 'setlocal', 'cd /d "%~dp0" || exit /b 1',
                ('.\isd_download.exe ' + ($flashArgs -join ' ')), 'exit /b %errorlevel%'
    [IO.File]::WriteAllLines((Join-Path $staging 'flash.cmd'), [string[]]$flashCmd, [Text.Encoding]::ASCII)
} finally {
    Pop-Location
}

[IO.Directory]::Move($staging, $output)
Write-Host "Chengchong firmware: $output\jl_isd.fw"
Write-Host "Manual USB programming: $output\flash.cmd"

if ($env:CHENGCHONG_AUTO_FLASH -eq '0') {
    Write-Host 'Auto USB programming skipped (CHENGCHONG_AUTO_FLASH=0).'
    exit 0
}

# CHENGCHONG_FLASH_WAIT: seconds to wait for a device, 0 = until Ctrl+C, default 30.
$waitSeconds = 30
if ($env:CHENGCHONG_FLASH_WAIT) {
    $parsed = 0
    if ([int]::TryParse($env:CHENGCHONG_FLASH_WAIT, [ref]$parsed) -and $parsed -ge 0) {
        $waitSeconds = $parsed
    } else {
        Write-Host "Ignoring CHENGCHONG_FLASH_WAIT='$($env:CHENGCHONG_FLASH_WAIT)' (whole seconds, 0 = wait until cancelled)."
    }
}

if ($waitSeconds -gt 0) {
    Write-Host "Waiting up to $waitSeconds s for the JL download device ('** UBOOT1.00 USB Device' disk) ..."
    $deadline = (Get-Date).AddSeconds($waitSeconds)
} else {
    Write-Host "Waiting for the JL download device ('** UBOOT1.00 USB Device' disk); press Ctrl+C to cancel ..."
    $deadline = [datetime]::MaxValue
}

$log = Join-Path $output 'flash.log'
$attempt = 0
$maxAttempts = 6
$succeeded = $false
$hinted = $false
$nextNote = (Get-Date).AddSeconds(5)

while ($true) {
    if ((Get-Date) -ge $deadline) { break }

    if (Test-JlDownloadDevice) {
        $attempt++
        $echo = ($attempt -eq 1)
        if ($echo) {
            Write-Host "Download device present; USB programming attempt $attempt ..."
        } else {
            Write-Host "Download device present; USB programming attempt $attempt (output goes to flash.log) ..."
        }
        if (Invoke-JlFlash -Dir $output -FlashArgs $flashArgs -LogPath $log -Echo $echo) {
            $succeeded = $true
            break
        }
        $offline = Select-String -LiteralPath $log -Pattern 'Device offline' -Quiet
        Write-Host "USB programming attempt $attempt failed$(if ($offline) { ' (device offline)' })."
        if ($attempt -ge $maxAttempts) { break }
        if (-not $hinted) {
            $hinted = $true
            Write-Host 'The chip did not answer: power-cycle the board or hold update+reset, it will be retried while waiting.'
        }
        Start-Sleep -Seconds 2
    } else {
        Start-Sleep -Milliseconds 300
        if ((Get-Date) -ge $nextNote) {
            $nextNote = (Get-Date).AddSeconds(5)
            if ($waitSeconds -gt 0) {
                $left = [math]::Ceiling(($deadline - (Get-Date)).TotalSeconds)
                Write-Host "  still waiting for download mode ... ${left}s left"
            } else {
                Write-Host '  still waiting for download mode ...'
            }
        }
    }
}

if ($succeeded) {
    Write-Host 'USB programming done; the board restarts with the new firmware.'
    exit 0
}

if ($attempt -eq 0) {
    Write-Host 'No download device found; firmware packaged, nothing programmed.'
} else {
    Write-Host "USB programming failed after $attempt attempt(s); log: $log"
}
Write-Host "Put the board in download mode and run: $output\flash.cmd"
exit 0
