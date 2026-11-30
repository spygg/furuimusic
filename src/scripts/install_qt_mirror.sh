#!/usr/bin/env bash
# ============================================================================
# Qt 6.8+ 在线仓库镜像安装器（绕过 aqtinstall，bash 版）
#
# 为什么需要它（参照 QtRemoteDesktop 的 install_qt_mirror.ps1）：
#  - Qt 6.11+ 桌面仓库布局从 <host>_x86/desktop/qt6_693/qt6_693/Updates.xml
#    改为 qt6_6111/qt6_6111_mingw/Updates.xml，aqtinstall 3.3.0（install-qt-action
#    默认 pin）仍按旧路径构造 URL，报 "Failed to locate XML data"；
#  - Android kit 自 Qt 6.8 起从 <host>_x86/android 移到 all_os/android/，
#    旧树只服务到 6.7.x 且内容已清空（aqt list-qt linux android --arch 全部
#    报 "No architectures available"，CI 上就是 Android job 的
#    "No latest version available for this request"）。
#
# 做法：直接读目标 group 的 Updates.xml，按 <DownloadableArchives> 逐个下载
# 7z 包，对照 .sha1 校验后解包到 <Operation name="Extract"> 声明的目标目录
# （@TargetDir@ 即安装根）。需要 curl + 7z（Ubuntu: p7zip-full）+ python3。
#
# 用法：
#   install_qt_mirror.sh --version 6.8.3 --outdir "$RUNNER_TEMP/Qt"
#   # 产物：<outdir>/<version>/android_arm64_v8a  （arm64-v8a 全套 + qtmultimedia）
#
#   install_qt_mirror.sh --version 6.11.1 --outdir "$RUNNER_TEMP/Qt" --components HostLinux
#   # 产物：<outdir>/<version>/gcc_64  （Linux x86_64 host kit，供 Android 交叉编译
#   # 作 QT_HOST_PATH：qtbase/qtdeclarative/qttools 的 host 工具 moc/qmlcachegen/qsb）
#
#   install_qt_mirror.sh --version 6.11.1 --outdir "$RUNNER_TEMP/Qt" --components DesktopWindows
#   # 产物：<outdir>/<version>/mingw_64   （Windows 桌面 kit + qtmultimedia + qtwebview）
#   install_qt_mirror.sh --version 6.11.1 --outdir "$RUNNER_TEMP/Qt" --components DesktopLinux
#   # 产物：<outdir>/<version>/gcc_64     （Linux 桌面 kit + qtmultimedia + qtshadertools）
#   install_qt_mirror.sh --version 6.11.1 --outdir "$RUNNER_TEMP/Qt" --components DesktopMac
#   # 产物：<outdir>/<version>/macos      （macOS 桌面 kit + qtmultimedia + qtshadertools）
#
# 桌面三件套与 Android 一样受 aqtinstall 新布局影响（qt6_6111/qt6_6111_mingw/），
# 所以 CI 的 Windows/Linux/macOS job 也走本脚本，保证与本地主交付同为 6.11.1。
#
# 注意：Qt 6.11 的 Linux desktop 包解包目标是 @TargetDir@/<ver>/gcc_64（不再是
# linux_gcc_64 子目录）；Android 包目标仍是 @TargetDir@/<ver>/android_arm64_v8a。
# ============================================================================
set -euo pipefail

# 统一错误出口：GitHub Actions 会把 ::error:: 变成 annotation（公开可见），
# 本地跑只是普通文本。CI 失败时靠它把真实原因留在 run 页面上，不用翻几万行日志。
die() { echo "::error::[qt-mirror] $*" >&2; exit 1; }

VERSION=''
OUTDIR=''
COMPONENTS_ARG=''
MIRROR='https://download.qt.io/online/qtsdkrepository'
# Android=基础 arm64-v8a kit；Multimedia=qt.qt6.*.addons.qtmultimedia（本项目 MV/播放依赖）
COMPONENTS='Android,Multimedia,WebView'
RETRIES=3

while [ $# -gt 0 ]; do
    case "$1" in
        --version) VERSION="$2"; shift 2 ;;
        --outdir)  OUTDIR="$2";  shift 2 ;;
        --components) COMPONENTS_ARG="$2"; shift 2 ;;
        --mirror)  MIRROR="$2";  shift 2 ;;
        *) die "未知参数 '$1'" ;;
    esac
done
[ -n "$COMPONENTS_ARG" ] && COMPONENTS="$COMPONENTS_ARG"
echo "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+(\.[0-9]+)?$' \
    || { die "版本号不合法: '$VERSION'"; }
[ -n "$OUTDIR" ] || { die "需要 --outdir"; }

SEVENZ="$(command -v 7z || command -v 7za || command -v 7zr || true)"
# Windows runner 装了 7-Zip 但可能不在 Git Bash 的 PATH 上，按默认安装位置补探测。
# 用 -f 而不是 -x：MSYS 对 .exe 的可执行位判断并不可靠，文件在就能跑。
if [ -z "$SEVENZ" ]; then
    for cand in "/c/Program Files/7-Zip/7z.exe" "/c/Program Files (x86)/7-Zip/7z.exe" \
                "C:/Program Files/7-Zip/7z.exe" \
                "/c/ProgramData/chocolatey/bin/7z.exe" \
                "${LOCALAPPDATA:-/nonexistent}/Programs/7-Zip/7z.exe"; do
        if [ -f "$cand" ]; then SEVENZ="$cand"; break; fi
    done
fi
[ -n "$SEVENZ" ] || die "找不到 7z（Ubuntu: apt-get install p7zip-full；macOS: brew install p7zip；Windows: 装 7-Zip；已试 PATH 与 Program Files/Chocolatey/LOCALAPPDATA 默认路径）"

# python3 / python 都行，但必须真的能跑：Windows 上 python3.exe 常是应用商店
# 存根（存在、可 command -v，执行却返回错误），直接拿它会在这里静默失败。
PY=''
for cand in python3 python py; do
    if command -v "$cand" >/dev/null 2>&1 \
       && "$cand" -c 'import sys, re, json; sys.exit(0 if sys.version_info[0] == 3 else 1)' >/dev/null 2>&1; then
        PY="$cand"; break
    fi
done
[ -n "$PY" ] || die "需要可用的 Python 3 解析 Updates.xml（Windows 商店存根 python3.exe 不算）"
PY_PATH="$(command -v "$PY")"
PY_VER="$("$PY" -V 2>&1 | tr -d '\r')"
echo "[qt-mirror] python   : $PY_PATH ($PY_VER)"

NO_DOTS="${VERSION//./}"
DL="$OUTDIR/_downloads"
mkdir -p "$DL"

fetch() { # fetch <url> <dest>
    local i
    for i in $(seq 1 "$RETRIES"); do
        if curl -sSL --fail --connect-timeout 30 --retry 2 -o "$2" "$1"; then
            return 0
        fi
        echo "[qt-mirror] 下载失败($i/$RETRIES): $1" >&2
        rm -f "$2"
        sleep $((5 * i))
    done
    return 1
}

# install_group <groupUrl> <packageName> <defaultTarget>
install_group() {
    local groupUrl="$1" pkg="$2" defaultTarget="$3"
    local xml="$DL/$(echo "$pkg" | tr -c 'A-Za-z0-9._-' '_').Updates.xml"
    fetch "$groupUrl/Updates.xml" "$xml" \
        || { die "无法获取 $groupUrl/Updates.xml"; }

    # 解析出 (版本号, 归档名, 解包目标) 三元组；@TargetDir@ 是安装根
    "$PY" - "$xml" "$pkg" "$defaultTarget" "$OUTDIR" > "$DL/plan.txt" <<'PY'
import re, sys
xml_path, pkg, default_target, outdir = sys.argv[1:5]
xml = open(xml_path, encoding="utf-8").read()
m = re.search(r'<Name>' + re.escape(pkg) + r'</Name>(.*?)</PackageUpdate>', xml, re.S)
if not m:
    sys.stderr.write("::error::[qt-mirror] 包 %s 不在该 group（Qt 版本或仓库布局变了？）\n" % pkg)
    sys.exit(2)
blk = m.group(1)
ver = re.search(r'<Version>([^<]+)</Version>', blk).group(1)
archives = [a.strip() for a in
            re.search(r'<DownloadableArchives>([^<]+)</DownloadableArchives>', blk).group(1).split(',')
            if a.strip()]
targets = {}
for op in re.findall(r'<Operation name="Extract">(.*?)</Operation>', blk, re.S):
    args = re.findall(r'<Argument>([^<]*)</Argument>', op)
    if len(args) >= 2:
        targets[args[1]] = args[0]
for a in archives:
    t = default_target
    if a in targets:
        t = targets[a].replace("@TargetDir@", outdir)
    print(ver + "\t" + a + "\t" + t)
PY

    # Windows python 的 print 是 \r\n 结尾，目标路径尾部会带 \r，必须剥掉
    tr -d '\r' < "$DL/plan.txt" > "$DL/plan.unix.txt" && mv "$DL/plan.unix.txt" "$DL/plan.txt"
    local n=0 total
    total="$(wc -l < "$DL/plan.txt")"
    while IFS=$'\t' read -r ver archive target; do
        n=$((n + 1))
        local url="$groupUrl/$pkg/$ver$archive"
        local dest="$DL/$archive"
        echo "[qt-mirror] [$n/$total] $archive"
        fetch "$url" "$dest" || { die "下载失败 $url"; }
        # sha1 校验：镜像侧发布 <archive>.sha1，取不到即失败而非跳过
        fetch "$url.sha1" "$dest.sha1" || { die "无法获取校验文件 $url.sha1"; }
        local expect actual
        expect="$(awk '{print tolower($1)}' "$dest.sha1" | tr -d '\\\r')"
        # 从 stdin 读：Git for Windows 的 sha1sum 在带盘符/反斜杠的路径上会把
        # 文件名转义，并在哈希前补一个 `\`（输出形如 \abc123  path\\to\\file），
        # 直接 awk $1 会拿到 "\abc123" 与期望值永久不等；stdin 模式无文件名，
        # 也不会触发转义。macOS 没有 sha1sum，只有 shasum -a 1。
        if [ "$(uname -s)" = "Darwin" ]; then
            actual="$(shasum -a 1 < "$dest" | awk '{print $1}')"
        else
            actual="$(sha1sum < "$dest" | awk '{print $1}')"
        fi
        rm -f "$dest.sha1"
        [ "$expect" = "$actual" ] || { die "SHA1 不匹配 $archive (期望 $expect, 实际 $actual)"; }
        mkdir -p "$target"
        # 7z 是原生程序：Git Bash 下 "-o/d/a/..." 这种以 '-' 开头的参数不会被 MSYS
        # 自动转成盘符路径，必须自己 cygpath 一下（Linux/macOS 上原样透传）。
        if command -v cygpath >/dev/null 2>&1; then
            "$SEVENZ" x "-o$(cygpath -w "$target")" -y "$dest" >/dev/null
        else
            "$SEVENZ" x "-o$target" -y "$dest" >/dev/null
        fi
        rm -f "$dest"
    done < "$DL/plan.txt"
    rm -f "$DL/plan.txt"
    echo "[qt-mirror] $pkg 安装完成（$total 个归档）"
}

echo "[qt-mirror] 版本     : $VERSION"
echo "[qt-mirror] 安装根   : $OUTDIR"
echo "[qt-mirror] 镜像     : $MIRROR"
echo "[qt-mirror] 组件     : $COMPONENTS"
echo "[qt-mirror] 系统     : $(uname -srm 2>/dev/null || echo unknown)"
echo "[qt-mirror] 7z       : $SEVENZ"

for c in $(echo "$COMPONENTS" | tr ',' ' '); do
    case "$c" in
        Android)
            group="$MIRROR/all_os/android/qt6_$NO_DOTS/qt6_${NO_DOTS}_arm64_v8a"
            install_group "$group" "qt.qt6.$NO_DOTS.android_arm64_v8a" \
                "$OUTDIR/$VERSION/android_arm64_v8a"
            [ -f "$OUTDIR/$VERSION/android_arm64_v8a/bin/qt-cmake" ] \
                || { die "未找到 qt-cmake，Android kit 安装不完整"; }
            ;;
        Multimedia)
            group="$MIRROR/all_os/android/qt6_$NO_DOTS/qt6_${NO_DOTS}_arm64_v8a"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtmultimedia.android_arm64_v8a" \
                "$OUTDIR/$VERSION/android_arm64_v8a"
            find "$OUTDIR/$VERSION/android_arm64_v8a" -name 'Qt6MultimediaConfig.cmake' | grep -q . \
                || { die "未找到 Qt6MultimediaConfig.cmake"; }
            ;;
        WebView)
            # 内置浏览器（QtWebView）Android 后端：C++ 模块 + 系统 WebView 桥接。
            # CMakeLists 已把 WebView 设为可选（缺失则降级外部浏览器导入），但这里
            # 装上能让 Android 发布包保留应用内登录等内置浏览器能力。
            group="$MIRROR/all_os/android/qt6_$NO_DOTS/qt6_${NO_DOTS}_arm64_v8a"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtwebview.android_arm64_v8a" \
                "$OUTDIR/$VERSION/android_arm64_v8a"
            find "$OUTDIR/$VERSION/android_arm64_v8a" -name 'Qt6WebViewConfig.cmake' | grep -q . \
                || { die "未找到 Qt6WebViewConfig.cmake（内置浏览器将不可用）"; }
            ;;
        HostLinux)
            # Android 交叉编译的 host kit（QT_HOST_PATH）。Qt 6.11 起基础桌面包在
            # linux_x64/desktop/qt6_<ver>/qt6_<ver>/ 组里，包名 qt.qt6.<ver>.linux_gcc_64；
            # 解包目标 @TargetDir@/<ver>/gcc_64（基础包含 qtbase/qtdeclarative/qttools，
            # moc/qmlcachegen 等 host 工具都在里面，交叉编译够用）。
            group="$MIRROR/linux_x64/desktop/qt6_$NO_DOTS/qt6_${NO_DOTS}"
            install_group "$group" "qt.qt6.$NO_DOTS.linux_gcc_64" \
                "$OUTDIR/$VERSION/gcc_64"
            # Qt 6.11 的 Linux 包里 qmlcachegen 在 libexec/（bin/ 只有 qmltc），
            # 6.8 及更早在 bin/：两个位置都认，避免按版本写死路径。
            if [ ! -f "$OUTDIR/$VERSION/gcc_64/bin/qmlcachegen" ] \
               && [ ! -f "$OUTDIR/$VERSION/gcc_64/libexec/qmlcachegen" ]; then
                die "未找到 qmlcachegen（bin/ 与 libexec/ 都没有），host kit 安装不完整"
            fi
            # 注：基础包不含 qtshadertools（qsb），交叉编译 QML 只需 qmlcachegen，
            # qsb 仅 Quick Compiler / 运行时着色器编译才用得到，本项目用不上。
            ;;
        DesktopWindows)
            # Windows 桌面主交付 kit：win64_mingw（配套 MinGW 13.1 工具链由 CI 另装）。
            # 基础包只含 qtbase/qtdeclarative/qtsvg/qttools，qtmultimedia（MV/播放）
            # 与 qtwebview（内置浏览器）都是 addon，必须显式装。
            group="$MIRROR/windows_x86/desktop/qt6_$NO_DOTS/qt6_${NO_DOTS}_mingw"
            install_group "$group" "qt.qt6.$NO_DOTS.win64_mingw" \
                "$OUTDIR/$VERSION/mingw_64"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtmultimedia.win64_mingw" \
                "$OUTDIR/$VERSION/mingw_64"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtwebview.win64_mingw" \
                "$OUTDIR/$VERSION/mingw_64"
            # 三条腿装同一组 addon（qtshadertools 提供 qsb），避免某个平台缺工具
            # 才在 CI 上第一次暴露问题。
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtshadertools.win64_mingw" \
                "$OUTDIR/$VERSION/mingw_64"
            [ -f "$OUTDIR/$VERSION/mingw_64/bin/windeployqt.exe" ] \
                || { die "未找到 windeployqt.exe，Windows kit 不完整"; }
            find "$OUTDIR/$VERSION/mingw_64" -name 'Qt6MultimediaConfig.cmake' | grep -q . \
                || { die "未找到 Qt6MultimediaConfig.cmake"; }
            ;;
        DesktopLinux)
            # Linux 桌面 kit：解包目标 <ver>/gcc_64（与 Android 的 HostLinux 同目录规则）。
            group="$MIRROR/linux_x64/desktop/qt6_$NO_DOTS/qt6_${NO_DOTS}"
            install_group "$group" "qt.qt6.$NO_DOTS.linux_gcc_64" \
                "$OUTDIR/$VERSION/gcc_64"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtmultimedia.linux_gcc_64" \
                "$OUTDIR/$VERSION/gcc_64"
            # linuxdeploy-plugin-qt 扫描 QML 依赖时会碰 qtquick 的着色器工具链，
            # 缺 qtshadertools 会告警；基础包不含它，显式补上。
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtshadertools.linux_gcc_64" \
                "$OUTDIR/$VERSION/gcc_64"
            [ -x "$OUTDIR/$VERSION/gcc_64/bin/qmake" ] \
                || { die "未找到 qmake，Linux kit 安装不完整"; }
            ;;
        DesktopMac)
            # macOS kit 解包目标固定为 <ver>/macos（clang_64 只是包名）。
            group="$MIRROR/mac_x64/desktop/qt6_$NO_DOTS/qt6_${NO_DOTS}"
            install_group "$group" "qt.qt6.$NO_DOTS.clang_64" \
                "$OUTDIR/$VERSION/macos"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtmultimedia.clang_64" \
                "$OUTDIR/$VERSION/macos"
            install_group "$group" "qt.qt6.$NO_DOTS.addons.qtshadertools.clang_64" \
                "$OUTDIR/$VERSION/macos"
            [ -x "$OUTDIR/$VERSION/macos/bin/macdeployqt" ] \
                || { die "未找到 macdeployqt，macOS kit 安装不完整"; }
            ;;
        *) die "未知组件 '$c'（支持: Android, Multimedia, WebView, HostLinux, DesktopWindows, DesktopLinux, DesktopMac）" ;;
    esac
done

echo "[qt-mirror] 全部组件已安装到 $OUTDIR"
