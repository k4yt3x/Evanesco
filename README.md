# Evanesco

Hide Windows application windows from supported screen-capture tools while sharing your desktop.

[Demo video](https://github.com/user-attachments/assets/cd4cb072-0137-4d7b-ba56-bc21c1c269a5)

Evanesco uses Windows' `WDA_EXCLUDEFROMCAPTURE` display affinity to keep selected windows out of many ordinary screenshots, recordings, and screen shares, including common Zoom and Discord desktop shares. **Check the preview in the application you are sharing with.** This is not a security feature: Windows does not guarantee protection against every capture method, malware, or anti-cheat software. Evanesco runs on x64 Windows and supports x86 and x64 target processes. Exclusion requires Windows 10 version 2004 or later; older releases treat the affinity as `WDA_MONITOR`, which can show an empty window instead of excluding it.

## Usage

1. [Download a release](https://github.com/k4yt3x/Evanesco/releases/latest). Install it or unpack the portable ZIP, keeping `Evanesco.exe`, `Invisibilis32.dll`, and `Invisibilis64.dll` together.
2. Run `Evanesco.exe`. If the target is elevated, you may also need to run Evanesco as administrator.
3. Select one or more entries in the **Windows** tab to affect just those windows, or in **Processes** to affect every top-level window owned by each selected process. Select multiple entries with Shift or Ctrl.
4. Click **Hide** or **Unhide**. The option to hide target taskbar icons is in Preferences. Unhide restores the taskbar style and display affinity recorded when Evanesco hid a window. For windows hidden by an older release, Unhide clears the affinity to `WDA_NONE`.

For portable preferences, create an empty `Evanesco.ini` beside the executable before launching it; otherwise preferences are stored in your user profile. Qt stores the General preferences group as `[%General]` in that INI file.

**Elevation:** Injected DLLs run with the target's privileges. If you must run Evanesco as administrator, use a copy installed in an administrator-protected directory and do not enable randomized DLL filenames, which use a temporary directory. The default per-user installation is writable by the user and is not a trusted location for an elevated copy.

For a quick check, preview a screenshot with Windows' Snipping Tool (`Win+Shift+S`). Hiding a process does not change windows owned by its child processes; those processes must be selected separately. In Preferences, automatic refresh accepts 0.1–3600 seconds, and autohide can wait at most 60 seconds for new windows. Removing an autohide entry or disabling autohide cancels queued work, but a hide already in progress may still finish afterward.

### Command line

```console
Evanesco.exe hide --process 1234
Evanesco.exe unhide --window 12AB34
```

Process IDs are decimal; window handles are hexadecimal. The CLI returns exit code 0 on success and 1 on failure, printing errors to standard error. A successful operation is silent. Run without arguments to open the GUI. The CLI honors the saved **Hide target taskbar icons** setting and does not need a Qt GUI platform plugin.

### Upgrading from 1.4.x

Scripts that relied on progress text on standard output should check the exit code instead; failures are reported on standard error. Unhide now restores any affinity saved when Evanesco hid the window, so a window that was already restricted before Hide may still be restricted afterward. Include both payload DLLs when distributing a portable build.

## How it works

Windows requires `SetWindowDisplayAffinity` to be called from the process that owns the window. Evanesco loads the matching x86 or x64 Invisibilis DLL into that process, then calls an exported function outside `DllMain` with a request for one window or the process's windows. The DLL reports the outcome and unloads after the operation. Requests use distinct memory in the target process; they do not share a named mapping. Evanesco does not bypass processes that prohibit injection, and an operation that times out may finish later rather than being forcibly terminated.

## Build and test

On Windows, install CMake, Ninja, a Qt 6.5+ x64 LLVM-MinGW kit, and an llvm-mingw toolchain containing both x64 `clang++` and `i686-w64-mingw32-clang++`. With [Just](https://just.systems/) installed, run these recipes from the repository root:

```powershell
just build       # compile and deploy a runnable application to build/deploy
just test        # run integration tests in a separate build directory
just deploy      # same build-and-deploy workflow
just installer   # build the Inno Setup installer in build/installer
```

Run **`build/deploy/Evanesco.exe`**. The compiler outputs in `build/just-release` or `build/manual-release` are not standalone; opening them directly can report missing DLLs such as `libc++.dll`.

The recipes default to `C:/Qt/6.12.0/llvm-mingw_64`, `C:/Qt/Tools/llvm-mingw2217_64`, and `C:/Program Files (x86)/Inno Setup 6/ISCC.exe`. Set `EVANESCO_QT_ROOT`, `EVANESCO_LLVM_MINGW_ROOT`, or `EVANESCO_ISCC` to use other installations. Release and test builds use separate `build/just-release` and `build/just-test` directories, so they do not change a Qt Creator or manual CMake cache.

Alternatively, configure CMake directly with a matching toolchain and Qt kit (choose a new build directory if one already has a different compiler cached):

```powershell
$env:PATH = "C:\path\to\llvm-mingw\bin;C:\path\to\Qt\llvm-mingw_64\bin;$env:PATH"
cmake -S . -B build/manual-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF `
  -DCMAKE_CXX_COMPILER="C:/path/to/llvm-mingw/bin/clang++.exe" `
  -DCMAKE_PREFIX_PATH="C:/path/to/Qt/llvm-mingw_64"
cmake --build build/manual-release --parallel
cmake --install build/manual-release --prefix build/deploy
```

`build/deploy` contains the application, both architecture-specific DLLs, and the deployed Qt runtime. The installer reads that directory. To run integration tests, configure with `-DBUILD_TESTING=ON`, build, then run `ctest --test-dir build/manual-release --output-on-failure` in an interactive Windows desktop session. Tests launch their own x86 and x64 windows and use isolated preferences.

## License

[GNU GPL version 3](https://www.gnu.org/licenses/gpl-3.0.txt). Copyright (C) 2025 K4YT3X.
