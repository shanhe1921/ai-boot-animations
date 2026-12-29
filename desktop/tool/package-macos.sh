#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# macOS 构建与安装包打包脚本：生成已签名 .app 和拖拽安装 .dmg
# 用法：
#   ./desktop/tool/package-macos.sh              构建 .app 并打包 .dmg 安装镜像
#   ./desktop/tool/package-macos.sh --app-only   仅构建并签名 .app（供启动脚本复用）
#   ./desktop/tool/package-macos.sh --universal  构建 arm64+x86_64 通用版（需通用 Qt）
#   ./desktop/tool/package-macos.sh --clean      清理构建缓存后重新构建
set -euo pipefail

tool_dir="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$tool_dir/../.." && pwd)"
cd "$root"

app=AuraStage
app_only=0
universal=0
clean_build=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app-only) app_only=1 ;;
        --universal) universal=1 ;;
        --clean) clean_build=1 ;;
        -h|--help)
            sed -n '3,8p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            printf '未知参数：%s\n' "$1" >&2
            exit 2
            ;;
    esac
    shift
done

export PATH="/opt/homebrew/bin:/usr/local/bin:/Applications/CMake.app/Contents/bin:$PATH"
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1

fail() {
    printf '打包中止：%s\n' "$*" >&2
    exit 1
}

[[ "$OSTYPE" == darwin* ]] || fail "此脚本仅适用于 macOS。"
for tool in cmake git make clang++ codesign ditto hdiutil; do
    command -v "$tool" >/dev/null || fail "缺少 $tool，请检查 Xcode Command Line Tools 和 CMake 3.24+。"
done

version="$(sed -nE 's/^project\([^)]*VERSION[[:space:]]+([0-9.]+).*/\1/p' "$root/desktop/CMakeLists.txt" | head -n 1)"
[[ -n "$version" ]] || version="0.0.0"

machine="$(uname -m)"
case "$machine" in
    arm64) arch=arm64 ;;
    x86_64) arch=x64 ;;
    *) fail "不支持当前 Mac 架构：$machine" ;;
esac

if [[ "$universal" -eq 1 ]]; then
    cmake_archs="arm64;x86_64"
    build_tag="universal"
    required_helpers=(SteamWorkshop-arm64 SteamWorkshop-x64)
else
    cmake_archs="$machine"
    build_tag="$arch"
    required_helpers=("SteamWorkshop-$arch")
fi

build="$root/build/idea-macos-$build_tag"
sdks="$root/build/idea-sdks"
release="$root/build/release"
bundle="$release/$app.app"
dmg="$release/$app-$version-macos-$build_tag.dmg"
mkdir -p "$sdks/archives" "$release"

if [[ "$clean_build" -eq 1 && -d "$build" ]]; then
    printf '正在清理构建目录 %s …\n' "$build"
    rm -rf -- "$build"
fi

# Use private staging directories on the same volume as their destinations.
staging=
dmg_work=
dmg_dev=
dmg_mount=
cleanup_staging() {
    if [[ -n "$dmg_dev" ]]; then
        diskutil eject force "$dmg_dev" >/dev/null 2>&1 || hdiutil detach -force "$dmg_dev" >/dev/null 2>&1 || true
        dmg_dev=
        dmg_mount=
    elif [[ -n "$dmg_mount" ]]; then
        diskutil eject force "$dmg_mount" >/dev/null 2>&1 || hdiutil detach -force "$dmg_mount" >/dev/null 2>&1 || true
        dmg_mount=
    fi
    if [[ -n "$dmg_work" ]]; then
        rm -rf -- "$dmg_work"
        dmg_work=
    fi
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

printf '正在配置 %s（%s），Qt 目录为 %s …\n' "$app" "$build_tag" "$qt"
cmake -S "$root/desktop" -B "$build" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
    -DCMAKE_OSX_ARCHITECTURES="$cmake_archs" -DMACDEPLOYQT_EXECUTABLE:FILEPATH="$qt/bin/macdeployqt" \
    -U 'Qt6*_DIR' -DCMAKE_PREFIX_PATH="$qt" -DQt6_DIR="$qt/lib/cmake/Qt6" \
    -Ddotnet_sdk:FILEPATH="$dotnet"
cmake --build "$build" --target "$app" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"

# Run macdeployqt on a clean bundle and sign nested Qt binaries.
printf '正在部署并签名 %s.app …\n' "$app"
staging="$(mktemp -d "$release/.package.XXXXXXXX")"
cmake --install "$build" --config Release --prefix "$staging"
candidate="$staging/$app.app"
contents="$candidate/Contents"
[[ -x "$contents/MacOS/$app" ]] || fail "打包缺少主程序。"
for helper in "${required_helpers[@]}"; do
    [[ -x "$contents/Helpers/$helper" ]] || fail "打包缺少 Steam 下载组件：$helper"
done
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
printf '应用已就绪：%s\n' "$bundle"

if [[ "$app_only" -eq 1 ]]; then
    exit 0
fi

printf '正在生成 macOS 安装镜像 %s …\n' "$(basename "$dmg")"
icon_file="$root/desktop/icons/Cat.icns"
[[ -s "$icon_file" ]] || fail "缺少应用图标：$icon_file"

# Build and mount the temporary writable image under /tmp on the boot volume so external
# or noowners project volumes (e.g. /Volumes/...) never hit disk image attach permissions.
dmg_work="$(mktemp -d "/tmp/$app-dmg.XXXXXXXX")"
chmod 0755 "$dmg_work"
rw_dmg="$dmg_work/writable.dmg"
tmp_dmg="$dmg_work/installer.dmg"

use_diskutil_image=0
if command -v diskutil >/dev/null && diskutil image --help >/dev/null 2>&1; then
    use_diskutil_image=1
fi

if [[ "$use_diskutil_image" -eq 1 ]]; then
    app_kib="$(du -sk "$bundle" | awk '{print $1}')"
    dmg_mb="$(( (app_kib * 115 / 100 / 1024) + 64 ))"
    diskutil image create blank --format RAW --size "${dmg_mb}M" --volumeName "$app" --fs APFS "$rw_dmg" >/dev/null
    attach_out="$(diskutil image attach --nobrowse "$rw_dmg")"
else
    dmg_root="$dmg_work/$app"
    mkdir -p "$dmg_root"
    ditto "$bundle" "$dmg_root/$app.app"
    ln -s /Applications "$dmg_root/Applications"
    cp "$root/LICENSE" "$dmg_root/LICENSE.txt"
    cp "$icon_file" "$dmg_root/.VolumeIcon.icns"
    hdiutil create -volname "$app" -srcfolder "$dmg_root" -fs HFS+ -ov -format UDRW "$rw_dmg" >/dev/null
    attach_out="$(hdiutil attach -readwrite -noverify -noautoopen -nobrowse "$rw_dmg")"
fi

dmg_dev="$(awk '!found && $1 ~ /^\/dev\/disk/ { print $1; found = 1 }' <<< "$attach_out")"
dmg_mount="$(awk -F'\t' '!found && NF >= 2 { v = $NF; sub(/^[[:space:]]+/, "", v); sub(/[[:space:]]+$/, "", v); if (v ~ /^\//) { print v; found = 1 } }' <<< "$attach_out")"
if [[ -z "$dmg_mount" ]]; then
    dmg_mount="$(sed -nE 's|^.*(/Volumes/.*)$|\1|p' <<< "$attach_out" | awk '!found { sub(/[[:space:]]+$/, ""); print; found = 1 }')"
fi
[[ -n "$dmg_dev" && -n "$dmg_mount" && -d "$dmg_mount" ]] || fail "无法挂载临时磁盘镜像：$attach_out"

if [[ "$use_diskutil_image" -eq 1 ]]; then
    ditto "$bundle" "$dmg_mount/$app.app"
    ln -s /Applications "$dmg_mount/Applications"
    cp "$root/LICENSE" "$dmg_mount/LICENSE.txt"
    cp "$icon_file" "$dmg_mount/.VolumeIcon.icns"
fi

if command -v SetFile >/dev/null; then
    SetFile -a C "$dmg_mount"
else
    # Fallback: write kHasCustomIcon (0x0400) directly into com.apple.FinderInfo.
    /usr/bin/xattr -wx com.apple.FinderInfo \
        0000000000000000040000000000000000000000000000000000000000000000 "$dmg_mount"
fi
sync

if [[ "$use_diskutil_image" -eq 1 ]]; then
    diskutil eject "$dmg_dev" >/dev/null || { sleep 1; diskutil eject force "$dmg_dev" >/dev/null; }
    dmg_dev=
    dmg_mount=
    diskutil image resize --size min "$rw_dmg" >/dev/null 2>&1 || true
    diskutil image create from --format UDZO "$rw_dmg" "$tmp_dmg" >/dev/null
else
    hdiutil detach "$dmg_dev" >/dev/null || { sleep 1; hdiutil detach -force "$dmg_dev" >/dev/null; }
    dmg_dev=
    dmg_mount=
    hdiutil convert "$rw_dmg" -format UDZO -imagekey zlib-level=9 -o "$tmp_dmg" >/dev/null
fi

staging="$(mktemp -d "$release/.dmg.XXXXXXXX")"
cp "$tmp_dmg" "$staging/installer.dmg"
mv -f "$staging/installer.dmg" "$dmg"
cleanup_staging

# Apply Cat.icns to the .dmg file itself in Finder (gracefully skipped in headless environments).
/usr/bin/osascript -l JavaScript - "$icon_file" "$dmg" >/dev/null 2>&1 <<'JXA' || true
ObjC.import('AppKit');
function run(argv) {
    var img = $.NSImage.alloc.initWithContentsOfFile($(argv[0]));
    if (img && !img.isNil()) {
        $.NSWorkspace.sharedWorkspace.setIconForFileOptions(img, $(argv[1]), 0);
    }
}
JXA

dmg_size="$(du -h "$dmg" | awk '{print $1}')"
printf 'macOS 安装包已生成：%s（%s）\n' "$dmg" "$dmg_size"
