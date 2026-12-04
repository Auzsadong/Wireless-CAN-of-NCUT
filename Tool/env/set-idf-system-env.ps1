$ErrorActionPreference = 'Stop'

$variables = [ordered]@{
    IDF_PATH = 'C:\esp\v6.1\esp-idf'
    IDF_TOOLS_PATH = 'C:\Espressif\tools'
    IDF_PYTHON_ENV_PATH = 'C:\Espressif\tools\python\v6.1\venv'
}

foreach ($entry in $variables.GetEnumerator()) {
    if (-not (Test-Path -LiteralPath $entry.Value -PathType Container)) {
        throw "Directory does not exist: $($entry.Value)"
    }
    [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value, 'Machine')
}

foreach ($entry in $variables.GetEnumerator()) {
    $actual = [Environment]::GetEnvironmentVariable($entry.Key, 'Machine')
    if ($actual -ne $entry.Value) {
        throw "Failed to verify system variable $($entry.Key): $actual"
    }
    Write-Output "$($entry.Key)=$actual"
}
