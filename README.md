# GPUemu

![Icon](.github/assets/GPUemuIcon.png)

## About

This started as a university project for the System Firmware (*Oprogramowanie Systemowe*) course, intended to emulate a simple PCI device in UEFI using QEMU. The scope eventually expanded to a full GPU emulation, covering everything from PCI communication to shader assembly code, VRAM management, and a graphics API. It is mainly used as a learning tool to understand how GPUs work from the ground up.

Currently, the project features a multithreaded software rasterizer inside QEMU, an LLVM-based SPIR-V SIMT JIT compiler, a custom matrix/scalar shader ISA with a two-pass assembler, a UEFI Option ROM driver with VRAM management, and a suite of UEFI benchmark and test applications.

This project could be extended in many ways, and the final product is not yet fully defined.

## Building

### 1. Install Dependencies

**Debian / Ubuntu:**
```sh
sudo apt-get update && sudo apt-get install -y \
  build-essential git python3 python3-pip python3-venv nasm iasl \
  uuid-dev libglib2.0-dev libpixman-1-dev libgtk-3-dev ninja-build \
  flex bison llvm-dev libjemalloc-dev glslc pkg-config wget ovmf
```

**Arch:**
```sh
pacman -Syu base-devel git wget python python-pip python-setuptools \
  python-wheel ninja meson glib2 glib2-devel pixman gtk3 nasm acpica \
  llvm shaderc jemalloc flex bison util-linux-libs edk2-ovmf
```

### 2. Apply Patches

```sh
./scripts/apply_patches.sh
```

- Pass `--force` (or `-f`) to reset submodules to a clean state before applying patches.

### 3. Build

```sh
./scripts/build_all.sh [DEBUG|RELEASE] [OPTIONS]
```

| Option | Description |
| --- | --- |
| `DEBUG` \| `RELEASE` | Build type (default: `DEBUG`). |
| `--march ARCH` | Target CPU architecture (default: `native`; non-`native` uses `-mtune=generic`). |
| `--gpu-define NAME[=VALUE]` | QEMU define (e.g. `GPU_DEBUG`, `ASSERTS_ENABLED`). |
| `--uefi-define NAME[=VALUE]` | EDK2 define (e.g. `MEM_DEBUG`, `ASSERTS_ENABLED`). |

## Running

Start QEMU with the GPU card and UEFI shell:
```sh
./scripts/run.sh [DEBUG|RELEASE] [CommandToRun]
```

### Demo (`SpirvApp`)

```sh
./scripts/run.sh SpirvApp
```

<img width="640" height="480" alt="gpu-test" src=".github/assets/GPUemu.gif" />

## Testing

### Interactive (`TestHarness`)

```sh
# Run all tests
./scripts/run.sh TestHarness

# Filter tests with wildcards
./scripts/run.sh TestHarness --test-case=raster.*
./scripts/run.sh TestHarness --test-case=compute.*

# List available tests
./scripts/run.sh TestHarness --test-list
```

### Headless (`scripts/test_functional.py`)

```sh
# Run all functional tests
python3 ./scripts/test_functional.py [DEBUG|RELEASE] [TestHarnessArgs]

# Disable KVM (software CPU emulation)
python3 ./scripts/test_functional.py RELEASE --force-disable-kvm

# Filter tests and set timeout
python3 ./scripts/test_functional.py --timeout 120 --test-case=raster.*
```

## Debugging

Launch QEMU with GDB attached:
```sh
./scripts/debug.sh [DEBUG|RELEASE] [CommandToRun]
```

---

APIs, the Driver, and the GPU are documented via comments within the code itself.
