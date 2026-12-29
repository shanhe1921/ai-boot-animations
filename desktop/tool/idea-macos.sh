#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Invoked from the IDEA Shell Script run configuration on macOS.
set -euo pipefail

cd "$(dirname "$0")/.."
root="$PWD"
app=CodexAntigravityBootAnimation
launch_path="$PATH"
export PATH="/opt/homebrew/bin:/usr/local/bin:/Applications/CMake.app/Contents/bin:$PATH"
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1

fail() {
    printf '启动中止：%s\n' "$*" >&2
    exit 1
}

[[ "$OSTYPE" == darwin* ]] || fail "此 IDEA 配置适用于 macOS。"
for tool in cmake git make clang++ codesign; do
    command -v "$tool" >/dev/null || fail "缺少 $tool，请检查 Xcode 和 CMake 3.24+。"
done

machine="$(uname -m)"
case "$machine" in
    arm64) arch=arm64 ;;
    x86_64) arch=x64 ;;
    *) fail "不支持当前 Mac 架构。" ;;
esac
build="$root/build/idea-macos-$arch"
sdks="$root/build/idea-sdks"
release="$root/build/release"
bundle="$release/$app.app"
mkdir -p "$sdks/archives" "$release"

# Use private staging directories on the same volume as their destinations.
staging=
cleanup_staging() {
    [[ -n "$staging" ]] || return 0
    if [[ -d "$staging/previous.app" && ! -e "$bundle" ]]; then
        mv "$staging/previous.app" "$bundle" || {
            printf '上一次的应用保留在 %s/previous.app\n' "$staging" >&2
            return 1
        }
    fi
    rm -rf -- "$staging"
    staging=
}
trap cleanup_staging EXIT

check_archive() {
    printf '%s  %s\n' "$3" "$1" | /usr/bin/shasum -a "$2" --check -
}

download_sdk() {
    local label="$1" url="$2" bits="$3" checksum="$4" destination="$5" required="$6"
    local archive="$sdks/archives/${url##*/}"
    [[ ! -e "$destination" ]] || fail "工具目录不完整，请检查 $destination"
    staging="$(mktemp -d "$sdks/.download.XXXXXXXX")"
    if [[ ! -f "$archive" ]] || ! check_archive "$archive" "$bits" "$checksum"; then
        printf '正在下载 %s …\n' "$label"
        /usr/bin/curl --fail --location --proto '=https' --retry 3 --connect-timeout 30 \
            --output "$staging/archive" "$url"
        check_archive "$staging/archive" "$bits" "$checksum"
        mv -f "$staging/archive" "$archive"
    fi
    printf '正在解压 %s …\n' "$label"
    (
        mkdir "$staging/payload"
        cd "$staging/payload"
        cmake -E tar xf "$archive"
        [[ -f "$required" ]] || fail "$label 解压后缺少 $required，已保留校验通过的压缩包。"
    )
    mv "$staging/payload" "$destination"
    cleanup_staging
}

qt_cache="$sdks/qt-6.11.3"
qt_config=lib/cmake/Qt6/Qt6Config.cmake
qt="${QT_ROOT:-}"
if [[ -z "$qt" ]]; then
    # The standalone qtbase archive starts at bin/ and lib/. Installer kits have a macos/ prefix.
    for prefix in "$qt_cache" "$HOME"/Qt/6.11.*/macos "$qt_cache/6.11.3/macos"; do
        if [[ -f "$prefix/$qt_config" && -x "$prefix/bin/macdeployqt" && -f "$prefix/plugins/platforms/libqcocoa.dylib" ]]; then
            qt="$prefix"
            break
        fi
    done
fi
if [[ -z "$qt" ]]; then
    repository=https://download.qt.io/online/qtsdkrepository/mac_x64/desktop/qt6_6113/qt6_6113/qt.qt6.6113.clang_64
    download_sdk "Qt Base 6.11.3" \
        "$repository/6.11.3-0-202610220312qtbase-MacOS-MacOS_15-Clang-MacOS-MacOS_15-X86_64-ARM64.7z" \
        256 fb9e4a68f2d217dcea330208a79b087b3f729cc7118ff2ca40be193cf80c7606 \
        "$qt_cache" "$qt_config"
    qt="$qt_cache"
fi
[[ -f "$qt/$qt_config" ]] || fail "请将 QT_ROOT 指向包含 $qt_config 的 Qt 6.11 目录。"
[[ -x "$qt/bin/macdeployqt" && -f "$qt/plugins/platforms/libqcocoa.dylib" ]] ||
    fail "Qt 缺少 macdeployqt 或 Cocoa 平台插件，请检查 $qt。"
if [[ "$qt" == "$qt_cache" && ! -f "$qt/bin/qt.conf" ]]; then
    printf '[Paths]\nPrefix = ..\n' > "$qt/bin/qt.conf"
fi

dotnet=
for candidate in "${DOTNET_ROOT:+$DOTNET_ROOT/dotnet}" "$(command -v dotnet || true)" \
    "$HOME/.dotnet/dotnet" /usr/local/share/dotnet/dotnet /opt/homebrew/opt/dotnet@10/bin/dotnet \
    "$sdks/dotnet-10.0.405-$arch/dotnet"; do
    if [[ -x "$candidate" ]] && "$candidate" --list-sdks | grep '^10\.' >/dev/null; then
        dotnet="$candidate"
        break
    fi
done
if [[ -z "$dotnet" ]]; then
    if [[ "$arch" == arm64 ]]; then
        sha=4930fde3d05c805ea811953d18fdad639dc5b06d865a24a5cbfa19552ec136b5cd30795d73c9cac5df4ec7e3f8c9236df154d2edb3ee3adbee0156f674cf4543
    else
        sha=7bfabbb3225bf94932bbc22e2bd736b4198c4411845de25e0f20c890acc018d3748932e243110a378d328e4fef46869e484d74078b180fbf596f5ded22db77e5
    fi
    download_sdk ".NET SDK 10.0.405" \
        "https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.405/dotnet-sdk-10.0.405-osx-$arch.tar.gz" \
        512 "$sha" "$sdks/dotnet-10.0.405-$arch" dotnet
    dotnet="$sdks/dotnet-10.0.405-$arch/dotnet"
fi
[[ -x "$dotnet" ]] || fail "找不到 .NET 10 SDK，请检查 DOTNET_ROOT。"
if [[ "$dotnet" != "${DOTNET_ROOT:-}/dotnet" ]]; then unset DOTNET_ROOT; fi
if [[ "$dotnet" == "$sdks/"* ]]; then export DOTNET_ROOT="${dotnet%/dotnet}"; fi
export PATH="$qt/bin:$(dirname "$dotnet"):$PATH"
unset DESTDIR QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH DYLD_FRAMEWORK_PATH DYLD_LIBRARY_PATH

printf '正在配置 %s（%s），Qt 目录为 %s …\n' "$app" "$machine" "$qt"
cmake -S "$root/desktop" -B "$build" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
    -DCMAKE_OSX_ARCHITECTURES="$machine" -DMACDEPLOYQT_EXECUTABLE:FILEPATH="$qt/bin/macdeployqt" \
    -U 'Qt6*_DIR' -DCMAKE_PREFIX_PATH="$qt" -DQt6_DIR="$qt/lib/cmake/Qt6" \
    -Ddotnet_sdk:FILEPATH="$dotnet"
cmake --build "$build" --target "$app" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"

# The install script runs macdeployqt on a clean bundle and signs nested Qt code.
# Keep the incremental build tree and the last good release intact on deployment failure.
printf '正在打包并签名 %s.app …\n' "$app"
staging="$(mktemp -d "$release/.package.XXXXXXXX")"
cmake --install "$build" --config Release --prefix "$staging"
candidate="$staging/$app.app"
contents="$candidate/Contents"
[[ -x "$contents/MacOS/$app" && -x "$contents/Helpers/SteamWorkshop-$arch" ]] ||
    fail "打包缺少主程序或当前架构的 Steam 下载组件。"
for module in QtCore QtGui QtNetwork QtWidgets; do
    file="Frameworks/$module.framework/$module"
    [[ -s "$contents/$file" ]] || fail "部署缺少 $file，请检查 macdeployqt 输出。"
done
for file in PlugIns/platforms/libqcocoa.dylib Resources/qt.conf Resources/Cat.icns; do
    [[ -s "$contents/$file" ]] || fail "打包缺少 $file。"
done
/usr/bin/codesign --force --sign - "$candidate"
/usr/bin/codesign --verify --deep --strict "$candidate"

if [[ -e "$bundle" || -L "$bundle" ]]; then
    [[ -d "$bundle" && ! -L "$bundle" && -f "$bundle/Contents/MacOS/$app" ]] ||
        fail "目标位置已有其他文件，未覆盖 $bundle。"
    mv "$bundle" "$staging/previous.app"
fi
mv "$candidate" "$bundle"
cleanup_staging
export PATH="$launch_path"
if [[ "$dotnet" == "$sdks/"* ]]; then unset DOTNET_ROOT; fi
printf '正在启动 %s，如旧版仍在菜单栏运行，请先退出旧版。\n' "$bundle"
exec "$bundle/Contents/MacOS/$app"
