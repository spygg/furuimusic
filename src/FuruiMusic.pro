# 福瑞音乐 FuruiMusic - qmake 兼容构建
# 主构建请使用 CMakeLists.txt；本文件保留用于 Qt 5.15 Android 的 APK 打包链路。
# 桌面与 Android 都只产出统一 QML 前端；Widgets 旧前端需显式 CONFIG+=legacy_widgets。
QT += core network sql multimedia qml quick quickcontrols2
CONFIG += c++14
TEMPLATE = app
# 桌面主交付已切 Qt 6（QtMultimedia 官方 FFmpeg 后端，见 scripts/build_windows.bat）。
# Qt 5 qmake 保留为兼容构建。桌面（win32 非 Android）产物默认进 build/desktop-qt5，
# 部署到 bin_qt5 由 scripts/build_windows.bat 统一完成（含 windeployqt）；
# 可用 FURUI_QT5_OUTDIR 覆盖。Android qmake 走 APK 链路，保持默认 DESTDIR。
DESTDIR = $$PWD/../bin
win32:!android: DESTDIR = $$PWD/../build/desktop-qt5
!isEmpty(FURUI_QT5_OUTDIR): DESTDIR = $$FURUI_QT5_OUTDIR
win32: CONFIG += windows

INCLUDEPATH += $$PWD
DEPENDPATH += $$PWD
msvc: QMAKE_CXXFLAGS += /utf-8

# 内嵌 QuickJS：MinGW 8.1 在 -O2 + SEH 下会让 quickjs 汇编报错（.seh_savexmm offset
# is negative），必须固定 -O1。注意 qmake 会把 QMAKE_CFLAGS_RELEASE 的 -O2 排在后面，
# 只往 QMAKE_CFLAGS 里加 -O1 会被 -O2 覆盖，所以要从 RELEASE 变量里摘掉 -O2。
# 项目里的 .c 文件只有 quickjs，因此这条只影响它。
!msvc {
    QMAKE_CFLAGS_RELEASE -= -O2
    QMAKE_CFLAGS_RELEASE += -O1
    QMAKE_CFLAGS += -O1 -std=gnu99 -D_GNU_SOURCE
    QMAKE_CFLAGS += -include $$PWD/core/3rd/quickjs/qjs_config.h
}

CORE_HEADERS += \
    core/QtCompat.h \
    core/Types.h \
    core/Pinyin.h \
    core/PinyinTable.h \
    core/Version.h \
    core/Settings.h \
    core/JsonMapper.h \
    core/HttpClient.h \
    core/UpdatePackage.h \
    core/UpdateChecker.h \
    core/SourceConfig.h \
    core/Library.h \
    core/OfflineCache.h \
    core/TrackPrefetch.h \
    core/MusicSource.h \
    core/CustomSource.h \
    core/ScriptEngine.h \
    core/ScriptSource.h \
    core/SourceManager.h \
    core/AuthManager.h \
    core/PlayerController.h \
    core/AppController.h \
    core/BrowserController.h \
    core/OpenApiServer.h \
    core/OpenApiWeb.h \
    core/Logger.h \
    core/Diagnostics.h \
    core/Feedback.h \
    core/Aes128.h \
    core/UserApi.h \
    core/NeteaseCrypto.h \
    core/QqProtocol.h \
    core/RsaPkcs1.h \
    core/KugouProtocol.h \
    core/KugouLoginCrypto.h \
    core/3rd/qrcodegen.hpp

CORE_SOURCES += \
    core/Types.cpp \
    core/Pinyin.cpp \
    core/HttpClient.cpp \
    core/UpdateChecker.cpp \
    core/SourceConfig.cpp \
    core/Library.cpp \
    core/OfflineCache.cpp \
    core/TrackPrefetch.cpp \
    core/MusicSource.cpp \
    core/CustomSource.cpp \
    core/ScriptEngine.cpp \
    core/ScriptSource.cpp \
    core/3rd/quickjs/quickjs.c \
    core/3rd/quickjs/cutils.c \
    core/3rd/quickjs/libregexp.c \
    core/3rd/quickjs/libunicode.c \
    core/3rd/quickjs/libbf.c \
    core/SourceManager.cpp \
    core/AuthManager.cpp \
    core/PlayerController.cpp \
    core/AppController.cpp \
    core/BrowserController.cpp \
    core/OpenApiServer.cpp \
    core/Logger.cpp \
    core/Diagnostics.cpp \
    core/Feedback.cpp \
    core/Aes128.cpp \
    core/UserApi.cpp \
    core/NeteaseCrypto.cpp \
    core/QqProtocol.cpp \
    core/KugouProtocol.cpp \
    core/KugouLoginCrypto.cpp \
    core/3rd/qrcodegen.cpp

HEADERS += $$CORE_HEADERS
SOURCES += $$CORE_SOURCES
RESOURCES += core/config.qrc

CONFIG(legacy_widgets) {
    # 迁移期保留：显式 qmake FuruiMusic.pro CONFIG+=legacy_widgets 才构建
    QT += widgets
    TARGET = FuruiMusicWidgets
    SOURCES += \
        legacy/widgets/main_desktop.cpp \
        legacy/widgets/MainWindow.cpp \
        legacy/widgets/Theme.cpp \
        legacy/widgets/ThemeStyle.cpp \
        legacy/widgets/PlayerWidgets.cpp \
        legacy/widgets/LoginDialog.cpp \
        legacy/widgets/SettingsDialog.cpp \
        legacy/widgets/LyricsWindow.cpp
    HEADERS += \
        legacy/widgets/MainWindow.h \
        legacy/widgets/Theme.h \
        legacy/widgets/PlayerWidgets.h \
        legacy/widgets/LoginDialog.h \
        legacy/widgets/SettingsDialog.h \
        legacy/widgets/LyricsWindow.h
} else {
    # 统一 QML 前端：桌面与 Android 共用同一入口和资源
    TARGET = FuruiMusic
    # main.cpp 在桌面分支用 QApplication + TrayController（QSystemTrayIcon/QMenu 属 Widgets）；
    # Android / iOS 走 QGuiApplication，不编译托盘源文件也不链接 widgets。
    # legacy_widgets 分支在上方已无条件 QT += widgets，这里只补 QML 分支的桌面构建。
    !android:!ios: QT += widgets
    HEADERS += ui/PlatformAdapter.h ui/ThemeManager.h ui/GlyphImageProvider.h ui/AndroidMediaSession.h
    SOURCES += ui/main.cpp ui/PlatformAdapter.cpp ui/ThemeManager.cpp ui/GlyphImageProvider.cpp ui/AndroidMediaSession.cpp
    !android:!ios: {
        HEADERS += ui/TrayController.h
        SOURCES += ui/TrayController.cpp
    }
    RESOURCES += ui/qml.qrc ui/icons/icons.qrc supportme/supportme.qrc

    # Qt5 自编译 FFmpeg 播放后端：src/scripts/build_ffmpeg_desktop.bat 产出
    # build_output/ffmpeg-qt5。检测到静态库就启用 C++ 自解码播放器，
    # 完全绕开 DirectShow；没检测到仍可构建，MV 只是给出降级说明。
    # Android 的 Qt5 qmake 链路不能链接桌面 MinGW 编译的 .a，显式排除。
    # 仅 Qt5：Qt6 主交付走 CMake（QtMultimedia FFmpeg 插件），FfmpegVideoPlayer
    # 用的 QAudioDeviceInfo 等 Qt5 API 在 Qt6 已移除，Creator 选 Qt6 kit 编
    # .pro 时若不加此门控会直接编译失败（报 QAudioDeviceInfo: No such file）。
    lessThan(QT_MAJOR_VERSION, 6) {
    !android {
    FURUI_FF_ROOT = $$(FURUI_FFMPEG_ROOT)
    isEmpty(FURUI_FF_ROOT): FURUI_FF_ROOT = $$PWD/../build_output/ffmpeg-qt5
    exists($$FURUI_FF_ROOT/lib/libavformat.a) {
        DEFINES += FURUI_HAVE_FFMPEG
        INCLUDEPATH += $$FURUI_FF_ROOT/include
        HEADERS += ui/FfmpegVideoPlayer.h
        SOURCES += ui/FfmpegVideoPlayer.cpp
        # 静态库顺序：被依赖的 avutil 放最后，再重复一次兜底循环依赖
        LIBS += -L$$FURUI_FF_ROOT/lib \
                -lavformat -lavcodec -lswscale -lswresample -lavutil -lavutil
        win32 {
            LIBS += -lws2_32 -lsecur32 -lcrypt32 -lbcrypt -lm -lz \
                    -lpsapi -ladvapi32 -lshell32 -lole32 -luser32 -lgdi32
        } else {
            LIBS += -lm -lz -lpthread -ldl
        }
        message("Qt5 FFmpeg playback backend enabled: $$FURUI_FF_ROOT")
    } else {
        message("Qt5 FFmpeg backend not found - MV falls back to DirectShow")
    }
    }
    }
    OTHER_FILES += \
        ui/qml/Main.qml \
        ui/qml/MainDesktop.qml \
        ui/qml/MainMobile.qml \
        ui/qml/TitleBar.qml \
        ui/qml/ResizeHandle.qml \
        ui/qml/GlyphIcon.qml \
        ui/qml/Backdrop.qml \
        ui/qml/LibraryPage.qml \
        ui/qml/LoginPage.qml \
        ui/qml/CaptchaField.qml \
        ui/qml/MvPage.qml \
        ui/qml/MvMedia5.qml \
        ui/qml/MvMedia5Ffmpeg.qml \
        ui/qml/MvMedia6.qml \
        ui/qml/SoftShadow.qml \
        ui/qml/Toast.qml \
        ui/qml/PactDialog.qml \
        ui/qml/PlayerPage.qml \
        ui/qml/SettingsPage.qml \
        ui/qml/PlayBar.qml \
        ui/qml/QueueDrawer.qml \
        ui/qml/CommentDrawer.qml \
        ui/qml/NavButton.qml \
        ui/qml/SongRow.qml \
        ui/qml/AlbumCard.qml \
        ui/qml/EmptyState.qml \
        ui/qml/BrowserWindow.qml \
        ui/qml/WebLoginView.qml \
        config/sources.json
}

android {
    # Qt 5 的 JNI 封装（QAndroidJniObject/QtAndroid）在独立模块里，首页返回键
    # 调 Activity.moveTaskToBack 需要它；Qt 6 走 QJniObject（QtCore 自带）。
    QT += androidextras
    FURUI_ANDROID_RELEASE_CERT = $$(FURUI_ANDROID_RELEASE_CERT_SHA256)
    isEmpty(FURUI_ANDROID_RELEASE_CERT): FURUI_ANDROID_RELEASE_CERT = $$FURUI_ANDROID_RELEASE_CERT_SHA256
    !isEmpty(FURUI_ANDROID_RELEASE_CERT) {
        !contains(FURUI_ANDROID_RELEASE_CERT, "^[0-9a-fA-F]{64}$") {
            error(FURUI_ANDROID_RELEASE_CERT_SHA256 must be a 64-character SHA-256 digest)
        }
        DEFINES += FURUI_ANDROID_RELEASE_CERT_SHA256=\\\"$$FURUI_ANDROID_RELEASE_CERT\\\"
    }
    ANDROID_PACKAGE_SOURCE_DIR = $$PWD/platform/android-qt5
    ANDROID_MIN_SDK_VERSION = 21
    ANDROID_TARGET_SDK_VERSION = 30
    # 默认 arm64-v8a；命令行可覆盖以便在 x86_64 模拟器上直跑：
    #   qmake ... "ANDROID_ABIS=x86_64"
    isEmpty(ANDROID_ABIS): ANDROID_ABIS = arm64-v8a

    # Qt 5 Android 的 HTTPS 依赖预编译 OpenSSL，可用环境变量 ANDROID_SDK_ROOT 指向 SDK
    FURUI_SSL_PRI = $$(ANDROID_SDK_ROOT)/android_openssl/openssl.pri
    exists($$FURUI_SSL_PRI): include($$FURUI_SSL_PRI)
}

# Windows 可执行文件图标（MinGW/VS 都用 windres 编译本 rc，把 app.ico 嵌进 exe）。
# CMake 走 app.rc.in（绝对路径），这里是 qmake 用的相对路径版本。
win32 {
    RC_FILE = $$PWD/ui/icons/app.rc

    # Qt 5.15.2 的 Windows 二进制基于 OpenSSL 1.1（不是 3.x），Qt 安装包不带这套 DLL，
    # 缺了它 QtNetwork 的所有 HTTPS 请求报 "TLS initialization failed"。运行库随仓库
    # 放在 src/thirdparty/openssl1.1/，链接后拷到目标目录；CMake 构建由
    # cmake/FuruiOpenssl.cmake 做同一件事（Qt 6 用 Schannel，不需要）。
    FURUI_OPENSSL_LIBS = $$PWD/thirdparty/openssl1.1
    contains(QT_ARCH, x86_64) {
        # 不用 foreach：Qt 5 的 qmake 不认（会报 'foreach' is not a recognized test function）
        exists($$FURUI_OPENSSL_LIBS/libssl-1_1-x64.dll) {
            QMAKE_POST_LINK += $$QMAKE_COPY $$shell_path($$FURUI_OPENSSL_LIBS/libssl-1_1-x64.dll) $$shell_path($$DESTDIR) $$escape_expand(\n\t)
        }
        exists($$FURUI_OPENSSL_LIBS/libcrypto-1_1-x64.dll) {
            QMAKE_POST_LINK += $$QMAKE_COPY $$shell_path($$FURUI_OPENSSL_LIBS/libcrypto-1_1-x64.dll) $$shell_path($$DESTDIR) $$escape_expand(\n\t)
        }
    } else {
        message("32-bit build: src/thirdparty/openssl1.1 only ships x64 OpenSSL runtime, skipping copy")
    }
}

# Google Breakpad 崩溃转储：复用 breakpad.pri 编译平台 client + crashhandler.cpp。
# Android 上 CrashHandler 自行门控为 no-op，且其 linux client 汇编（breakpad_getcontext.S）
# 对 Android 工具链不友好，故显式排除；macOS 无 client 源码同样排除。
# 接入后 main.cpp 在 FURUI_HAVE_BREAKPAD 宏下安装 handler，崩溃写出 minidump 到
# <应用数据目录>/crashes（CMake 构建由 cmake/FuruiBreakpad.cmake 做同样的事）。
# 注意：breakpad 源码体积约 30M，按约定不入库——新克隆的仓库这里自动跳过
# （必须用 exists() 守卫，qmake 对缺失的 include() 只告警不中断，DEFINES 若无条件
# 置位会让 main.cpp 的 #include "thirdparty/breakpad/crashhandler.h" 直接编译失败），
# 与 CMake 侧「源码缺失 WARNING 后跳过」的行为对齐。
exists($$PWD/thirdparty/breakpad/breakpad.pri) {
    !android:!macx {
        include($$PWD/thirdparty/breakpad/breakpad.pri)
        DEFINES += FURUI_HAVE_BREAKPAD
        win32: LIBS += -ldbghelp -lversion
    }
} else {
    message("breakpad sources not found - crash dump reporting disabled")
}
