param(
    [switch]$Test,
    [string]$Filter = "",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$RepoRoot = $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build"
$ObjDir = Join-Path $BuildDir "obj"

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}

New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

# 1. Header-hygiene check: zero Win32 / Direct2D / DirectWrite includes in src/core/ and tests/
$ForbiddenPattern = '#\s*include\s*[<"](windows|d2d1|dwrite)'
$CheckedRoots = @(
    (Join-Path $RepoRoot "src\core"),
    (Join-Path $RepoRoot "tests")
)
foreach ($Root in $CheckedRoots) {
    if (Test-Path $Root) {
        $Files = Get-ChildItem -Path $Root -Recurse -File -Include *.h,*.hpp,*.c,*.cpp
        foreach ($File in $Files) {
            $Matches = Select-String -Path $File.FullName -Pattern $ForbiddenPattern -CaseSensitive:$false
            if ($Matches) {
                Write-Error "Header-hygiene violation in $($File.FullName): $($Matches[0].Line.Trim())"
                exit 1
            }
        }
    }
}

# 2. Compile vendored md4c.c once into cached build/obj/md4c.o (C11, no -Werror)
$Md4cDir = Join-Path $RepoRoot "third_party\md4c"
$Md4cC = Join-Path $Md4cDir "md4c.c"
$Md4cH = Join-Path $Md4cDir "md4c.h"
$Md4cObj = Join-Path $ObjDir "md4c.o"

$NeedMd4c = -not (Test-Path $Md4cObj)
if (-not $NeedMd4c) {
    $ObjTime = (Get-Item $Md4cObj).LastWriteTimeUtc
    if (((Get-Item $Md4cC).LastWriteTimeUtc -gt $ObjTime) -or ((Get-Item $Md4cH).LastWriteTimeUtc -gt $ObjTime)) {
        $NeedMd4c = $true
    }
}

if ($NeedMd4c) {
    & gcc -std=c11 -O2 -I $Md4cDir -c $Md4cC -o $Md4cObj
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Failed to compile third_party/md4c/md4c.c"
        exit $LASTEXITCODE
    }
}

# 3. Build & run headless C++20 core tests
if ($Test -or (-not $Clean)) {
    $CoreCpp = @(Get-ChildItem -Path (Join-Path $RepoRoot "src\core") -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    $TestCpp = @(Get-ChildItem -Path (Join-Path $RepoRoot "tests") -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })

    if ($TestCpp.Count -eq 0) {
        Write-Error "No test .cpp files found under tests/"
        exit 1
    }

    $TestExe = Join-Path $BuildDir "pin_notes_tests.exe"
    $GppArgs = @(
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Wpedantic",
        "-Werror",
        "-Wshadow",
        "-I", (Join-Path $RepoRoot "src"),
        "-I", $Md4cDir,
        "-I", (Join-Path $RepoRoot "tests")
    ) + $CoreCpp + $TestCpp + @($Md4cObj, "-o", $TestExe)

    & g++ @GppArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Error "C++20 test build failed"
        exit $LASTEXITCODE
    }

    if ($Test) {
        if ($Filter -ne "") {
            & $TestExe --filter $Filter
        } else {
            & $TestExe
        }
        exit $LASTEXITCODE
    }
}
