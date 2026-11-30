@echo off
rem FuruiMusic Android APK - Qt 5.15.2 android kit + qmake
rem   usage: build_android.bat [abi]      abi defaults to arm64-v8a
rem          build_android.bat x86_64     (x86 emulator / houdini-less test)
rem Output: bin_android_qt5\FuruiMusic-android-qt5-<abi>.apk (debug-signed)
rem Gradle dependencies may need a network connection on first build.
setlocal
rem Prevent MSYS/Git-Bash from rewriting Windows paths like G:\ into /G/, which would
rem make qmake's INSTALL_ROOT and qinstall target paths MSYS-style and silently fail
rem the .so copy, finally making androiddeployqt report "Cannot find application
rem binary". This env var is a no-op under plain cmd.
set "MSYS_NO_PATHCONV=1"
set "ROOT=%~dp0..\.."
set "SRC=%ROOT%\src"
rem ---------- toolchain discovery ----------
rem Caller overrides win: QT_ANDROID (full .../5.15.2/android kit), MINGW_DIR,
rem ANDROID_SDK_ROOT / ANDROID_HOME, ANDROID_NDK_ROOT / ANDROID_NDK, JAVA_HOME.
rem QT_ROOT_DIR / QT_DIR should be the Qt root (parent of 5.15.2); use QT_ANDROID for a kit dir.
rem Without overrides, probe the known roots instead of hard-coding one machine's paths.
rem Plain ASCII only: cmd.exe parses .bat files byte-wise and non-ASCII desynchronises it.
if not defined QT_ANDROID if defined QT_ROOT_DIR set "QT_ANDROID=%QT_ROOT_DIR%\5.15.2\android"
if not defined QT_ANDROID if defined QT_DIR set "QT_ANDROID=%QT_DIR%\5.15.2\android"
if defined QT_ANDROID if exist "%QT_ANDROID%\bin\qmake.exe" goto :have_qt
set "QT_ANDROID="
for %%R in ("E:\programes\Qt\Qt" "D:\software\Qt" "C:\Qt") do (
    if not defined QT_ANDROID if exist "%%~R\5.15.2\android\bin\qmake.exe" set "QT_ANDROID=%%~R\5.15.2\android"
)
if not defined QT_ANDROID (
    echo [error] Qt 5.15.2 Android kit not found. Set QT_ANDROID to the .../5.15.2/android directory.
    goto :fail
)
:have_qt

if not defined MINGW_DIR if defined QT_ROOT_DIR set "MINGW_DIR=%QT_ROOT_DIR%\Tools\mingw810_64"
if not defined MINGW_DIR if defined QT_DIR set "MINGW_DIR=%QT_DIR%\Tools\mingw810_64"
if defined MINGW_DIR if exist "%MINGW_DIR%\bin\mingw32-make.exe" goto :have_mingw
set "MINGW_DIR="
for %%R in ("E:\programes\Qt\Qt" "D:\software\Qt" "C:\Qt") do (
    if not defined MINGW_DIR if exist "%%~R\Tools\mingw810_64\bin\mingw32-make.exe" set "MINGW_DIR=%%~R\Tools\mingw810_64"
)
if not defined MINGW_DIR (
    echo [error] MinGW 8.1 not found. Set MINGW_DIR to the Qt Tools/mingw810_64 directory.
    goto :fail
)
:have_mingw

if not defined ANDROID_SDK_ROOT if defined ANDROID_HOME set "ANDROID_SDK_ROOT=%ANDROID_HOME%"
if not defined ANDROID_SDK_ROOT (
    for %%R in ("E:\programes\Android\SDK" "D:\software\Android\SDK" "C:\Android\Sdk") do (
        if not defined ANDROID_SDK_ROOT if exist "%%~R\platform-tools\adb.exe" set "ANDROID_SDK_ROOT=%%~R"
    )
)
if not defined ANDROID_SDK_ROOT (
    echo [error] Android SDK not found. Set ANDROID_SDK_ROOT to the SDK directory.
    goto :fail
)
if not defined ANDROID_NDK_ROOT if defined ANDROID_NDK set "ANDROID_NDK_ROOT=%ANDROID_NDK%"
if not defined ANDROID_NDK_ROOT if exist "%ANDROID_SDK_ROOT%\ndk\21.3.6528147\build\cmake\android.toolchain.cmake" set "ANDROID_NDK_ROOT=%ANDROID_SDK_ROOT%\ndk\21.3.6528147"
if not defined ANDROID_NDK_ROOT (
    for /d %%D in ("%ANDROID_SDK_ROOT%\ndk\21*") do set "ANDROID_NDK_ROOT=%%~fD"
)
if not defined ANDROID_NDK_ROOT (
    echo [error] Android NDK 21.x not found under %ANDROID_SDK_ROOT%\ndk. Set ANDROID_NDK_ROOT.
    goto :fail
)
if not defined ANDROID_NDK_HOST set "ANDROID_NDK_HOST=windows-x86_64"
if not defined ANDROID_NDK_PLATFORM set "ANDROID_NDK_PLATFORM=android-21"

rem Qt 5.15 的 androiddeployqt 走 gradle 6.8 + AGP 3.6，只支持 JDK 8/11。
rem JDK 17 能过 configure，却在 :compileDebugJavaWithJavac 报
rem IllegalAccessError (module jdk.compiler does not export
rem com.sun.tools.javac.code)。所以先验版本，不合适就回退找 JDK 11。
set "JAVA_MAJOR="
if defined JAVA_HOME if exist "%JAVA_HOME%\bin\java.exe" call :detect_java_major "%JAVA_HOME%"
if "%JAVA_MAJOR%"=="8" goto :have_java
if "%JAVA_MAJOR%"=="11" goto :have_java
if defined JAVA_HOME echo [warn] JAVA_HOME Java %JAVA_MAJOR% is unsupported by gradle 6.8, looking for JDK 11

set "FOUND_JDK="
rem 两轮搜索：先 11 再 8。for /d 的枚举顺序不按模式列表走，
rem 混在一起会先命中 jdk-17 之类无关目录的邻居，分开放才可控。
for %%R in ("E:\programes\Android" "D:\software\Android" "C:\Program Files\Java" "C:\Program Files\Eclipse Adoptium") do (
    if not defined FOUND_JDK for /d %%J in ("%%~R\jdk-11*" "%%~R\jdk11*") do set "FOUND_JDK=%%~fJ"
)
if not defined FOUND_JDK (
    for %%R in ("E:\programes\Android" "D:\software\Android" "C:\Program Files\Java" "C:\Program Files\Eclipse Adoptium") do (
        if not defined FOUND_JDK for /d %%J in ("%%~R\jdk-8*" "%%~R\jdk8*" "%%~R\jdk1.8*") do set "FOUND_JDK=%%~fJ"
    )
)
if not defined FOUND_JDK (
    echo [error] JDK 8/11 not found. Set JAVA_HOME to a JDK 11 installation.
    goto :fail
)
set "JAVA_HOME=%FOUND_JDK%"
echo [java] falling back to %JAVA_HOME%
:have_java
set "PATH=%QT_ANDROID%\bin;%MINGW_DIR%\bin;%JAVA_HOME%\bin;%ANDROID_SDK_ROOT%\platform-tools;%PATH%"

set "ABI=%~1"
if not defined ABI set "ABI=arm64-v8a"
if /i not "%ABI%"=="arm64-v8a" if /i not "%ABI%"=="x86_64" (
    echo [error] unsupported ABI "%ABI%" ^(arm64-v8a ^| x86_64^)
    goto :fail
)
rem arm64 keeps the historical directory; other ABIs get their own so that
rem switching ABI never reuses stale android-build/assets from the other one.
if /i "%ABI%"=="arm64-v8a" (
    set "BUILDDIR=%ROOT%\build\android_qt5"
) else (
    set "BUILDDIR=%ROOT%\build\android_qt5_%ABI%"
)

if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"
cd /d "%BUILDDIR%"
echo [qmake] generating Android Makefile for ABI=%ABI%
qmake "%SRC%\FuruiMusic.pro" -o Makefile "ANDROID_ABIS=%ABI%" || goto :fail
echo [make] compiling native library
rem NDK clang 单个翻译单元峰值可吃 1~2 GB；24 核全开在 32 GB 机器上会
rem LLVM ERROR: out of memory 直接崩（不是编译错误）。默认限 4，可用
rem FURUI_JOBS 覆盖。已编好的 obj 会增量复用，调小只是慢一点。
set "JOBS=4"
if defined FURUI_JOBS set "JOBS=%FURUI_JOBS%"
mingw32-make -f Makefile -j%JOBS% || goto :fail
set "ANDROID_BUILD=%BUILDDIR%\android-build"
echo [install] copy native lib into android-build (explicit Windows path)
rem Do NOT use Makefile's `make apk`: its apk_install_target hardcodes INSTALL_ROOT as
rem MSYS-style /G/..., which qinstall cannot resolve and silently fails the copy. Here
rem we call qinstall with an explicit Windows absolute path so
rem libFuruiMusic_%ABI%.so lands in android-build/libs/%ABI%/.
"%QT_ANDROID%\bin\qmake.exe" -install qinstall -exe "%ROOT%\bin\libFuruiMusic_%ABI%.so" "%ANDROID_BUILD%\libs\%ABI%\libFuruiMusic_%ABI%.so" || goto :fail
echo [androiddeployqt] packaging APK
"%QT_ANDROID%\bin\androiddeployqt.exe" --input "%BUILDDIR%\android-FuruiMusic-deployment-settings.json" --output "%ANDROID_BUILD%" --apk "%ANDROID_BUILD%\FuruiMusic.apk" || goto :fail

rem Ship the deliverable into bin_android_qt5 so it sits next to bin_android (Qt6)
rem and bin_android_carcompat instead of being buried in build\.
if not exist "%ROOT%\bin_android_qt5" mkdir "%ROOT%\bin_android_qt5"
set "OUT=%ROOT%\bin_android_qt5\FuruiMusic-android-qt5-%ABI%.apk"
copy /y "%ANDROID_BUILD%\FuruiMusic.apk" "%OUT%" >nul || goto :fail

echo.
echo APK output: %OUT%
echo contents  : %ANDROID_BUILD%
goto :eof
:fail
echo Android Qt5 build FAILED.
exit /b 1

:detect_java_major
rem 从 `java -version` 的 stderr 首行取版本，8 的 "1.8.0_x" 归一成 8
set "JAVA_MAJOR="
set "JRAW="
for /f "tokens=3" %%V in ('call "%~1\bin\java.exe" -version 2^>^&1 ^| findstr /i "version"') do (
    if not defined JRAW set "JRAW=%%~V"
)
if not defined JRAW goto :eof
for /f "tokens=1 delims=." %%M in ("%JRAW%") do set "JAVA_MAJOR=%%M"
if "%JAVA_MAJOR%"=="1" set "JAVA_MAJOR=8"
goto :eof
