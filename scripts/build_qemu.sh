#!/bin/bash
# scripts/build_qemu.sh - Build the QEMU emulator with the GPU device

set -e
source "$(dirname "$0")/common.sh"

BUILD_TYPE_ARG=""
GPU_DEFINES=()
MARCH="native"

while [ $# -gt 0 ]; do
    case "$1" in
        --gpu-define)
            if [ $# -lt 2 ]; then
                log_error "--gpu-define requires an argument (NAME or NAME=VALUE)"
                exit 1
            fi
            GPU_DEFINES+=("$(format_define_flag "$2")")
            shift 2
            ;;
        --gpu-define=*)
            GPU_DEFINES+=("$(format_define_flag "${1#--gpu-define=}")")
            shift
            ;;
        --march)
            if [ $# -lt 2 ]; then
                log_error "--march requires an argument (e.g. native, x86-64-v3)"
                exit 1
            fi
            MARCH="$2"
            shift 2
            ;;
        --march=*)
            MARCH="${1#--march=}"
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [DEBUG|RELEASE] [--march ARCH] [--gpu-define NAME[=VALUE]]..."
            exit 0
            ;;
        DEBUG|debug|RELEASE|release)
            BUILD_TYPE_ARG="$1"
            shift
            ;;
        *)
            log_error "Unknown argument: $1"
            echo "Usage: $0 [DEBUG|RELEASE] [--march ARCH] [--gpu-define NAME[=VALUE]]..." >&2
            exit 1
            ;;
    esac
done

if [[ ! "$MARCH" =~ ^[A-Za-z0-9._-]+$ ]]; then
    log_error "Invalid --march value: '$MARCH'"
    exit 1
fi

BUILD_TYPE="$(parse_build_type "$BUILD_TYPE_ARG")"
LAST_TYPE="$(get_last_build_type)"
GPU_CFLAGS="${GPU_DEFINES[*]}"
LAST_QEMU_DEFINES="$(get_last_defines "$QEMU_DEFINES_MARKER_FILE")"
LAST_QEMU_MARCH="$(get_last_defines "$QEMU_MARCH_MARKER_FILE")"
LAST_QEMU_MARCH="${LAST_QEMU_MARCH:-native}"

cd "$QEMU_DIR"

# Check if QEMU configuration is missing or needs updating
NEED_CONFIGURE=0
if [ ! -f "$QEMU_DIR/build/build.ninja" ] && [ ! -f "$QEMU_DIR/build/config-host.mak" ]; then
    log_warn "QEMU build files not found. Configuration required."
    NEED_CONFIGURE=1
elif [ "$BUILD_TYPE" != "$LAST_TYPE" ]; then
    log_step "QEMU configuration changed ($LAST_TYPE -> $BUILD_TYPE). Reconfiguring..."
    NEED_CONFIGURE=1
elif [ "$GPU_CFLAGS" != "$LAST_QEMU_DEFINES" ]; then
    log_step "QEMU GPU defines changed ('$LAST_QEMU_DEFINES' -> '$GPU_CFLAGS'). Reconfiguring..."
    NEED_CONFIGURE=1
elif [ "$BUILD_TYPE" == "RELEASE" ] && [ "$MARCH" != "$LAST_QEMU_MARCH" ]; then
    log_step "QEMU target arch changed ('$LAST_QEMU_MARCH' -> '$MARCH'). Reconfiguring..."
    NEED_CONFIGURE=1
fi

if [ "$NEED_CONFIGURE" -eq 1 ]; then
    COMMON_FLAGS="--target-list=x86_64-softmmu --disable-werror --enable-gtk --disable-docs --disable-tools \
--disable-vnc --disable-spice --disable-slirp --disable-xen --disable-curl --audio-drv-list=\"\""

    EXTRA_CFLAGS=""
    if [ "$BUILD_TYPE" == "RELEASE" ]; then
        if [ "$MARCH" == "native" ]; then
            MTUNE="native"
        else
            MTUNE="generic"
        fi
        EXTRA_CFLAGS="-O3 -march=$MARCH -mtune=$MTUNE -fno-plt -fno-math-errno -fno-trapping-math -fipa-pta -fdevirtualize-at-ltrans"
        CONFIG_FLAGS="$COMMON_FLAGS --disable-debug-info --enable-malloc=jemalloc --enable-lto --extra-ldflags='-flto=auto'"
    else
        CONFIG_FLAGS="$COMMON_FLAGS --enable-debug"
    fi

    if [ -n "$GPU_CFLAGS" ]; then
        EXTRA_CFLAGS="${EXTRA_CFLAGS:+$EXTRA_CFLAGS }$GPU_CFLAGS"
    fi

    if [ -n "$EXTRA_CFLAGS" ]; then
        CONFIG_FLAGS="$CONFIG_FLAGS --extra-cflags='$EXTRA_CFLAGS'"
    fi

    eval ./configure $CONFIG_FLAGS
    set_build_type "$BUILD_TYPE"
    set_last_defines "$QEMU_DEFINES_MARKER_FILE" "$GPU_CFLAGS"
    set_last_defines "$QEMU_MARCH_MARKER_FILE" "$MARCH"
else
    log_info "QEMU configuration ($BUILD_TYPE) is up to date."
fi

log_step "Building QEMU [$BUILD_TYPE] using $(nproc) parallel jobs..."
make -j"$(nproc)" qemu-system-x86_64

set_build_type "$BUILD_TYPE"
set_last_defines "$QEMU_DEFINES_MARKER_FILE" "$GPU_CFLAGS"
set_last_defines "$QEMU_MARCH_MARKER_FILE" "$MARCH"
log_success "QEMU built successfully [$BUILD_TYPE]"
