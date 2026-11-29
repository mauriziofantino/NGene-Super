[CmdletBinding()]
param(
    [Parameter(Position = 0)][ValidateSet('build', 'clean', 'rebuild')][string]$Action = 'build',
    [switch]$MultiSdr,
    [ValidateRange(1, 1024)][int]$Jobs
)

$ErrorActionPreference = 'Stop'
if ([Environment]::OSVersion.Platform -eq [PlatformID]::Win32NT) {
    . (Join-Path $PSScriptRoot 'scripts/windows-tools.ps1')
    $cmake = (Resolve-CMakeTools).cmake
} else {
    $cmake = (Get-Command cmake -CommandType Application -ErrorAction Stop).Source
}
$cmakeArguments = @("-DACTION=$($Action.ToLowerInvariant())")
if ($MultiSdr) { $cmakeArguments += '-DMULTISDR=ON' }
if ($PSBoundParameters.ContainsKey('Jobs')) { $cmakeArguments += "-DJOBS=$Jobs" }
$cmakeArguments += @('-P', (Join-Path $PSScriptRoot 'build.cmake'))
& $cmake @cmakeArguments
exit $LASTEXITCODE
