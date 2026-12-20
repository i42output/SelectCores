# SelectCores

Choose how many CPU cores a program can see and use. Pick the cores in a small window, then drop the
program's shortcut on it.

For Windows 10 and 11, 64-bit (x64). Programs started with it can be 64-bit or 32-bit.

![](screenshots/screenshot.png)

## Using it

1. Run `SelectCores.exe`.
2. Choose the cores. The rest fade to 50%. The two icons at the top set what clicking a chip does:
   - **Range** (the first icon) selects that core and all those before it.
   - **Individual** (the second icon) turns just that core on or off.
3. Drag a shortcut (`.lnk`), program (`.exe`) or batch file onto the window.

Each icon keeps its own selection. The selection and the position of the window are remembered for next time.

From the keyboard: R and I choose between the icons, and the arrow keys, Home and End move the end of the range. With
individual cores they move between cores, and Space turns one on or off. T is the hardware threads checkbox.

**The number** on a chip is Task Manager's number for that CPU (*Performance > CPU*, with the graph set to
*Logical processors*).

**The type** comes from Windows:

| Chip   | Type             |                                                    |
|--------|------------------|----------------------------------------------------|
| P-core | High performance | The fastest cores of a CPU with a mixture          |
| E-core | Efficient        | Slower cores that use less power                   |
| LP-E   | Low power        | The slowest kind, on CPUs with three kinds         |
| Core   | Standard         | Windows reports that all the cores are the same    |

The fastest cores come first, so a small selection gets the best ones.

**Use both hardware threads of each core** appears if the CPU has Hyper-Threading or SMT. Windows and Task
Manager then count each such core as two CPUs. With the box clear, 4 cores means 4 CPUs, each on its own core.
With it ticked, 4 cores can mean 8 CPUs.

### Without the window

Dropping a shortcut on the `SelectCores.exe` icon starts it with the last selection. To make a shortcut that
always uses the same cores:

    SelectCores.exe --cores 4 "C:\path\to\program.lnk"

Or, for individual cores, list their CPU numbers:

    SelectCores.exe --cpus 0,2,16 "C:\path\to\program.lnk"

Add `--all-threads` or `--one-thread` to override the checkbox.

## Building

You need CMake 3.21 or later, Git, and Visual Studio 2022 or later with the C++ desktop workload.

    cmake -S . -B build -A x64
    cmake --build build --config Release

The result is in `build/bin/Release`. Keep these three files together:

- `SelectCores.exe`
- `SelectCores64.dll`
- `SelectCores32.dll`

The first configure downloads [Microsoft Detours](https://github.com/microsoft/Detours) (MIT licence).

The Visual Studio generators build the 32-bit DLL automatically, as a nested build of this same project. Other
generators build one architecture at a time, so from an x86 developer prompt configure a second build:

    cmake -S . -B build32 -G Ninja -DCMAKE_BUILD_TYPE=Release -DSELECTCORES_OUTPUT_DIR=<first build>/bin

Without `SelectCores32.dll`, 32-bit programs are still limited to the selected cores, but can see the others.
SelectCores tells you when that happens.

### Installing

    cmake --install build --config Release

In Visual Studio, build the `INSTALL` project instead. Both copy the three files above, the README and the licences to
`C:\Program Files\SelectCores`, which needs an administrator prompt (or Visual Studio run as administrator). To
install somewhere else, add `-DCMAKE_INSTALL_PREFIX=C:/path/of/your/choice` to the first `cmake` command, or
`--prefix` to the install command.

### Making an installer

Install [NSIS](https://nsis.sourceforge.io) once:

    winget install NSIS.NSIS

Then, after the build:

    cmake --build build --config Release --target package

In Visual Studio, choose the Release configuration and build the `PACKAGE` project. Either way you get
`build/SelectCores-1.1.0-setup.exe`, which installs the same files as above, with a Start menu shortcut and an entry in
*Settings > Apps*. Installing a newer version replaces the old one. If SelectCores, or a program started with it, is still running,
the installer and uninstaller ask you to close it.

The installer isn't signed, so Windows SmartScreen may warn people who download it.

## Checking that it works

Drop `CoreProbe64.exe` or `CoreProbe32.exe` (built alongside) on the window. It prints what it was told about the
CPU, then runs 64 busy threads that each try to move to every CPU, and asks the processor itself where they ran.
It then does it all again in a child process. The last line of each part should say `OK`.

`ctest --test-dir build -C Release` runs the unit tests.

## How it works

**Limiting.** The program is created suspended and put in a job object with an affinity limit before any of its
code runs. Windows enforces that limit on every thread the program creates: a thread can choose among the selected
CPUs but not go outside them. Child processes are in the same job and can't leave it. If the limit can't be applied, the
program isn't started. The limit stays in force after SelectCores is closed.

**Hiding.** A job object doesn't change what a program is *told*, so `SelectCores64.dll` or `SelectCores32.dll` is
loaded into it, using Detours, and replaces the Windows functions that describe the CPU: `GetSystemInfo`,
`GetLogicalProcessorInformationEx`, `GetActiveProcessorCount`, the affinity functions and so on. The
`NUMBER_OF_PROCESSORS` environment variable is set to match.

Inside the program, the selected CPUs are numbered 0, 1, 2... with no gaps, whatever Task Manager calls them. Programs
often use the CPU number as an index into an array with one entry per CPU, which gaps would break.

## Limitations

- **Programs that are already running.** Many programs, such as browsers, hand over to their existing window when
  started again. Close them first.
- **Store apps, and game-library links** (`.url`). Windows or another program starts these, so they can't be limited.
  Use a shortcut to the game's own `.exe` if it has one.
- **Programs that ask in unusual ways** can still find out how many cores there are: the `CPUID` instruction, the
  registry, WMI, or `ntdll` directly. They still can't run on the hidden ones.
- **Sandboxed child processes**, as in browsers. They are limited, but not told, because loading the DLL could stop
  them starting.
- **Threads created with an affinity attribute** (`PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY` or `_IDEAL_PROCESSOR`). These
  numbers aren't translated, so creating the thread may fail. Few programs do this.
- **Protected programs.** Anti-cheat and some security software may object to the DLL, as they would to any other.
  Don't use SelectCores with online games that have anti-cheat.
- **More than 64 logical processors.** Windows divides these into groups, and only the cores in the largest group are offered.
- **Administrator programs.** Windows asks for permission, and the program then starts with the selected cores.

## Source

| Path                            |                                                                  |
|---------------------------------|------------------------------------------------------------------|
| `src/app/topology.cpp`          | Finds the cores and their types                                  |
| `src/app/shortcut.cpp`          | Works out what a shortcut runs                                   |
| `src/app/launcher.cpp`          | Creates the job and starts the program in it                     |
| `src/app/window.cpp`            | The window                                                       |
| `src/shim/shim.cpp`             | The DLL that hides the other cores                               |
| `src/common/cpu_map.hpp`        | Converts between real CPU numbers and those the program sees     |
| `src/common/processor_info.cpp` | Removes hidden CPUs from what Windows reports                    |
| `src/common/inject.cpp`         | Gets the DLL loaded                                              |
| `tests/`                        | CoreProbe, and unit tests for the conversion                     |

## Licence

MIT. See [LICENSE](LICENSE).
