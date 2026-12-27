# Keep the CLI, MCP handshake and PE resources in sync with the Blood CLI.
$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -LiteralPath "$PSScriptRoot\..\src\main.blood"
if ($source -notmatch 'write_out\("clot ((\d+)\.(\d+)\.(\d+))\\n"\)') {
    throw 'Cannot read the clot version from src/main.blood'
}
@"
#define CLOT_VERSION "$($Matches[1])"
#define CLOT_VERSION_W L"$($Matches[1])"
#define CLOT_VERSION_NUM $($Matches[2]),$($Matches[3]),$($Matches[4]),0
"@ | Set-Content -Encoding ascii -LiteralPath "$PSScriptRoot\..\.build\win\clot_version.h"
