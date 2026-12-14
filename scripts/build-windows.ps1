#Requires -Version 5.1
# Build the x64 demo with the FFmpeg ABI used by scoop.ui.video/third_party/ffmpeg.
[CmdletBinding(DefaultParameterSetName = 'Local')]
param(
    [Parameter(ParameterSetName = 'Local')]
    [ValidateNotNullOrEmpty()]
    [string] $FFmpegDir,
    [Parameter(ParameterSetName = 'Pinned')]
    [switch] $UsePinnedFFmpeg,
    [switch] $Bundle,
    [switch] $Test,
    [switch] $Frozen
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cache = Join-Path $root 'build\deps'
$output = Join-Path $root 'build\windows'
$lib = Join-Path $output 'lib'
$exe = Join-Path $output 'VideoDemo.exe'
$version = '9.0.2'
$package = "ffmpeg-$version-full_build-shared"
$sha256 = '8d31e162f1616e37aab3fa2db991b97e1b8dbeb1c8465fd81a81be16ff91b328'
$libraries = @{ avcodec = 63; avformat = 63; avutil = 61; swscale = 10; swresample = 7 }

function Test-FFmpegSdk([string] $Directory) {
    if (!$Directory) { return $false }
    foreach ($name in $libraries.Keys) {
        $dll = "$name-$($libraries[$name]).dll"
        if (!(Test-Path -LiteralPath "$Directory\bin\$dll" -PathType Leaf) -or
            !(Test-Path -LiteralPath "$Directory\lib\lib$name.dll.a" -PathType Leaf)) {
            return $false
        }
    }
    return $true
}

function Expand-VerifiedArchive([string] $Name, [string] $Url, [string] $ExpectedHash) {
    $null = New-Item -ItemType Directory -Path $cache -Force
    $zip = Join-Path $cache "$Name.zip"
    Write-Host "Downloading $Name..."
    $ProgressPreference = 'SilentlyContinue'
    try {
        if (Get-Command curl.exe -CommandType Application -ErrorAction SilentlyContinue) {
            curl.exe -fsSL --retry 3 $Url -o $zip
            if ($LASTEXITCODE) { throw "Failed to download $Name.zip" }
        } else {
            Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $zip
        }
        if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $ExpectedHash) {
            throw "SHA-256 mismatch for $Name.zip"
        }
        Expand-Archive -LiteralPath $zip -DestinationPath $cache -Force
    } finally {
        if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip }
    }
}

function Get-PinnedFFmpeg {
    $sdk = Join-Path $cache $package
    if (!(Test-FFmpegSdk $sdk)) {
        Expand-VerifiedArchive $package "https://github.com/GyanD/codexffmpeg/releases/download/$version/$package.zip" $sha256
    }
    return $sdk
}

function Get-PinnedNSIS {
    $nsis = Join-Path $cache 'nsis-3.13'
    if (!(Test-Path -LiteralPath "$nsis\Bin\makensis.exe" -PathType Leaf)) {
        $url = 'https://downloads.sourceforge.net/project/nsis/NSIS%203/3.13/nsis-3.13.zip'
        Expand-VerifiedArchive 'nsis-3.13' $url 'ba63dffc4410ee89193e1cb5a41989991bd77c61068da17e3156d136b7b0b3d8'
    }
    return $nsis
}

if (!(Get-Command sco.exe -CommandType Application -ErrorAction SilentlyContinue)) {
    throw 'Install the Scoop language toolchain and add sco.exe to PATH.'
}

if (!$FFmpegDir -and !$UsePinnedFFmpeg) {
    $scoopHome = if ($env:SCOOP) { $env:SCOOP } else { "$HOME\scoop" }
    foreach ($candidate in @($env:FFMPEG_DIR, "$scoopHome\apps\ffmpeg-shared\$version")) {
        if (Test-FFmpegSdk $candidate) {
            $FFmpegDir = $candidate
            break
        }
    }
}
if (!$FFmpegDir) { $FFmpegDir = Get-PinnedFFmpeg }
if (!(Test-FFmpegSdk $FFmpegDir)) {
    throw "Expected FFmpeg $version shared DLLs in bin and lib*.dll.a in lib under '$FFmpegDir'."
}
$FFmpegDir = (Resolve-Path -LiteralPath $FFmpegDir).Path
Write-Host "Using FFmpeg from $FFmpegDir"

# The shared build ships both .lib and .dll.a. Scoop requires one match per library.
$null = New-Item -ItemType Directory -Path $lib -Force
foreach ($name in $libraries.Keys) {
    Copy-Item -LiteralPath "$FFmpegDir\lib\lib$name.dll.a" -Destination $lib
}

$lock = if ($Frozen) { '--frozen' } else { '--locked' }
$flags = @('--example', 'demo', '--release', $lock, '--library-path', $lib)
$originalPath = $env:PATH
$originalNSISDir = $env:NSISDIR
Push-Location -LiteralPath $root
try {
    sco.exe build @flags -o $exe
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    foreach ($name in $libraries.Keys) {
        Copy-Item -LiteralPath "$FFmpegDir\bin\$name-$($libraries[$name]).dll" -Destination $output
    }
    if ($Test) {
        $env:PATH = "$output;$originalPath"
        sco.exe test @flags
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
    }
    Write-Host "Ready: $exe"
    if ($Bundle) {
        if (!(Get-Command makensis.exe -CommandType Application -ErrorAction SilentlyContinue)) {
            $env:NSISDIR = Get-PinnedNSIS
            $env:PATH = "$env:NSISDIR\Bin;$env:PATH"
        }
        $notices = Join-Path $output 'ffmpeg-notices'
        $null = New-Item -ItemType Directory -Path $notices -Force
        foreach ($file in @('LICENSE', 'README.txt')) {
            if (Test-Path -LiteralPath "$FFmpegDir\$file" -PathType Leaf) {
                Copy-Item -LiteralPath "$FFmpegDir\$file" -Destination $notices
            } elseif (Test-Path -LiteralPath "$notices\$file") {
                Remove-Item -LiteralPath "$notices\$file"
            }
        }
        # Use the linked executable so the installer gets the same FFmpeg DLLs as the demo.
        sco.exe bundle --executable $exe --target x86_64-pc-windows-msvc-ucrt `
            --config 'scoop.ui.video\examples\demo\Bundle.toml'
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
    }
} finally {
    $env:NSISDIR = $originalNSISDir
    $env:PATH = $originalPath
    Pop-Location
}
