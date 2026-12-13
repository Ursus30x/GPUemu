#!/bin/bash
# scripts/build_all.sh - Build all GPUemu components (QEMU, EDK2, Compiler)

set -e
source "$(dirname "$0")/common.sh"

BUILD_TYPE_ARG=""
QEMU_ARGS=()
EDK2_ARGS=()

while [ $# -gt 0 ]; do
    case "$1" in
        --gpu-define)
            if [ $# -lt 2 ]; then
                log_error "--gpu-define requires an argument (NAME or NAME=VALUE)"
                exit 1
            fi
            QEMU_ARGS+=("--gpu-define" "$2")
            shift 2
            ;;
        --gpu-define=*)
            QEMU_ARGS+=("$1")
            shift
            ;;
        --march)
            if [ $# -lt 2 ]; then
                log_error "--march requires an argument (e.g. native, x86-64-v3)"
                exit 1
            fi
            QEMU_ARGS+=("--march" "$2")
            shift 2
            ;;
        --march=*)
            QEMU_ARGS+=("$1")
            shift
            ;;
        --uefi-define)
            if [ $# -lt 2 ]; then
                log_error "--uefi-define requires an argument (NAME or NAME=VALUE)"
                exit 1
            fi
            EDK2_ARGS+=("--uefi-define" "$2")
            shift 2
            ;;
        --uefi-define=*)
            EDK2_ARGS+=("$1")
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [DEBUG|RELEASE] [--march ARCH] [--gpu-define NAME[=VALUE]]... [--uefi-define NAME[=VALUE]]..."
            exit 0
            ;;
        DEBUG|debug|RELEASE|release)
            BUILD_TYPE_ARG="$1"
            shift
            ;;
        *)
            log_error "Unknown argument: $1"
            echo "Usage: $0 [DEBUG|RELEASE] [--march ARCH] [--gpu-define NAME[=VALUE]]... [--uefi-define NAME[=VALUE]]..." >&2
            exit 1
            ;;
    esac
done

BUILD_TYPE="$(parse_build_type "$BUILD_TYPE_ARG")"

log_step "============================================================"
log_step " Building all GPUemu components [$BUILD_TYPE]"
log_step "============================================================"

"$SCRIPT_DIR/build_qemu.sh" "$BUILD_TYPE" "${QEMU_ARGS[@]}"
"$SCRIPT_DIR/build_edk2.sh" "$BUILD_TYPE" "${EDK2_ARGS[@]}"
"$SCRIPT_DIR/build_compiler.sh"

log_step "============================================================"
log_success "All GPUemu components built successfully [$BUILD_TYPE]"
log_step "============================================================"