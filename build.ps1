param(
    [switch]$Test,
    [switch]$TestPlatform,
    [switch]$BuildApp,
    [switch]$Release,
    [switch]$Package,
    [string]$Filter = "",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$RepoRoot = $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build"
$ObjDir = Join-Path $BuildDir "obj"
$ReleaseObjDir = Join-Path $BuildDir "obj_release"

if ($Package) {
    $BuildApp = $true
    $Release = $true
}

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}

New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null
if ($Release) {
    New-Item -ItemType Directory -Force -Path $ReleaseObjDir | Out-Null
}

# 1. Header-hygiene check: zero Win32 / Direct2D / DirectWrite / std::filesystem includes in src/core/ and tests/
$ForbiddenPattern = '#\s*include\s*[<"](windows|d2d1|dwrite|d3d11|filesystem|richedit|commctrl|shellapi|shlobj)'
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

function Test-ObjStale {
    param(
        [string]$SrcPath,
        [string]$ObjPath,
        [string]$DepPath
    )
    if (-not (Test-Path $ObjPath)) { return $true }
    $ObjTime = (Get-Item $ObjPath).LastWriteTimeUtc
    if ((Get-Item $SrcPath).LastWriteTimeUtc -gt $ObjTime) { return $true }
    if (-not (Test-Path $DepPath)) { return $true }

    # Parse GCC -MMD .d rule: "<target>: <dep1> <dep2> ..." (match ': ' so Windows drive 'C:' is skipped)
    $RawDep = ((Get-Content -Raw $DepPath) -replace "\\\r?\n", " ")
    $FirstLine = ($RawDep -split "\r?\n")[0]
    $SepIdx = $FirstLine.IndexOf(": ")
    if ($SepIdx -lt 0) { return $true }
    $DepsPart = $FirstLine.Substring($SepIdx + 2)
    $Tokens = [regex]::Matches($DepsPart, '(?:\\ |[^\s])+')
    foreach ($Tok in $Tokens) {
        $DepFile = ($Tok.Value -replace '\\ ', ' ') -replace '\\:', ':'
        if ($DepFile -eq "") { continue }
        if (-not (Test-Path $DepFile)) { return $true }
        if ((Get-Item $DepFile).LastWriteTimeUtc -gt $ObjTime) { return $true }
    }
    return $false
}

function Build-ObjectBatch {
    param(
        [string[]]$CppFiles,
        [string[]]$CompileFlags,
        [string]$TargetObjDir = $ObjDir
    )
    $ResultObjs = @()
    $CompiledAny = $false
    foreach ($Cpp in $CppFiles) {
        $Rel = $Cpp.Substring($RepoRoot.Length + 1)
        $SafeName = ($Rel -replace '[\\/:\s]', '_')
        $ObjPath = Join-Path $TargetObjDir "$SafeName.o"
        $DepPath = Join-Path $TargetObjDir "$SafeName.d"
        $ResultObjs += $ObjPath

        if (Test-ObjStale -SrcPath $Cpp -ObjPath $ObjPath -DepPath $DepPath) {
            $Args = $CompileFlags + @("-MMD", "-MF", $DepPath, "-c", $Cpp, "-o", $ObjPath)
            & g++ @Args
            if ($LASTEXITCODE -ne 0) {
                Write-Error "Failed to compile $Rel"
                exit $LASTEXITCODE
            }
            $CompiledAny = $true
        }
    }
    return @{ Objects = $ResultObjs; CompiledAny = $CompiledAny }
}

function Invoke-LinkIfNeeded {
    param(
        [string[]]$ObjFiles,
        [string]$OutExe,
        [string[]]$ExtraLinkFlags,
        [bool]$ForceLink
    )
    $NeedLink = $ForceLink -or (-not (Test-Path $OutExe))
    if (-not $NeedLink) {
        $ExeTime = (Get-Item $OutExe).LastWriteTimeUtc
        foreach ($Obj in $ObjFiles) {
            if ((Get-Item $Obj).LastWriteTimeUtc -gt $ExeTime) {
                $NeedLink = $true
                break
            }
        }
    }
    if ($NeedLink) {
        $LinkArgs = @("-std=c++20", "-O2") + $ObjFiles + $ExtraLinkFlags + @("-o", $OutExe)
        & g++ @LinkArgs
        if ($LASTEXITCODE -ne 0) {
            Write-Error "Failed to link $OutExe"
            exit $LASTEXITCODE
        }
    }
}

$RunHeadlessTests = $Test -or ((-not $TestPlatform) -and (-not $BuildApp) -and (-not $Clean))
if (-not ($RunHeadlessTests -or $TestPlatform -or $BuildApp)) {
    exit 0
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

# 3. Shared headless core objects (strict -Werror -Wshadow, NO -I tests)
$CoreFlags = @(
    "-std=c++20", "-O2",
    "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-Wshadow",
    "-I", (Join-Path $RepoRoot "src"),
    "-I", $Md4cDir
)
$CoreCpp = @(Get-ChildItem -Path (Join-Path $RepoRoot "src\core") -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
$CoreBatch = Build-ObjectBatch -CppFiles $CoreCpp -CompileFlags $CoreFlags
$SharedCoreObjs = @($Md4cObj) + $CoreBatch.Objects
$SharedCoreChanged = $NeedMd4c -or $CoreBatch.CompiledAny

# 4. Headless unit test target (-Test)
if ($RunHeadlessTests) {
    $TestFlags = $CoreFlags + @("-I", (Join-Path $RepoRoot "tests"))
    $TestCpp = @(Get-ChildItem -Path (Join-Path $RepoRoot "tests") -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    if ($TestCpp.Count -eq 0) {
        Write-Error "No test .cpp files found under tests/"
        exit 1
    }
    $TestBatch = Build-ObjectBatch -CppFiles $TestCpp -CompileFlags $TestFlags
    $TestExe = Join-Path $BuildDir "pin_notes_tests.exe"
    Invoke-LinkIfNeeded -ObjFiles ($SharedCoreObjs + $TestBatch.Objects) -OutExe $TestExe -ExtraLinkFlags @() -ForceLink ($SharedCoreChanged -or $TestBatch.CompiledAny)

    if ($Test) {
        if ($Filter -ne "") {
            & $TestExe --filter $Filter
        } else {
            & $TestExe
        }
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}

# Shared Win32 platform/UI compile flags (no -Werror on MinGW Win32 headers per overview.md §5)
$Win32Flags = @(
    "-std=c++20", "-O2",
    "-Wall", "-Wextra", "-Wpedantic",
    "-DUNICODE", "-D_UNICODE",
    "-I", (Join-Path $RepoRoot "src"),
    "-I", $Md4cDir
)
$Win32Libs = @("-luser32", "-lgdi32", "-lshell32", "-lole32", "-ladvapi32", "-luuid", "-ld2d1", "-ldwrite", "-lcomdlg32")

# 5. Win32 platform integration test target (-TestPlatform)
if ($TestPlatform) {
    $PlatformDir = Join-Path $RepoRoot "src\platform"
    $UiDir = Join-Path $RepoRoot "src\ui"
    $PlatformTestDir = Join-Path $RepoRoot "tests_platform"

    $PlatCpp = @()
    if (Test-Path $PlatformDir) {
        $PlatCpp += @(Get-ChildItem -Path $PlatformDir -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    }
    if (Test-Path $UiDir) {
        $PlatCpp += @(Get-ChildItem -Path $UiDir -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    }
    $PlatTestCpp = @()
    if (Test-Path $PlatformTestDir) {
        $PlatTestCpp = @(Get-ChildItem -Path $PlatformTestDir -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    }
    if ($PlatTestCpp.Count -eq 0) {
        Write-Error "No platform test .cpp files found under tests_platform/"
        exit 1
    }

    $PlatBatch = Build-ObjectBatch -CppFiles $PlatCpp -CompileFlags $Win32Flags
    $TestMainCpp = Join-Path $RepoRoot "tests\test_main.cpp"
    $TestMainBatch = Build-ObjectBatch -CppFiles @($TestMainCpp) -CompileFlags ($CoreFlags + @("-I", (Join-Path $RepoRoot "tests")))
    $PlatTestBatch = Build-ObjectBatch -CppFiles $PlatTestCpp -CompileFlags ($Win32Flags + @("-I", (Join-Path $RepoRoot "tests")))

    $PlatTestExe = Join-Path $BuildDir "pin_notes_platform_tests.exe"
    $AllPlatTestObjs = $SharedCoreObjs + $PlatBatch.Objects + $TestMainBatch.Objects + $PlatTestBatch.Objects
    $PlatTestChanged = $SharedCoreChanged -or $PlatBatch.CompiledAny -or $TestMainBatch.CompiledAny -or $PlatTestBatch.CompiledAny
    Invoke-LinkIfNeeded -ObjFiles $AllPlatTestObjs -OutExe $PlatTestExe -ExtraLinkFlags $Win32Libs -ForceLink $PlatTestChanged

    if ($Filter -ne "") {
        & $PlatTestExe --filter $Filter
    } else {
        & $PlatTestExe
    }
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

# 6. Native Windows application target (-BuildApp -> build/PinNotes.exe; -Release strips & GC-sections into build/obj_release)
if ($BuildApp) {
    $MainCpp = Join-Path $RepoRoot "src\main.cpp"
    if (-not (Test-Path $MainCpp)) {
        Write-Error "src/main.cpp does not exist yet (created in Slice 2.2)."
        exit 1
    }

    $AppObjDir = if ($Release) { $ReleaseObjDir } else { $ObjDir }

    # Compile Windows DPI manifest and icon resources via windres
    $AppRc = Join-Path $RepoRoot "src\app.rc"
    $ResourceH = Join-Path $RepoRoot "src\resource.h"
    $Manifest = Join-Path $RepoRoot "src\pin_notes.manifest"
    $AppIcon = Join-Path $RepoRoot "assets\icons\pin_notes.ico"
    $AppResObj = Join-Path $AppObjDir "app.res.o"
    $NeedRes = -not (Test-Path $AppResObj)
    if (-not $NeedRes) {
        $ResTime = (Get-Item $AppResObj).LastWriteTimeUtc
        foreach ($ResDep in @($AppRc, $ResourceH, $Manifest, $AppIcon)) {
            if ((-not (Test-Path $ResDep)) -or ((Get-Item $ResDep).LastWriteTimeUtc -gt $ResTime)) {
                $NeedRes = $true
                break
            }
        }
    }
    if ($NeedRes) {
        & windres -I (Join-Path $RepoRoot "src") -O coff $AppRc -o $AppResObj
        if ($LASTEXITCODE -ne 0) {
            Write-Error "Failed to compile src/app.rc via windres"
            exit $LASTEXITCODE
        }
    }

    $AppCoreObjs = $SharedCoreObjs
    $AppCoreChanged = $SharedCoreChanged
    $AppCompileFlags = $Win32Flags
    $AppLinkFlags = @("-mwindows", "-municode") + $Win32Libs

    if ($Release) {
        $RelMd4cObj = Join-Path $ReleaseObjDir "md4c.o"
        $NeedRelMd4c = -not (Test-Path $RelMd4cObj)
        if (-not $NeedRelMd4c) {
            $ObjTime = (Get-Item $RelMd4cObj).LastWriteTimeUtc
            if (((Get-Item $Md4cC).LastWriteTimeUtc -gt $ObjTime) -or ((Get-Item $Md4cH).LastWriteTimeUtc -gt $ObjTime)) {
                $NeedRelMd4c = $true
            }
        }
        if ($NeedRelMd4c) {
            & gcc -std=c11 -O2 -DNDEBUG -ffunction-sections -fdata-sections -I $Md4cDir -c $Md4cC -o $RelMd4cObj
            if ($LASTEXITCODE -ne 0) {
                Write-Error "Failed to compile Release third_party/md4c/md4c.c"
                exit $LASTEXITCODE
            }
        }

        $RelExtraFlags = @("-DNDEBUG", "-ffunction-sections", "-fdata-sections", "-fno-rtti")
        $RelCoreBatch = Build-ObjectBatch -CppFiles $CoreCpp -CompileFlags ($CoreFlags + $RelExtraFlags) -TargetObjDir $ReleaseObjDir
        $AppCoreObjs = @($RelMd4cObj) + $RelCoreBatch.Objects
        $AppCoreChanged = $NeedRelMd4c -or $RelCoreBatch.CompiledAny
        $AppCompileFlags = $Win32Flags + $RelExtraFlags
        $AppLinkFlags = @("-mwindows", "-municode", "-s", "-Wl,--gc-sections") + $Win32Libs
    }

    $AppSrcCpp = @($MainCpp)
    $PlatformDir = Join-Path $RepoRoot "src\platform"
    $UiDir = Join-Path $RepoRoot "src\ui"
    if (Test-Path $PlatformDir) {
        $AppSrcCpp += @(Get-ChildItem -Path $PlatformDir -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    }
    if (Test-Path $UiDir) {
        $AppSrcCpp += @(Get-ChildItem -Path $UiDir -Recurse -File -Filter *.cpp | ForEach-Object { $_.FullName })
    }

    $AppBatch = Build-ObjectBatch -CppFiles $AppSrcCpp -CompileFlags $AppCompileFlags -TargetObjDir $AppObjDir
    $AppExe = Join-Path $BuildDir "PinNotes.exe"
    $FlavorMarker = Join-Path $BuildDir ".pin_notes_flavor"
    $TargetFlavor = if ($Release) { "release" } else { "default" }
    $PrevFlavor = if (Test-Path $FlavorMarker) { (Get-Content -Raw $FlavorMarker).Trim() } else { "" }
    $FlavorChanged = ($PrevFlavor -ne $TargetFlavor)

    Invoke-LinkIfNeeded -ObjFiles ($AppCoreObjs + $AppBatch.Objects + @($AppResObj)) -OutExe $AppExe -ExtraLinkFlags $AppLinkFlags -ForceLink ($AppCoreChanged -or $AppBatch.CompiledAny -or $NeedRes -or $FlavorChanged)
    Set-Content -Path $FlavorMarker -Value $TargetFlavor -NoNewline
    $ModeLabel = if ($Release) { "Release" } else { "Default" }
    Write-Output "Built $AppExe ($ModeLabel)"
}

# 7. Portable Release archive (-Package -> build/release/PinNotes-v1.0-win-x64.zip)
if ($Package) {
    $AppExe = Join-Path $BuildDir "PinNotes.exe"
    $ReleaseDir = Join-Path $BuildDir "release"
    $StageDir = Join-Path $ReleaseDir "staging"
    $ZipPath = Join-Path $ReleaseDir "PinNotes-v1.0-win-x64.zip"

    if (Test-Path $StageDir) {
        Remove-Item -Recurse -Force $StageDir
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "assets\fonts") | Out-Null

    Copy-Item -Path $AppExe -Destination (Join-Path $StageDir "PinNotes.exe") -Force
    $FontFiles = @(Get-ChildItem -Path (Join-Path $RepoRoot "assets\fonts") -File -Filter *.ttf)
    if ($FontFiles.Count -eq 0) {
        Write-Error "No bundled .ttf fonts found under assets/fonts/"
        exit 1
    }
    foreach ($Font in $FontFiles) {
        Copy-Item -Path $Font.FullName -Destination (Join-Path $StageDir "assets\fonts\$($Font.Name)") -Force
    }
    Copy-Item -Path (Join-Path $RepoRoot "assets\fonts\OFL.txt") -Destination (Join-Path $StageDir "assets\fonts\OFL.txt") -Force
    Copy-Item -Path (Join-Path $RepoRoot "LICENSE") -Destination (Join-Path $StageDir "LICENSE") -Force
    Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination (Join-Path $StageDir "README.md") -Force

    if (Test-Path $ZipPath) {
        Remove-Item -Force $ZipPath
    }
    Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal -Force
    Remove-Item -Recurse -Force $StageDir
    Write-Output "Packaged $ZipPath"
}
