# GPUemu

![Icon](GPUemuIcon.png)

### What is this project?

This started as a university project for the System Firmware (*Oprogramowanie Systemowe*) course, intended to emulate a simple PCI device in UEFI using QEMU. The scope eventually expanded to a full GPU emulation, covering everything from PCI communication to shader assembly code, VRAM management, and a graphics API. It is mainly used as a learning tool to understand how GPUs work from the ground up.

Currently, the project features a multithreaded software rasterizer inside QEMU, an LLVM-based SPIR-V SIMT JIT compiler, a custom matrix/scalar shader ISA with a two-pass assembler, a UEFI Option ROM driver with VRAM management, and a suite of UEFI benchmark and test applications.

This project could be extended in many ways, and the final product is not yet fully defined.

## Building

Since most of this project relies on modifying QEMU and EDK2 projects, we decided to avoid creating two different forks. Instead, we write our code as patches for both QEMU and EDK2 sources.

Here are the instructions:
-   Download needed packages:
    -   For Debian / Ubuntu based distros:
    ```sh
    sudo apt-get update && sudo apt-get install -y \
      build-essential git python3 python3-pip python3-venv nasm iasl \
      uuid-dev libglib2.0-dev libpixman-1-dev libgtk-3-dev ninja-build \
      flex bison llvm-dev libjemalloc-dev glslc pkg-config wget ovmf
    ```
    -   For Arch based distros:
    ```sh
    pacman -Syu base-devel git wget python python-pip python-setuptools \
      python-wheel ninja meson glib2 glib2-devel pixman gtk3 nasm acpica \
      llvm shaderc jemalloc flex bison util-linux-libs edk2-ovmf
    ```

-   Run `./scripts/apply_patches.sh`
    -   Initializes submodules, downloads SPIR-V/GLSL grammar files if needed, runs standalone JIT checks, builds EDK2 BaseTools, applies patches, and creates symlinks to the submodules.
    -   Pass `--force` (or `-f`) to restore submodules to a clean state before applying patches.

-   Run `./scripts/build_all.sh [DEBUG|RELEASE] [--march ARCH] [--gpu-define NAME[=VALUE]]... [--uefi-define NAME[=VALUE]]...`
    -   Builds QEMU, EDK2 (Option ROM + UEFI apps), and the custom shader compiler.
    -   You can also build components individually via `./scripts/build_qemu.sh`, `./scripts/build_edk2.sh`, and `./scripts/build_compiler.sh`.
    -   The default build type is `DEBUG`; omitting `[DEBUG|RELEASE]` reuses the last build type saved in `.last_build_type`. Passing `RELEASE` enables optimized QEMU builds (`jemalloc`, LTO, `-O3 -march=native`).
    -   `--march ARCH` (QEMU `RELEASE` builds, tracked via `.last_qemu_march`): overrides the target CPU architecture (defaults to `native`). Non-`native` targets (e.g. `--march=x86-64-v3`) compile with `-mtune=generic` for portable binaries across different host CPUs.
    -   **Component compiler defines** (tracked via `.last_qemu_defines` / `.last_uefi_defines`, automatically reconfiguring QEMU or cleaning EDK2 GPUemu modules when changed):
        -   `--gpu-define NAME[=VALUE]` (passed to QEMU): e.g. `GPU_DEBUG` or `ASSERTS_ENABLED`.
        -   `--uefi-define NAME[=VALUE]` (passed to EDK2): e.g. `MEM_DEBUG` or `ASSERTS_ENABLED`.
    ```sh
    # Example: RELEASE build with runtime assertions enabled on both sides
    ./scripts/build_all.sh RELEASE --gpu-define ASSERTS_ENABLED --uefi-define ASSERTS_ENABLED
    ```

## Running

To start QEMU with the GPU emulation card and UEFI environment:
```bash
./scripts/run.sh [DEBUG|RELEASE] [CommandToRun]
```
- CommandToRun argument enters a command on start of the EFI shell.

### Applications & Demos

You can run applications interactively inside the shell, or pass them as arguments to `./scripts/run.sh`:

- **Showcase Demo (`SpirvApp`)**:
  Start demo of implemented features which both include 3D and compute workloads:
  ```bash
  ./scripts/run.sh SpirvApp
  ```

  <img width="640" height="480" alt="gpu-test" src="https://github.com/user-attachments/assets/7f997a02-8cee-4be2-8ce5-7e9d8b3ab094" />

- **Test Harness (`TestHarness`)**:
  Runs automated verification tests for rasterization (blending, primitives, depth) and compute shaders (SSBOs, parallel dispatch):
  ```bash
  # Run all tests
  ./scripts/run.sh TestHarness

  # Run specific tests using wildcard filters
  ./scripts/run.sh TestHarness --test-case=raster.*
  ./scripts/run.sh TestHarness --test-case=compute.*

  # List all available tests
  ./scripts/run.sh TestHarness --test-list
  ```

- **Automated Functional Test Runner (`scripts/test_functional.py`)**:
  Runs `TestHarness.efi` headlessly inside QEMU and reports verdicts from `serial.log`:
  ```bash
  # Run all functional tests (auto-detects last build type and KVM)
  python3 ./scripts/test_functional.py [DEBUG|RELEASE] [TestHarnessArgs]

  # Disable KVM and fall back to software CPU emulation (e.g., CI / VMs / containers)
  python3 ./scripts/test_functional.py RELEASE --force-disable-kvm

  # Filter tests and adjust timeout
  python3 ./scripts/test_functional.py --timeout 120 --test-case=raster.*
  ```

- **Debugging**:
  To launch QEMU with GDB attached:
  ```bash
  ./scripts/debug.sh [DEBUG|RELEASE] [CommandToRun]
  ```

## Documentation

Architectural specifications and ISA definitions are documented in [`doc/`](doc/):
- [GPU Hardware Specification](doc/gpuSpec.md)
- [Shader ISA Reference](doc/shaderSpec.md)
- [Software Rasterizer Pipeline & Threading](doc/renderThreads.md)
- [Shader Compiler Specification](doc/compilerSpec.md)

APIs, the Driver, and the GPU are documented via comments within the code itself.
