param([string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$package = Join-Path $projectRoot 'dist/meeting-native-1.0.0-windows-x64-vulkan'
New-Item -ItemType Directory -Force -Path $package | Out-Null
& cmake --install (Join-Path $projectRoot 'build') --config $Configuration --prefix $package
if ($LASTEXITCODE -ne 0) { throw 'Install failed' }
Copy-Item -LiteralPath (Join-Path $projectRoot 'README.md') -Destination $package
Copy-Item -LiteralPath (Join-Path $projectRoot 'docs') -Destination $package -Recurse -Force
Copy-Item -LiteralPath (Join-Path $projectRoot 'examples') -Destination $package -Recurse -Force
$runtime = Join-Path $projectRoot 'third_party/msvc-runtime'
Get-ChildItem -LiteralPath $runtime -Filter '*.dll' |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $package 'bin') -Force }
$resultsDir = Join-Path $package 'validation'
New-Item -ItemType Directory -Force -Path $resultsDir | Out-Null
foreach ($name in @('analysis.json','abi-manifest.json','package-dependencies.txt','integration.log','device-test.log','package-consumer.log')) {
    $source = Join-Path $projectRoot "results/$name"
    if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $resultsDir -Force }
}
Get-ChildItem -LiteralPath (Join-Path $projectRoot 'results') -Filter '*.summary.json' |
    Where-Object BaseName -match '^(single-zh|single-en|single-shift|mixed-2|mixed-4|paced-1|paced-2|paced-4|low-latency-diar|slow-consumer|long-5min|cpu-zh|packaged-smoke)\.summary$' |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $resultsDir -Force }
$manifest = Get-ChildItem -LiteralPath $package -File -Recurse |
    Where-Object Name -ne 'SHA256SUMS.txt' |
    Sort-Object FullName |
    ForEach-Object {
        $relative = [System.IO.Path]::GetRelativePath($package, $_.FullName).Replace('\','/')
        '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $relative
    }
$manifest | Set-Content -LiteralPath (Join-Path $package 'SHA256SUMS.txt') -Encoding utf8
$archive = "$package.zip"
Compress-Archive -LiteralPath $package -DestinationPath $archive -Force
Get-Item -LiteralPath $archive | Select-Object FullName, Length
