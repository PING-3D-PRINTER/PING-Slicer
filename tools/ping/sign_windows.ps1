<#
  PING Slicer: sign Windows release files with SSL.com eSigner (cloud key), and prove it worked.

  Why this script instead of the vendor's GitHub Action (SSLcom/esigner-codesign):
    that Action prints the whole command line, credentials included, to the build log and relies on
    GitHub's masking alone. This repo is public. Here the command line is never printed.

  Secrets come in through environment variables only:
    ES_USERNAME  ES_PASSWORD  ES_CREDENTIAL_ID  ES_TOTP_SECRET

  -Mode Preflight   all four secrets present and the tool hash is pinned (run it before a 2 hour build)
  -Mode Fetch       download the tool, print its SHA-256 and content (no secrets needed)
  -Mode Sign        sign -Path in place, then verify it
  -Mode Verify      verify only: valid chain, our company name, and a timestamp

  The timestamp matters: without it every shipped file stops verifying when the certificate expires.
  Keep this file ASCII: Windows PowerShell 5.1 misreads UTF-8 without BOM.
#>
param(
    [Parameter(Mandatory = $true)][ValidateSet('Preflight', 'Fetch', 'Sign', 'Verify')][string]$Mode,
    [string]$Path
)
$ErrorActionPreference = 'Stop'

$Publisher  = 'LINKIN FACTORY CO., LTD.'
$ToolUrl    = 'https://github.com/SSLcom/CodeSignTool/releases/download/v1.3.2/CodeSignTool-v1.3.2.zip'
# Pinned 2026-12-22 from run 50942725537 (vendor publishes no hash). Empty = Sign refuses to hand credentials to the tool.
$ToolSha256 = 'F14B1E1EF14BFA1FD00279C363AAB0DEBBF5DCFBA0E4BCDCE5D22BB771DE0E3A'
$SecretNames = 'ES_USERNAME', 'ES_PASSWORD', 'ES_CREDENTIAL_ID', 'ES_TOTP_SECRET'

function Get-Secret([string]$Name) { [Environment]::GetEnvironmentVariable($Name) }

function Assert-Ready {
    $missing = @($SecretNames | Where-Object { [string]::IsNullOrWhiteSpace((Get-Secret $_)) })
    if ($missing.Count) { throw "Signing secrets missing: $($missing -join ', '). A release build must be signed." }
    if (-not $ToolSha256) { throw 'CodeSignTool SHA-256 is not pinned in tools/ping/sign_windows.ps1.' }
}

function Get-Tool {
    $base = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }
    $zip = Join-Path $base 'ping-codesigntool.zip'
    $dir = Join-Path $base 'ping-codesigntool'
    if (-not (Test-Path -LiteralPath $zip)) {
        $ProgressPreference = 'SilentlyContinue'
        Invoke-WebRequest -Uri $ToolUrl -OutFile $zip -UseBasicParsing
    }
    $sha = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
    Write-Host "CodeSignTool SHA-256: $sha"
    if ($ToolSha256 -and $sha -ne $ToolSha256) { throw "CodeSignTool hash mismatch, expected $ToolSha256" }
    if (-not (Test-Path -LiteralPath $dir)) { Expand-Archive -LiteralPath $zip -DestinationPath $dir }
    $jar = @(Get-ChildItem -LiteralPath $dir -Recurse -Filter 'code_sign_tool-*.jar')
    if ($jar.Count -ne 1) { throw "Expected one code_sign_tool jar, found $($jar.Count)" }
    return $jar[0].FullName
}

function Get-Java {
    foreach ($v in 'JAVA_HOME_11_X64', 'JAVA_HOME_17_X64', 'JAVA_HOME_21_X64', 'JAVA_HOME') {
        $h = [Environment]::GetEnvironmentVariable($v)
        if ($h -and (Test-Path -LiteralPath "$h\bin\java.exe")) { return "$h\bin\java.exe" }
    }
    throw 'No Java 11+ on this runner.'
}

function Assert-Signed([string]$File) {
    $s = Get-AuthenticodeSignature -LiteralPath $File
    if ($s.Status -ne 'Valid') { throw "NOT VALID: $File -> $($s.Status) $($s.StatusMessage)" }
    $who = $s.SignerCertificate.GetNameInfo([Security.Cryptography.X509Certificates.X509NameType]::SimpleName, $false)
    if ($who -ne $Publisher) { throw "WRONG PUBLISHER: $File -> $who" }
    if (-not $s.TimeStamperCertificate) { throw "NO TIMESTAMP: $File" }
    Write-Host "Signed OK: $File | $who | cert until $($s.SignerCertificate.NotAfter.ToString('yyyy-MM-dd')) | timestamped"
}

function Invoke-Sign([string]$File) {
    Assert-Ready
    $jar = Get-Tool
    $java = Get-Java
    $root = Split-Path (Split-Path $jar)
    $env:CODE_SIGN_TOOL_PATH = $root
    $out = Join-Path ([IO.Path]::GetTempPath()) ('ping-signed-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $out | Out-Null
    $signed = Join-Path $out (Split-Path $File -Leaf)
    # The certificate has "malware blocker enabled" at SSL.com, so the tool must scan before signing.
    # A one-time code is valid for one signature per 30 s window, so wait between attempts.
    foreach ($i in 1..3) {
        Push-Location $root
        try {
            $ErrorActionPreference = 'Continue'
            $log = & $java -Xmx2048M -jar $jar sign `
                "-username=$(Get-Secret 'ES_USERNAME')" "-password=$(Get-Secret 'ES_PASSWORD')" `
                "-credential_id=$(Get-Secret 'ES_CREDENTIAL_ID')" "-totp_secret=$(Get-Secret 'ES_TOTP_SECRET')" `
                "-input_file_path=$File" "-output_dir_path=$out" "-malware_block=true" 2>&1 | Out-String
        }
        finally { $ErrorActionPreference = 'Stop'; Pop-Location }
        foreach ($n in $SecretNames) { $log = $log.Replace((Get-Secret $n), '***') }
        Write-Host $log
        # The tool can report an error with exit code 0: the signed file itself is the only proof.
        if (Test-Path -LiteralPath $signed) { break }
        if ($i -eq 3) { throw "Signing failed after 3 attempts: $File" }
        Start-Sleep -Seconds 35
    }
    Assert-Signed $signed
    Copy-Item -LiteralPath $signed -Destination $File -Force
    Remove-Item -LiteralPath $out -Recurse -Force
    Assert-Signed $File
}

if ($Mode -in 'Sign', 'Verify') {
    if (-not $Path -or -not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "File not found: $Path" }
    $Path = (Resolve-Path -LiteralPath $Path).ProviderPath
}
switch ($Mode) {
    'Preflight' { Assert-Ready; Write-Host 'Signing preflight OK' }
    'Fetch'     { $j = Get-Tool; Write-Host "jar: $j"; Write-Host "java: $(Get-Java)" }
    'Sign'      { Invoke-Sign $Path }
    'Verify'    { Assert-Signed $Path }
}
