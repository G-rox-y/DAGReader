# DAGReader

![DAGReader showcase video](misc/orbitVideo.gif)

**3D Interactive Visualization for Genome Assembly Graphs (GFA)**

DAGReader is a desktop bioinformatics tool that reads [Graphical Fragment Assembly (GFA)](https://github.com/GFA-spec/GFA-spec) files and renders the underlying assembly graphs in three dimensions. It is inspired by [Bandage](https://rrwick.github.io/Bandage/) but built from the ground up as a native 3D viewer with real-time layout, selection, and exploration.

![License](https://img.shields.io/badge/license-zlib-blue)
![C++](https://img.shields.io/badge/C%2B%2B-20-blue)
[![CMake](https://img.shields.io/badge/build-CMake-green)]()
[![AI](https://img.shields.io/badge/AI-R/W-green)](https://0rwx.com/)

## Why DAGReader?

Genome assembly graphs can be massive, tangled, and difficult to reason about in 2D alone. DAGReader uses the **GRIP (Graph dRawing with Intelligent Placement)** algorithm to compute a 3D layout that you can fly through, inspect, and query interactively. Segments and links are rendered as Bézier tubes with full camera control, selection, and search.

The code has been optimized for efficiency and works well for large graphs.

> [!NOTE]
> This project is under active development.

## Features

### Graph layout: 
- Done via [GRIP](https://jgaa.info/index.php/jgaa/article/view/paper52) in 3D
- CPU side
- Multithreaded by disjoint subsets of the graphs using OpenMP

### Graphics:
- Segments and links drawn as 3D Bézier curves
- Segments and links drawn using OpenGL shaders with a tesselation pipeline (efficient!)
- Realtime movement through the 3D space

### Filetypes:
- GFA 1.0
- CSV sideloading of data for preloaded GFA files is possible
- FASTA export of selections is possible

### Functionalities:
- Selecting segments and viewing their properties (including imported CSV data, if any)
- Coloring segments and exporting colors as CSV
- Search Segments/Links/Paths/Containments by name
- Dynamic coloring of segments depending on their Length or Depth
- Light mode and Dark mode
- Subgraphs (disjoint subsets) browseable and selectable
- Toggleable MSAA and selectable max FPS

**Linux & Windows & MacOS compatible**; Open an issue if your OS isnt supported.

## Automatic install

You can use the `build.sh` toplevel script to automatically build your project and install required dependencies, then run with `./build/DAGReader`, or autorun as shown in examples.

### Usage examples:

```sh
# Running first time (installs dependencies)
./build.sh --deps

# Normal rebuild, then run the program (fast, no package install)
./build.sh --run

# Clean rebuild (good if you havent updated in a while)
./build.sh --clean

# Force X11 on a Wayland box
./build.sh --backend X11

# Debug build, clean, then run
./build.sh --type Debug --clean --run
```

## Manual Install

### Dependencies

You need **CMake**, **git**, a **C++20 compiler**, a **GLSL validator** and the **Vulkan loader + headers** (`libvulkan-dev`). All other dependencies (GLFW, vk-bootstrap, VulkanMemoryAllocator, GLM, Dear ImGui, nativefiledialog-extended, spdlog, inipp) are fetched automatically via CMake `FetchContent`.

| Platform | Install command |
| --- | --- |
| Debian / Ubuntu | `sudo apt update && sudo apt install cmake git build-essential libomp-dev` |
| Fedora | `sudo dnf install cmake git gcc-c++ libomp-devel` |
| Arch | `sudo pacman -Syu cmake git base-devel openmp` |

### Build

```bash
git clone https://github.com/G-rox-y/DAGReader.git
cd DAGReader

# Release build (recommended)
cmake -B build -S . -G "Ninja" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

> [!NOTE]
> if the cmake step fails due to some missing dependencies, check out the [Full Dependency Reference](#full-dependency-reference)

### Run

```bash
./build/DAGReader
```

## Windows Build (MSYS2)

1.  Install [MSYS2](https://www.msys2.org/) and open the **UCRT64** shell.
    
2.  Update the environment: `pacman -Syu`
    
3.  Install toolchains and Vulkan dependencies:
    
    ```bash
    pacman -S --needed git mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
    pacman -S --needed mingw-w64-ucrt-x86_64-vulkan-loader mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-glslang
    ```
    
4.  Build:
    
    ```bash
    cd /c/path/to/DAGReader
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build -j
    ./build/DAGReader.exe
    ```
    

## Full Dependency Reference

If the minimal install above fails during the CMake configuration step, your system is likely missing the OS-level graphics, windowing, or desktop-integration libraries that **cannot** be fetched automatically.

### What you need and why

| Requirement | Needed by | Typical package names |
| --- | --- | --- |
| **CMake** ≥ 3.24 | Build system | `cmake` |
| **Git** | Fetching dependencies | `git` |
| **C++20 compiler** | The project itself | `build-essential`, `gcc-c++` |
| **OpenMP** _(optional)_ | GRIP layout acceleration | `libomp-dev`(Debian) , `libomp-devel`(Fedora), `openmp` (Arch) |
| **pkg-config / pkgconf** | NFD, GLFW discovery | `pkg-config`(Debian), `pkgconf-pkg-config`(Fedora), `pkgconf` (Arch) |
| **Vulkan loader + dev headers** | Vulkan rendering | `libvulkan-dev`, `vulkan-loader-devel`, `vulkan-tools` (or the [LunarG Vulkan SDK](https://vulkan.lunarg.com/)) |
| **Vulkan driver (runtime)** | Vulkan ICD / GPU driver for execution | `mesa-vulkan-drivers` (Debian/Fedora), `vulkan-intel`/`vulkan-radeon` (Arch). |
| **glslangValidator** | Compiling GLSL to SPIR-V at build time | `glslang-tools` (Debian), `glslang` (Fedora/Arch), or the [LunarG Vulkan SDK](https://vulkan.lunarg.com/) |
| **X11 development libraries** | GLFW on X11 | `libxrandr-dev`, `libxinerama-dev`, `libxcursor-dev`, `libxi-dev` |
| **Wayland dev libraries** _(optional)_ | GLFW on Wayland | `libwayland-dev`, `wayland-protocols` |
| **GTK3 development files** | nativefiledialog-extended (file dialogs on Linux) | `libgtk-3-dev`(Debian), `gtk3-devel`(Fedora), `gtk3` (Arch) |

### Per-distro copy-paste commands

Use the block that matches your distribution if the Quick Start table was insufficient.

#### Debian / Ubuntu / Mint

```bash
sudo apt update && sudo apt install -y \
  cmake git build-essential libomp-dev \
  pkg-config libvulkan-dev glslang-tools mesa-vulkan-drivers \
  libgtk-3-dev \
  libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxkbcommon-dev \
  libwayland-dev wayland-protocols
```

#### Fedora

```bash
sudo dnf install -y \
  cmake git gcc-c++ libomp-devel \
  pkgconf-pkg-config vulkan-loader-devel vulkan-tools glslang mesa-vulkan-drivers \
  gtk3-devel \
  libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel libxkbcommon-devel \
  wayland-devel wayland-protocols-devel
```

#### Arch / Manjaro

```bash
sudo pacman -Syu --needed \
  cmake git base-devel openmp \
  pkgconf vulkan-tools vulkan-headers glslang vulkan-intel vulkan-radeon \
  gtk3 \
  libxrandr libxinerama libxcursor libxi libxkbcommon \
  wayland wayland-protocols
```

## Technical Overview

*   **Renderer:** Custom Vulkan backend. A compute shader tessellates each Bézier edge into a variable-width 3D tube mesh (vertices + indices), which a simple vertex/fragment pair then rasterizes. Edges are rendered as curved 3D tubes with normal-based lighting hints computed in the compute shader.
    
*   **Layout:** GRIP builds a hierarchy of filtered graphs and places vertices from coarse to fine, combining Kamada–Kawai neighborhood forces with Fruchterman–Reingold repulsion. Parameters are exposed in the UI for experimentation.
    
*   **Threading:** Multi-threaded architecture with a dedicated window/render thread and a controller thread that handles file I/O, parsing, and layout computation.
    
*   **Parser:** Hand-written GFA parser with strict validation warnings. Can perform reverse-lookup by name, fuzzy matching, and on-demand sequence/CIGAR streaming.
    

## License & Credits

DAGReader is licensed under the [**zlib License**](LICENSE).

Created by **Petar Dušević** with mentorship from **Krešimir Križanović**.

### Acknowledgments

The existence of the following open-source projects has greatly helped in the creation of DAGReader:

| Project | Purpose |
| --- | --- |
| [GLFW](https://github.com/glfw/glfw) | Windowing and input handling |
| [Vulkan](https://www.khronos.org/vulkan/) | Cross-platform 3D graphics/compute API |
| [vk-bootstrap](https://github.com/charles-lunarg/vk-bootstrap) | Vulkan instance/device/swapchain bootstrap |
| [VulkanMemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | GPU memory allocation |
| [GLM](https://github.com/g-truc/glm) | Graphics math library |
| [Dear ImGui](https://github.com/ocornut/imgui) | Immediate-mode GUI |
| [nativefiledialog-extended](https://github.com/btzy/nativefiledialog-extended) | Cross-platform native file dialogs |
| [spdlog](https://github.com/gabime/spdlog) | Fast C++ logging |
| [inipp](https://github.com/mcmtroffaes/inipp) | Simple INI file parsing |

The embedded UI font is Roboto Medium, distributed alongside Dear ImGui. Optional multi-threading support is provided by OpenMP.

## Get involved

The codebase has been written in a way that tries to minimize the amount of code while trying to keep things readable and manageable for the developer, this is done to invite contribution and should be respected in any pull requests.

AI was used for speeding up development of this project, usage was in R mode for all files with the exception of documentation files (like this one) and boilerplate heavy files (vulkan related) where AI might have been used in W mode, but most likely was (or will be) refactored later on to make it more readable.
See more on what these modes mean here: https://0rwx.com/

If you have ideas, issues, or want to collaborate, feel free to open an issue or a pull request.
