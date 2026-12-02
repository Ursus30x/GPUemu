#!/bin/bash
# scripts/build_edk2.sh - Build UEFI Option ROM driver and applications

set -e
source "$(dirname "$0")/common.sh"

BUILD_TYPE_ARG=""
UEFI_DEFINES=()

while [ $# -gt 0 ]; do
    case "$1" in
        --uefi-define)
            if [ $# -lt 2 ]; then
                log_error "--uefi-define requires an argument (NAME or NAME=VALUE)"
                exit 1
            fi
            UEFI_DEFINES+=("$(format_define_flag "$2")")
            shift 2
            ;;
        --uefi-define=*)
            UEFI_DEFINES+=("$(format_define_flag "${1#--uefi-define=}")")
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [DEBUG|RELEASE] [--uefi-define NAME[=VALUE]]..."
            exit 0
            ;;
        DEBUG|debug|RELEASE|release)
            BUILD_TYPE_ARG="$1"
            shift
            ;;
        *)
            log_error "Unknown argument: $1"
            echo "Usage: $0 [DEBUG|RELEASE] [--uefi-define NAME[=VALUE]]..." >&2
            exit 1
            ;;
    esac
done

BUILD_TYPE="$(parse_build_type "$BUILD_TYPE_ARG")"
UEFI_CFLAGS="${UEFI_DEFINES[*]}"
LAST_UEFI_DEFINES="$(get_last_defines "$UEFI_DEFINES_MARKER_FILE")"

cd "$EDK2_DIR"

# Ensure BaseTools binaries exist
if [ ! -x "./BaseTools/Source/C/bin/EfiRom" ]; then
    log_warn "BaseTools binaries missing. Building BaseTools..."
    make -C BaseTools
fi

log_step "Setting up EDK2 build environment..."
source ./edksetup.sh BaseTools

# List of components to build
EDK2_MODULES=(
    "OptionRom/Rom.inf:OptionRom"
    "SpirvApp/SpirvApp.inf:SpirvApp"
    "FrameBenchmark/FrameBenchmark.inf:FrameBenchmark"
    "BlendingTest/BlendingTest.inf:BlendingTest"
    "ShellPkg/Application/Shell/Shell.inf:Shell"
    "SamplerTest/SamplerTest.inf:SamplerTest"
)

# Run the test harness autodiscovery
if [ -d "$UEFI_DIR/TestHarness" ]; then
    log_step "Generating test harness registry..."
    python3 "$TOOLS_DIR/gen_test_harness.py"
    EDK2_MODULES+=("TestHarness/TestHarness.inf:TestHarness")
fi

TARGET_DIR="./Build/OvmfX64/${BUILD_TYPE}_GCC/X64"

if [ "$UEFI_CFLAGS" != "$LAST_UEFI_DEFINES" ]; then
    log_step "UEFI defines changed ('$LAST_UEFI_DEFINES' -> '$UEFI_CFLAGS'). Cleaning GPUemu module objects..."
    for entry in "${EDK2_MODULES[@]}"; do
        inf="${entry%%:*}"
        name="${entry##*:}"
        if [ "$name" != "Shell" ]; then
            rm -rf "$TARGET_DIR/${inf%/*}"
        fi
    done
fi

for entry in "${EDK2_MODULES[@]}"; do
    inf="${entry%%:*}"
    name="${entry##*:}"
    log_step "Building EDK2 component: $name [$BUILD_TYPE]..."
    BUILD_ARGS=(-p OvmfPkg/OvmfPkgX64.dsc -m "$inf" -b "$BUILD_TYPE" -n "$(nproc)")
    if [ "$name" = "Shell" ]; then
        BUILD_ARGS+=(--pcd gEfiShellPkgTokenSpaceGuid.PcdShellDefaultDelay=0)
    fi
    if [ -n "$UEFI_CFLAGS" ]; then
        BUILD_ARGS+=(-D "UEFI_DEFINES=$UEFI_CFLAGS")
    fi
    build "${BUILD_ARGS[@]}"
done

log_step "Packaging Option ROM image..."
ROM_OUTPUT="./Build/OptionRom.rom"
EFI_INPUT="$TARGET_DIR/OptionRom.efi"

if [ ! -f "$EFI_INPUT" ]; then
    log_error "Expected driver binary not found: $EFI_INPUT"
    exit 1
fi

./BaseTools/Source/C/bin/EfiRom \
    -f 0x6969 -i 0x2137 \
    -o "$ROM_OUTPUT" \
    -e "$EFI_INPUT"

mkdir -p "$TARGET_DIR/EFI/BOOT"

# Ensure EFI bootloader (EFI/BOOT/BOOTX64.EFI) exists so OVMF directly boots to EFI Shell
if [ -f "$TARGET_DIR/Shell.efi" ]; then
    cp -f "$TARGET_DIR/Shell.efi" "$TARGET_DIR/EFI/BOOT/BOOTX64.EFI"
fi

# Ensure startup.nsh exists in the build output directory to automatically switch to FS0:
cat << 'EOF' > "$TARGET_DIR/startup.nsh"
@echo -off
FS0:
EOF
cp -f "$TARGET_DIR/startup.nsh" "$TARGET_DIR/EFI/BOOT/startup.nsh"

set_build_type "$BUILD_TYPE"
set_last_defines "$UEFI_DEFINES_MARKER_FILE" "$UEFI_CFLAGS"
log_success "EDK2 build and Option ROM generation completed successfully [$BUILD_TYPE]"
