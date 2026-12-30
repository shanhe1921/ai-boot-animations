#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# macOS 一键增量编译并启动脚本
# 用法：
#   ./desktop/tool/run-macos.sh [应用参数...]
#   ./desktop/tool/run-macos.sh --no-build [应用参数...]   跳过编译，直接启动已打包成品
#   ./desktop/tool/run-macos.sh --clean [应用参数...]      清理构建目录后重新编译并启动
set -euo pipefail

tool_dir="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$tool_dir/../.." && pwd -P)"
app=AuraStage
cache="$root/build/.aurastage.noindex"
ready="$cache/ready"
bundle="$ready/$app.app"
payload="$ready/$app.payload"
no_build=0
clean_build=0
app_args=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --no-build) no_build=1 ;;
        --clean) clean_build=1 ;;
        -h|--help)
            sed -n '3,7p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        --)
            shift
            app_args+=("$@")
            break
            ;;
        *)
            app_args+=("$1")
            ;;
    esac
    shift
done

if [[ "$no_build" -eq 0 ]]; then
    pkg_args=(--app-only)
    if [[ "$clean_build" -eq 1 ]]; then pkg_args+=(--clean); fi
    "$tool_dir/package-macos.sh" "${pkg_args[@]}"
elif [[ -L "$root/build" || -L "$cache" || -L "$ready" || -L "$bundle" ]]; then
    printf '启动中止：应用缓存路径不能是符号链接。\n' >&2
    exit 1
elif [[ ! -e "$bundle" && -d "$payload" && ! -L "$payload" && -x "$payload/Contents/MacOS/$app" ]]; then
    # Restore the bundle name only when explicitly launching the signed build.
    mv -n "$payload" "$bundle"
fi

[[ -x "$bundle/Contents/MacOS/$app" ]] || {
    printf '启动中止：找不到可执行文件 %s，请先去掉 --no-build 执行编译。\n' "$bundle/Contents/MacOS/$app" >&2
    exit 1
}

printf '正在启动 %s，如旧版仍在菜单栏运行，请先退出旧版。\n' "$bundle"
if [[ ${#app_args[@]} -gt 0 ]]; then
    exec "$bundle/Contents/MacOS/$app" "${app_args[@]}"
else
    exec "$bundle/Contents/MacOS/$app"
fi
