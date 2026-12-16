# Windows compatibility check

Run the x86-64 compile and link check on Linux from the repository root. It needs MinGW-w64 with POSIX threads for both GCC and G++, CMake, Ninja, Python 3, Slang, binutils, `file` and the development files for Vulkan 1.4, GLM and SDL3. Their host packages must be visible to `pkg-config`.

```sh
SLANGC=$(command -v slangc) tools/check-windows.sh
```

Set `SLANGC` to the absolute path of the Linux compiler if it is outside `PATH`. The script prepares target headers and import libraries in `.deps/mingw-x64` and runs the project's CMake build in `build-windows`. It uses the Linux Slang compiler to generate portable SPIR-V. The generated import libraries reference `vulkan-1.dll` and `SDL3.dll` using exported names from the host libraries. This verifies compilation, symbol references and linkage. It cannot verify that the installed Windows DLLs export the same symbols or that presentation and GPU drivers behave correctly on Windows.

The cross-build omits zlib. Use its generated `build-windows/route.vera` or packs produced with `--raw`. The build does not bundle runtime libraries. For a Windows smoke test, provide the Vulkan driver and loader, matching SDL3 and MinGW runtime DLLs (`libwinpthread-1.dll`, `libgcc_s_seh-1.dll` and `libstdc++-6.dll`). Keep `libvera.dll` next to the executables. In PowerShell in the output directory, try the following.

```powershell
.\vera-host-test.exe
.\vera-viewer.exe --scene .\route.vera --frames 60
.\vera-bench.exe --verify --path all
```

The Linux-only lighting fixture is excluded. Native Windows execution remains unverified.
