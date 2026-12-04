param(
    [ValidateSet('Both', 'STM32', 'ESP32')]
    [string]$Target = 'Both',
    [switch]$Flash,
    [string]$EspPort,
    [ValidateSet('Off', 'Internal', 'Bus', 'Burst')]
    [string]$CanTestMode = 'Off',
    [ValidateSet('125000', '250000', '500000', '1000000')]
    [string]$CanTestBitrate = '500000',
    [int]$CanTestIntervalMs = 10,
    [int]$CanTestBurstCount = 4,
    [ValidateSet('2','4','8','16','32','64','128','256')]
    [string]$SpiPrescaler = '8',
    [int]$SpiTestTransactions = 0,
    [switch]$PseudoData
)

$ErrorActionPreference = 'Stop'
if ($Flash -and $Target -in @('Both', 'ESP32') -and [string]::IsNullOrWhiteSpace($EspPort)) {
    throw 'Supply -EspPort COMx for ESP32 flashing.'
}
$canTestEnabled = if ($CanTestMode -eq 'Off') { 'OFF' } else { 'ON' }
$canTestModeNumber = @{ Off = '0'; Internal = '1'; Bus = '2'; Burst = '3' }[$CanTestMode]
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$stm = Join-Path $root 'STM32Project\CMake_CAN_Project'
$esp = Join-Path $root 'ESP32Project\CMake_CAN_Project_ESP32'

if ($Target -in @('Both', 'STM32')) {
    $stmBuild = Join-Path $stm 'build\codex-local'
    & 'C:\ST\STM32CubeCLT_1.21.0\CMake\bin\cmake.exe' -S $stm -B $stmBuild -G Ninja `
        "-DCMAKE_TOOLCHAIN_FILE=$stm\cmake\gcc-arm-none-eabi.cmake" `
        '-DCMAKE_BUILD_TYPE=Release' '-DBSP_SPI_LINK_ENABLE=ON' `
        "-DBSP_SPI_LINK_PRESCALER=$SpiPrescaler" "-DBSP_SPI_LINK_TEST_TRANSACTIONS=$SpiTestTransactions" `
        '-DBSP_SPI_LINK_DUPLEX_DIAGNOSTIC=OFF' '-DBSP_CAN_AUTORUN_LOOPBACK_TEST=OFF' `
        "-DBSP_CAN_TX_TEST_ENABLE=$canTestEnabled" `
        "-DBSP_CAN_TX_TEST_MODE=$canTestModeNumber" `
        "-DBSP_CAN_TX_TEST_BITRATE=$CanTestBitrate" `
        "-DBSP_CAN_TX_TEST_INTERVAL_MS=$CanTestIntervalMs" `
        "-DBSP_CAN_TX_TEST_BURST_COUNT=$CanTestBurstCount"
    if ($LASTEXITCODE -ne 0) { throw 'STM32 configure failed' }
    & 'C:\ST\STM32CubeCLT_1.21.0\CMake\bin\cmake.exe' --build $stmBuild
    if ($LASTEXITCODE -ne 0) { throw 'STM32 build failed' }
    if ($Flash) {
        & 'C:\ST\STM32CubeCLT_1.21.0\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe' `
            -c port=SWD freq=4000 -w (Join-Path $stmBuild 'CMake_CAN_Project.elf') -v -hardRst
        if ($LASTEXITCODE -ne 0) { throw 'STM32 flash failed' }
    }
}

if ($Target -in @('Both', 'ESP32')) {
    . 'C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1'
    $env:IDF_CCACHE_ENABLE = '0'
    $env:PYTHONUTF8 = '1'
    $pseudoFlag = if ($PseudoData) { 'ON' } else { 'OFF' }
    Push-Location $esp
    try {
        & 'C:\Espressif\tools\python\v6.1\venv\Scripts\python.exe' `
            'C:\esp\v6.1\esp-idf\tools\idf.py' -B build/codex-local "-DPSEUDO_DATA_TEST=$pseudoFlag" build
        if ($LASTEXITCODE -ne 0) { throw 'ESP32 build failed' }
        if ($Flash) {
            & 'C:\Espressif\tools\python\v6.1\venv\Scripts\python.exe' `
                'C:\esp\v6.1\esp-idf\tools\idf.py' -B build/codex-local -p $EspPort flash
            if ($LASTEXITCODE -ne 0) { throw 'ESP32 flash failed' }
        }
    } finally {
        Pop-Location
    }
}

