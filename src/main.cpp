#include "pch.hpp"
#include <spdlog/async.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include "cmakevars.hpp"

#include "graphics/main_window/window.hpp"
#include "controller.hpp"
#include "infoExchange.hpp"

// Roadmaps (subject to change):
//
// V 1.1 "The Graphics update" Roadmap:
// [x] - Adding curve segmentation
// [x] - Replace Geometry shaders with Compute shaders
// [x] - Switch graphics backend to Vulkan
// [?] - Mac support (More testing needed)
// [x] - Add compute shaders for calculating which boxes need not be drawn at all
// [x] - Adding compute shaders for RMF calculations
// [] - Add Maxent as default layout
// [] - 2D control scheme
// [x] - Replace realtime gpu side hover highlighting with cpu side highlighting
// [x] - Rethink the selection mechanism to be always active
// [x] - Draw faraway segments as lines
// [-] - Adjust CMake to try to search for modules instead of just fetching by default
// [] - add CMake install
// [] - Users find scale selection unintuitive, find improvements
// [x] - Add build.sh that checks for dependencies (based on os and compositor) and installs missing ones and builds the project and installs it
// [] - Add physical device selection
// [-] - Format the code with a code formatter pls
// [x] - Fix transparency flickering problem
//
// V 1.2 "The GFA1 update" Roadmap:
// [] - Adding Fuzzy search
// [] - Containment visualization
// [] - Path visualization
// [] - GFA 1.1 / 1.2 support
// [] - Walk visualization
// [] - Jump visualization
// [] - GC content coloring
// [] - Determining contiguity and coloring based on it
// [] - Logarithm segment length scaling
// [] - Coverage coloring
// [] - More graph info (like in Bandage), also should shown individually for subgraph info
// [] - Modify GFA data stored in tags
// [] - Tag based coloring
// [] - Sequence reading from external files
// [] - File descriptions (like in bandageng)
// [] - Fetching files from servers
//
// Other planned features
// [] - Export image of view
// [] - Modify (non-color) CSV data inside DAGReader
// [] - Import FASTA
// [] - Better explanations of side panel options
// [] - Moving segments and links (like in Bandage)
// [] - Memory optimizations
// [] - Changeable debug timestamp precision (save in .ini)
// [] - Layout time estimates
// [] - Kofi
// [] - cli
// [] - When focusing, instead of telerporting give a trajectory to the camera so it animates

int main()
{
    // file logger init, this can, in theory, create an exception
    spdlog::set_pattern("[%Y-%b-%d %T.%e] [%t] [%^%l%$] %v");
#ifdef DEBUG_LOGGING
    spdlog::info("DEBUG_LOGGING detected, logging set to synchronous mode");
    spdlog::set_level(spdlog::level::debug);
#else
    spdlog::set_default_logger(spdlog::stdout_color_mt<spdlog::async_factory>("async_console"));
    spdlog::set_level(spdlog::level::info);
    spdlog::info("logging set to async mode");
#endif
    // we gotta know our versions
    spdlog::info("DAGReader Version: {}", DAGR_VERSION_STRING);

    spdlog::debug("Starting the program!");

    // initialize the communication channel for threads
    infoExchange channel;

    // run the controller in a thread
    std::thread t_controller([&channel](){
        spdlog::debug("Controller thread starting");
        Controller controller(&channel);
        controller.run();
        spdlog::debug("Controller thread exiting");
    });

    // TODO: Add some .ini file to read starting dimensions from, and save them to
    int window_w = 1080, window_h = 920;

    spdlog::debug("Window starting");
    Window window(&channel, window_w, window_h);
    window.run();

    // TODO: add sigint and sigterm handling

    t_controller.join(); // wait for the controller to exit before ending the program
    spdlog::debug("Program exiting...");
    spdlog::shutdown();
}