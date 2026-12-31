#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BUILD_KAIKKI_SCRIPT="${SCRIPT_DIR}/build_kaikki_db.py"

DEFAULT_ECDICT_URL="https://github.com/skywind3000/ECDICT/releases/download/1.0.28/ecdict-sqlite-28.zip"
FALLBACK_ECDICT_URL="https://sourceforge.net/projects/ecdict.mirror/files/1.0.28/ecdict-sqlite-28.zip/download"
DEFAULT_KAIKKI_URL="https://kaikki.org/dictionary/English/kaikki.org-dictionary-English.jsonl.gz"

DATA_DIR="${XDG_DATA_HOME:-${HOME}/.local/share}/ecdict"
ECDICT_DEST="${ECDICT_DB:-}"
KAIKKI_DEST="${KAIKKI_DB:-}"
ECDICT_URL="${ECDICT_URL:-}"
KAIKKI_URL="${KAIKKI_URL:-${DEFAULT_KAIKKI_URL}}"
KAIKKI_DB_URL="${KAIKKI_DB_URL:-}"
GH_PROXY="${GH_PROXY:-}"

DO_ECDICT=1
DO_KAIKKI=1
FORCE=0
KEEP_CACHE=0
EXPLICIT_KAIKKI=0

TMP_FILES=()

cleanup() {
    local rc=$?
    for f in "${TMP_FILES[@]:-}"; do
        if [[ -n "$f" && -e "$f" ]]; then
            rm -f "$f"
        fi
    done
    return "$rc"
}
trap cleanup EXIT INT TERM

log()  { printf '[ecdict] %s\n' "$*"; }
warn() { printf '[ecdict] 警告: %s\n' "$*" >&2; }
err()  { printf '[ecdict] 错误: %s\n' "$*" >&2; }

usage() {
    cat <<'EOF'
一键下载并安装 ecdict-cli 所需的离线词库（支持断点续传与原子写入）。

用法:
  ./scripts/install_db.sh [选项]

选项:
  --all                 安装 ECDICT 与 Kaikki 全部词库（默认）
  --ecdict-only         仅安装 ECDICT 中文词库 (stardict.db)
  --kaikki-only         仅安装 Kaikki 英英详版词库 (kaikki-en.db)
  -f, --force           覆盖已存在的词库文件
  --keep-cache          安装完成后保留下载的压缩包缓存
  --dir <目录>          指定词库存放目录 (默认: ${XDG_DATA_HOME:-~/.local/share}/ecdict)
  --ecdict-url <URL>    自定义 ECDICT 下载地址 (.zip / .db.gz / .db)
  --kaikki-url <URL>    自定义 Kaikki 原始 JSONL(.gz) 下载地址
  --kaikki-db-url <URL> 直接下载预构建的 kaikki-en.db (.db / .db.gz / .db.zst / .zip)
  -h, --help            显示本帮助

环境变量:
  GH_PROXY              GitHub 加速前缀，例如 GH_PROXY=https://ghfast.top/
  ECDICT_DB             自定义 stardict.db 输出路径
  KAIKKI_DB             自定义 kaikki-en.db 输出路径
  ECDICT_URL            同 --ecdict-url
  KAIKKI_URL            同 --kaikki-url
  KAIKKI_DB_URL         同 --kaikki-db-url

示例:
  ./scripts/install_db.sh                  # 一键安装 ECDICT + Kaikki
  ./scripts/install_db.sh --ecdict-only    # 仅安装基础中英词库（最快）
  GH_PROXY=https://ghfast.top/ ./scripts/install_db.sh --ecdict-only
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --all)
            DO_ECDICT=1
            DO_KAIKKI=1
            shift
            ;;
        --ecdict-only)
            DO_ECDICT=1
            DO_KAIKKI=0
            shift
            ;;
        --kaikki-only)
            DO_ECDICT=0
            DO_KAIKKI=1
            EXPLICIT_KAIKKI=1
            shift
            ;;
        -f|--force)
            FORCE=1
            shift
            ;;
        --keep-cache)
            KEEP_CACHE=1
            shift
            ;;
        --dir)
            [[ $# -ge 2 ]] || { err "--dir 需要参数"; exit 2; }
            DATA_DIR="$2"
            shift 2
            ;;
        --ecdict-url)
            [[ $# -ge 2 ]] || { err "--ecdict-url 需要参数"; exit 2; }
            ECDICT_URL="$2"
            shift 2
            ;;
        --kaikki-url)
            [[ $# -ge 2 ]] || { err "--kaikki-url 需要参数"; exit 2; }
            KAIKKI_URL="$2"
            shift 2
            ;;
        --kaikki-db-url)
            [[ $# -ge 2 ]] || { err "--kaikki-db-url 需要参数"; exit 2; }
            KAIKKI_DB_URL="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            err "未知选项: $1 (使用 -h 查看帮助)"
            exit 2
            ;;
    esac
done

[[ -n "$ECDICT_DEST" ]] || ECDICT_DEST="${DATA_DIR}/stardict.db"
[[ -n "$KAIKKI_DEST" ]] || KAIKKI_DEST="${DATA_DIR}/kaikki-en.db"
CACHE_DIR="${DATA_DIR}/.cache"

apply_gh_proxy() {
    local url="$1"
    if [[ -n "$GH_PROXY" && "$url" == https://github.com/* ]]; then
        local prefix="${GH_PROXY%/}/"
        printf '%s%s' "$prefix" "$url"
    else
        printf '%s' "$url"
    fi
}

is_valid_sqlite() {
    local file="$1"
    [[ -f "$file" ]] || return 1
    local magic
    magic="$(LC_ALL=C head -c 15 "$file" 2>/dev/null || true)"
    [[ "$magic" == "SQLite format 3" ]]
}

human_size() {
    local file="$1"
    if command -v du >/dev/null 2>&1; then
        du -h "$file" | awk '{print $1}'
    else
        stat -c '%s bytes' "$file" 2>/dev/null || echo "unknown"
    fi
}

download_file() {
    local url="$1"
    local dest="$2"
    local part="${dest}.part"

    mkdir -p "$(dirname -- "$dest")"

    if [[ -f "$dest" && "$FORCE" -eq 0 ]]; then
        log "复用本地缓存: $dest"
        return 0
    fi

    log "开始下载: $url"
    if command -v curl >/dev/null 2>&1; then
        local rc=0
        curl -fL --retry 3 --retry-delay 2 --connect-timeout 20 -C - --progress-bar \
            -o "$part" "$url" || rc=$?
        if [[ "$rc" -eq 33 ]]; then
            # HTTP range error (e.g. server doesn't support resume or stale .part)
            rm -f "$part"
            curl -fL --retry 3 --retry-delay 2 --connect-timeout 20 --progress-bar \
                -o "$part" "$url" || return 1
        elif [[ "$rc" -ne 0 ]]; then
            return "$rc"
        fi
    elif command -v wget >/dev/null 2>&1; then
        wget -c --tries=3 --timeout=20 --show-progress -O "$part" "$url" || return 1
    elif command -v python3 >/dev/null 2>&1; then
        python3 - "$url" "$part" <<'PY'
import sys, urllib.request
url, out = sys.argv[1], sys.argv[2]
req = urllib.request.Request(url, headers={"User-Agent": "ecdict-cli-installer/1.0"})
with urllib.request.urlopen(req, timeout=30) as resp, open(out, "wb") as f:
    total = resp.headers.get("Content-Length")
    total_i = int(total) if total and total.isdigit() else 0
    done = 0
    while True:
        chunk = resp.read(1024 * 1024)
        if not chunk:
            break
        f.write(chunk)
        done += len(chunk)
        if total_i:
            pct = done * 100.0 / total_i
            sys.stderr.write(f"\r  {done / 1048576:.1f} / {total_i / 1048576:.1f} MB ({pct:.1f}%)")
        else:
            sys.stderr.write(f"\r  {done / 1048576:.1f} MB")
        sys.stderr.flush()
    sys.stderr.write("\n")
PY
    else
        err "未找到 curl、wget 或 python3，无法下载文件。"
        return 1
    fi

    mv -f "$part" "$dest"
}

extract_db_from_zip() {
    local zip_file="$1"
    local out_db="$2"

    if command -v unzip >/dev/null 2>&1; then
        local member
        member="$(unzip -Z1 "$zip_file" | grep -E '(^|/)stardict\.db$' | head -n 1 || true)"
        if [[ -z "$member" ]]; then
            member="$(unzip -Z1 "$zip_file" | grep -E '\.db$' | head -n 1 || true)"
        fi
        if [[ -z "$member" ]]; then
            err "压缩包内未找到 .db 文件: $zip_file"
            return 1
        fi
        log "解压 $member ..."
        unzip -p "$zip_file" "$member" > "$out_db"
    elif command -v python3 >/dev/null 2>&1; then
        log "未检测到 unzip，改用 python3 解压 ..."
        python3 - "$zip_file" "$out_db" <<'PY'
import shutil, sys, zipfile
zip_path, out_path = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(zip_path, "r") as zf:
    names = zf.namelist()
    target = next((n for n in names if n.endswith("/stardict.db") or n == "stardict.db"), None)
    if target is None:
        target = next((n for n in names if n.endswith(".db")), None)
    if target is None:
        sys.exit("压缩包内未找到 .db 文件")
    with zf.open(target, "r") as src, open(out_path, "wb") as dst:
        shutil.copyfileobj(src, dst, length=1024 * 1024)
PY
    else
        err "需要 unzip 或 python3 来解压 $zip_file"
        return 1
    fi
}

install_db_archive() {
    local src="$1"
    local dest="$2"
    local tmp_db="${dest}.tmp.$$"
    TMP_FILES+=("$tmp_db")

    mkdir -p "$(dirname -- "$dest")"

    case "$src" in
        *.zip)
            extract_db_from_zip "$src" "$tmp_db"
            ;;
        *.gz)
            log "解压 gzip 词库 ..."
            if command -v gzip >/dev/null 2>&1; then
                gzip -dc "$src" > "$tmp_db"
            elif command -v python3 >/dev/null 2>&1; then
                python3 - "$src" "$tmp_db" <<'PY'
import gzip, shutil, sys
with gzip.open(sys.argv[1], "rb") as s, open(sys.argv[2], "wb") as d:
    shutil.copyfileobj(s, d, length=1024 * 1024)
PY
            else
                err "需要 gzip 或 python3 来解压 $src"
                return 1
            fi
            ;;
        *.zst)
            if command -v zstd >/dev/null 2>&1; then
                log "解压 zstd 词库 ..."
                zstd -dc "$src" > "$tmp_db"
            else
                err "需要 zstd 来解压 $src"
                return 1
            fi
            ;;
        *)
            cp -f "$src" "$tmp_db"
            ;;
    esac

    if ! is_valid_sqlite "$tmp_db"; then
        err "校验失败：$dest 不是有效的 SQLite 数据库文件（下载可能不完整或链接失效）。"
        rm -f "$tmp_db"
        return 1
    fi

    mv -f "$tmp_db" "$dest"
    log "已安装: $dest ($(human_size "$dest"))"
}

install_ecdict() {
    if [[ -f "$ECDICT_DEST" && "$FORCE" -eq 0 ]]; then
        if is_valid_sqlite "$ECDICT_DEST"; then
            log "ECDICT 词库已存在，跳过: $ECDICT_DEST ($(human_size "$ECDICT_DEST"))（如需重装请加 --force）"
            return 0
        else
            warn "已存在的 $ECDICT_DEST 似乎已损坏，将重新下载安装。"
        fi
    fi

    mkdir -p "$CACHE_DIR"
    local url archive ext
    if [[ -n "$ECDICT_URL" ]]; then
        url="$(apply_gh_proxy "$ECDICT_URL")"
        ext="${url%%\?*}"
        ext="${ext##*/}"
        archive="${CACHE_DIR}/${ext:-ecdict-download.zip}"
        download_file "$url" "$archive"
    else
        url="$(apply_gh_proxy "$DEFAULT_ECDICT_URL")"
        archive="${CACHE_DIR}/ecdict-sqlite-28.zip"
        if ! download_file "$url" "$archive"; then
            warn "GitHub 下载失败，尝试 SourceForge 镜像..."
            rm -f "${archive}.part"
            download_file "$FALLBACK_ECDICT_URL" "$archive"
        fi
    fi

    install_db_archive "$archive" "$ECDICT_DEST"

    if [[ "$KEEP_CACHE" -eq 0 ]]; then
        rm -f "$archive"
    fi
}

install_kaikki() {
    if [[ -f "$KAIKKI_DEST" && "$FORCE" -eq 0 ]]; then
        if is_valid_sqlite "$KAIKKI_DEST"; then
            log "Kaikki 词库已存在，跳过: $KAIKKI_DEST ($(human_size "$KAIKKI_DEST"))（如需重装请加 --force）"
            return 0
        else
            warn "已存在的 $KAIKKI_DEST 似乎已损坏，将重新安装。"
        fi
    fi

    mkdir -p "$CACHE_DIR"

    if [[ -n "$KAIKKI_DB_URL" ]]; then
        local url base archive
        url="$(apply_gh_proxy "$KAIKKI_DB_URL")"
        base="${url%%\?*}"
        base="${base##*/}"
        archive="${CACHE_DIR}/${base:-kaikki-en.db}"
        download_file "$url" "$archive"
        install_db_archive "$archive" "$KAIKKI_DEST"
        if [[ "$KEEP_CACHE" -eq 0 ]]; then
            rm -f "$archive"
        fi
        return 0
    fi

    if ! command -v python3 >/dev/null 2>&1 || ! python3 -c 'import sqlite3' >/dev/null 2>&1; then
        local msg="构建 Kaikki 词库需要带 sqlite3 模块的 python3。安装 python3 后可运行 ./scripts/install_db.sh --kaikki-only，或通过 --kaikki-db-url 直接下载预构建词库。"
        if [[ "$EXPLICIT_KAIKKI" -eq 1 ]]; then
            err "$msg"
            return 1
        fi
        warn "跳过 Kaikki（可选详版词库）：$msg"
        return 0
    fi

    if [[ ! -f "$BUILD_KAIKKI_SCRIPT" ]]; then
        err "未找到构建脚本: $BUILD_KAIKKI_SCRIPT"
        return 1
    fi

    local archive="${CACHE_DIR}/kaikki.org-dictionary-English.jsonl.gz"
    if [[ "$KAIKKI_URL" != *.gz ]]; then
        archive="${CACHE_DIR}/kaikki.org-dictionary-English.jsonl"
    fi

    log "准备安装 Kaikki 详版英英词库（下载约 400~500 MB，本地建库约 1 分钟）..."
    download_file "$KAIKKI_URL" "$archive"

    log "正在将 Kaikki JSONL 构建为 SQLite 数据库: $KAIKKI_DEST ..."
    python3 "$BUILD_KAIKKI_SCRIPT" "$archive" -o "$KAIKKI_DEST"

    if ! is_valid_sqlite "$KAIKKI_DEST"; then
        err "生成的 $KAIKKI_DEST 校验失败。"
        return 1
    fi

    if [[ "$KEEP_CACHE" -eq 0 ]]; then
        rm -f "$archive"
    fi
    log "已安装: $KAIKKI_DEST ($(human_size "$KAIKKI_DEST"))"
}

main() {
    mkdir -p "$DATA_DIR"

    if [[ "$DO_ECDICT" -eq 1 ]]; then
        install_ecdict
    fi
    if [[ "$DO_KAIKKI" -eq 1 ]]; then
        install_kaikki
    fi

    if [[ "$KEEP_CACHE" -eq 0 && -d "$CACHE_DIR" ]]; then
        rmdir "$CACHE_DIR" 2>/dev/null || true
    fi

    echo
    log "词库安装完成！"
    if [[ -f "$ECDICT_DEST" ]]; then
        log "  ECDICT: $ECDICT_DEST ($(human_size "$ECDICT_DEST"))"
    fi
    if [[ -f "$KAIKKI_DEST" ]]; then
        log "  Kaikki: $KAIKKI_DEST ($(human_size "$KAIKKI_DEST"))"
    fi

    if ! command -v dic >/dev/null 2>&1 && [[ -x "${HOME}/.local/bin/dic" ]]; then
        warn "检测到 ~/.local/bin 尚未加入 PATH，可执行："
        echo "  export PATH=\"\$HOME/.local/bin:\$PATH\""
    fi
    return 0
}

main
