param(
    [string]$JavaHome = $env:JAVA_HOME,
    [string]$Sdk = $env:ANDROID_HOME,
    [string]$BuildTools,
    [string]$PlatformJar,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '../build/android'),
    [ValidatePattern('\A[a-zA-Z][a-zA-Z0-9_]*(\.[a-zA-Z][a-zA-Z0-9_]*)+\z')]
    [string]$TestApplicationId
)

$ErrorActionPreference = 'Stop'
if (-not $BuildTools -and $Sdk) { $BuildTools = Join-Path $Sdk 'build-tools/35.0.0' }
if (-not $PlatformJar -and $Sdk) { $PlatformJar = Join-Path $Sdk 'platforms/android-35/android.jar' }
if (-not $JavaHome -or -not $BuildTools -or -not $PlatformJar) {
    throw 'Set JAVA_HOME and ANDROID_HOME, or pass -JavaHome, -BuildTools and -PlatformJar.'
}

function Invoke-Tool([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with status $LASTEXITCODE" }
}

$Java = (Resolve-Path -LiteralPath (Join-Path $JavaHome 'bin/java.exe')).Path
$Javac = (Resolve-Path -LiteralPath (Join-Path $JavaHome 'bin/javac.exe')).Path
$Jar = (Resolve-Path -LiteralPath (Join-Path $JavaHome 'bin/jar.exe')).Path
$Keytool = (Resolve-Path -LiteralPath (Join-Path $JavaHome 'bin/keytool.exe')).Path
$BuildTools = (Resolve-Path -LiteralPath $BuildTools).Path
$PlatformJar = (Resolve-Path -LiteralPath $PlatformJar).Path
$OutputDirectory = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName
$work = (New-Item -ItemType Directory -Path (Join-Path $OutputDirectory ('.work-' + [guid]::NewGuid()))).FullName
$classes = (New-Item -ItemType Directory -Path (Join-Path $work 'classes')).FullName
$unsigned = Join-Path $work 'unsigned.apk'
$aligned = Join-Path $work 'aligned.apk'
$bytecode = Join-Path $work 'classes.jar'
$final = Join-Path $OutputDirectory 'lan-transfer-debug.apk'
$keystore = Join-Path $OutputDirectory 'debug.keystore'
$manifest = Join-Path $PSScriptRoot 'AndroidManifest.xml'
if ($TestApplicationId) {
    $xml = [System.Xml.XmlDocument]::new()
    $xml.Load($manifest)
    $originalId = $xml.DocumentElement.GetAttribute('package')
    if ($TestApplicationId -eq $originalId) { throw 'Use a separate application ID for the test APK.' }
    $android = 'http://schemas.android.com/apk/res/android'
    $xml.DocumentElement.SetAttribute('package', $TestApplicationId)
    $application = $xml.DocumentElement.SelectSingleNode('application')
    [void]$application.SetAttribute('label', $android, '近传验收')
    foreach ($component in $application.SelectNodes('activity | provider')) {
        $name = $component.GetAttribute('name', $android)
        if ($name.StartsWith('.')) { [void]$component.SetAttribute('name', $android, $originalId + $name) }
    }
    [void]$application.SelectSingleNode('provider').SetAttribute('authorities', $android, "$TestApplicationId.clipboard")
    $manifest = Join-Path $work 'AndroidManifest.xml'
    $xml.Save($manifest)
    $final = Join-Path $OutputDirectory 'lan-transfer-test.apk'
}
$source = Get-ChildItem -Path (Join-Path $PSScriptRoot 'src') -File -Filter '*.java' -Recurse

Invoke-Tool $Javac (@('-encoding', 'UTF-8', '--release', '11', '-classpath', $PlatformJar, '-d', $classes) + $source.FullName)
Invoke-Tool $Jar @('--create', '--file', $bytecode, '-C', $classes, '.')
Invoke-Tool $Java @('-cp', (Join-Path $BuildTools 'lib/d8.jar'), 'com.android.tools.r8.D8', '--lib', $PlatformJar, '--min-api', '26', '--output', $work, $bytecode)
Invoke-Tool (Join-Path $BuildTools 'aapt2.exe') @('link', '-I', $PlatformJar, '--manifest', $manifest, '--debug-mode', '-o', $unsigned)
Push-Location -LiteralPath $work
try { Invoke-Tool (Join-Path $BuildTools 'aapt.exe') @('add', $unsigned, 'classes.dex') }
finally { Pop-Location }
Invoke-Tool (Join-Path $BuildTools 'zipalign.exe') @('-f', '4', $unsigned, $aligned)
if (-not (Test-Path -LiteralPath $keystore)) {
    Invoke-Tool $Keytool @('-genkeypair', '-storetype', 'PKCS12', '-keystore', $keystore, '-storepass', 'android', '-keypass', 'android', '-alias', 'androiddebugkey', '-keyalg', 'RSA', '-keysize', '2048', '-validity', '10000', '-dname', 'CN=Android Debug,O=Android,C=US')
}
$signer = Join-Path $BuildTools 'lib/apksigner.jar'
Invoke-Tool $Java @('-jar', $signer, 'sign', '--ks', $keystore, '--ks-key-alias', 'androiddebugkey', '--ks-pass', 'pass:android', '--out', $final, $aligned)
Invoke-Tool $Java @('-jar', $signer, 'verify', '--verbose', $final)
Write-Output $final
