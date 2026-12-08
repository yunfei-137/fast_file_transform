param(
    [ValidateSet('Windows', 'Android')]
    [Parameter(Mandatory)] [string]$Platform,
    [string]$BotanDirectory = (Join-Path $PSScriptRoot '../build/toolchain/botan-3.14.1-source'),
    [string]$NdkDirectory = (Join-Path $PSScriptRoot '../build/toolchain/android-ndk-r30'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../build/t1/$($Platform.ToLowerInvariant())")
)

$ErrorActionPreference = 'Stop'
$project = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$botan = (Resolve-Path -LiteralPath $BotanDirectory).Path
$revision = & git -c "safe.directory=$($botan.Replace('\','/'))" -C $botan rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $revision -ne '01af88c039fcfaedc418b1af4d6d3a139674e591') {
    throw 'The probe requires Botan tag 3.14.1 at commit 01af88c039fcfaedc418b1af4d6d3a139674e591.'
}
& git -c "safe.directory=$($botan.Replace('\','/'))" -C $botan diff --quiet HEAD --
if ($LASTEXITCODE -ne 0) { throw 'The Botan working tree has changes to tracked files.' }
$output = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName

function Invoke-Tool([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE." }
}

$configuration = @(
    (Join-Path $botan 'configure.py'), '--minimized-build',
    '--enable-modules=spake2p,pcurves_secp256r1,system_rng,auto_rng,tls13,aes,gcm,ecdsa,x25519,certstor_system',
    '--amalgamation', '--build-targets=static', '--without-documentation', '--link-method=copy'
)
$compileFlags = @('-std=c++20', '-O2')
if ($Platform -eq 'Windows') {
    $configuration += @('--os=mingw', '--cc=gcc', '--cpu=x86_64')
    $compiler = (Get-Command g++).Source
    $compileFlags += @('-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX')
    $linkFlags = @('-static', '-lws2_32', '-lbcrypt', '-lcrypt32')
    $program = 'secure-pairing-probe.exe'
} else {
    $ndk = (Resolve-Path -LiteralPath $NdkDirectory).Path
    $properties = Get-Content -LiteralPath (Join-Path $ndk 'source.properties') -Raw
    if ($properties -notmatch '(?m)^Pkg\.Revision\s*=\s*30\.0\.16248370\s*$') {
        throw 'The probe requires Android NDK 30.0.16248370.'
    }
    $compiler = Join-Path $ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe'
    $configuration += @('--os=android', '--cc=clang', '--cpu=arm64', "--cc-bin=$compiler",
                         '--cc-abi-flags=--target=aarch64-linux-android26')
    $compileFlags += @('--target=aarch64-linux-android26', '-fPIC')
    $linkFlags = @('-static-libstdc++')
    $program = 'secure-pairing-probe'
}

Push-Location -LiteralPath $output
try {
    Invoke-Tool python $configuration
    $compileFlags += @('-I', (Join-Path $output 'build/include/public'))
    Invoke-Tool $compiler ($compileFlags + @('-c', 'botan_all.cpp', '-o', 'botan_all.o'))
    $sources = @('src/secure_channel.cpp', 'src/secure_pairing.cpp', 'src/http.cpp', 'tests/secure_pairing_probe.cpp') |
        ForEach-Object { Join-Path $project $_ }
    Invoke-Tool $compiler ($compileFlags + @('-Wall', '-Wextra', '-Wpedantic') + $sources +
        @('botan_all.o', '-o', $program) + $linkFlags)
    Copy-Item -LiteralPath (Join-Path $botan 'license.txt') -Destination 'Botan-LICENSE.txt'
    if ($Platform -eq 'Windows') { Invoke-Tool (Join-Path $output $program) @() }
    Write-Output (Join-Path $output $program)
} finally {
    Pop-Location
}
