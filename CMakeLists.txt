cmake_minimum_required(VERSION 3.25)

# project init
project(DAGReader VERSION 1.0.9)

# default build type is debug
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "No build type specified. Defaulting to Debug.")
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build type" FORCE)
endif()

# set important vars
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -finput-charset=UTF-8")
endif()
if (CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "DebugRelease")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3")
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g3 -Og -fno-omit-frame-pointer")
endif()

# -------------------- DEPENDENCIES
set(root_build_type "${CMAKE_BUILD_TYPE}")
set(root_cxx_flags "${CMAKE_CXX_FLAGS}")
set(root_c_flags "${CMAKE_C_FLAGS}")
set(CMAKE_BUILD_TYPE "Release" CACHE STRING "" FORCE)
string(APPEND CMAKE_CXX_FLAGS " -w")
string(APPEND CMAKE_C_FLAGS " -w")
message(STATUS "Fetching dependencies")

include(FetchContent)

macro(fetch_dep name repo tag)
    FetchContent_Declare(${name}
        GIT_REPOSITORY ${repo}
        GIT_TAG ${tag}
        GIT_SHALLOW TRUE
    )
endmacro()

set(GLFW_BUILD_EXAMPLES OFF CACHE INTERNAL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE INTERNAL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE INTERNAL "" FORCE)
set(GLFW_INSTALL OFF CACHE INTERNAL "" FORCE)
set(ONLY_LIBS ON CACHE INTERNAL "" FORCE)
set(NFD_INSTALL OFF CACHE BOOL "" FORCE)
set(VK_BOOTSTRAP_WERROR OFF CACHE INTERNAL "" FORCE)
set(VK_BOOTSTRAP_TEST OFF CACHE INTERNAL "" FORCE)

if(NOT root_build_type STREQUAL "Debug")
    set(BUILD_UTILS OFF CACHE BOOL "" FORCE)
endif()

fetch_dep(glfw https://github.com/glfw/glfw 3.3.10)
fetch_dep(vma https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator v3.5.0)
fetch_dep(vk-bootstrap https://github.com/charles-lunarg/vk-bootstrap v1.4.369)
fetch_dep(glm https://github.com/g-truc/glm 1.0.3)
fetch_dep(imgui https://github.com/ocornut/imgui v1.93.1)
fetch_dep(nfd https://github.com/btzy/nativefiledialog-extended v1.3.0)
fetch_dep(spdlog https://github.com/gabime/spdlog v1.17.0)
fetch_dep(inipp https://github.com/mcmtroffaes/inipp 0de5859d2ecea42991120b68168c46b79565d7d7)
fetch_dep(rapidcsv https://github.com/d99kris/rapidcsv v9.09)

FetchContent_MakeAvailable(glfw vma vk-bootstrap glm imgui nfd spdlog inipp rapidcsv)

set(_dep_targets
    glfw
    VulkanMemoryAllocator
    vk-bootstrap
    glm
    nfd
    spdlog
    inipp
)
foreach(_tgt IN LISTS _dep_targets)
    if(TARGET ${_tgt})
        get_target_property(_tgt_type ${_tgt} TYPE)
        if(_tgt_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${_tgt} INTERFACE -w)
        else()
            target_compile_options(${_tgt} PRIVATE -w)
        endif()
    endif()
endforeach()

set(CMAKE_BUILD_TYPE "${root_build_type}" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS "${root_cxx_flags}")
set(CMAKE_C_FLAGS "${root_c_flags}")

find_package(OpenMP)
if(NOT OpenMP_CXX_FOUND)
    message(WARNING "OpenMP not found. Building without CPU multithreading support.")
endif()

find_package(Vulkan REQUIRED)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)

# -------------------- END OF DEPENDENCIES

# create executable
add_executable(${PROJECT_NAME})

# ----- take care of the source code
file(GLOB_RECURSE SRC_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
target_sources(${PROJECT_NAME} PUBLIC ${SRC_FILES})

target_precompile_headers(${PROJECT_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/src/pch.hpp")

target_include_directories(${PROJECT_NAME} PUBLIC
    "${PROJECT_BINARY_DIR}/src"
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/src/filetypes"
    "${CMAKE_SOURCE_DIR}/src/graphics"
    "${CMAKE_SOURCE_DIR}/src/graphics/renderer"
    "${CMAKE_SOURCE_DIR}/src/graphics/main_window"
    "${CMAKE_SOURCE_DIR}/src/layout"
)

set(DAGReader_VERSION_STRING "${DAGReader_VERSION_MAJOR}.${DAGReader_VERSION_MINOR}")
if(DEFINED DAGReader_VERSION_PATCH)
  string(APPEND DAGReader_VERSION_STRING ".${DAGReader_VERSION_PATCH}")
endif()
configure_file("${CMAKE_SOURCE_DIR}/src/cmakevars.hpp.in" "${PROJECT_BINARY_DIR}/src/cmakevars.hpp")
# ------

# compile shaders, then embed them as arrays
set(SHADER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/bezier_SF.comp.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/bezier_RMF.comp.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/vertex_mesh.vert.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/vertex_line.vert.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/standard_mesh.vert.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/standard_line.vert.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/standard.frag.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/oit.frag.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/composite.vert.glsl
    ${CMAKE_SOURCE_DIR}/src/graphics/shaders/composite.frag.glsl
)

if (NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    set(GLSLANG_FLAGS "-g")
endif()

set(GENERATED_SHADER_SOURCES)
foreach(shader_src ${SHADER_SOURCES})
    get_filename_component(shader_name "${shader_src}" NAME_WLE)
    string(REPLACE "." "_" cpp_name "${shader_name}")
    set(spv_file "${PROJECT_BINARY_DIR}/src/${shader_name}.spv")
    set(cpp_file "${PROJECT_BINARY_DIR}/src/${cpp_name}.cpp")
    set(hpp_file "${PROJECT_BINARY_DIR}/src/${cpp_name}.hpp")

    add_custom_command(
        OUTPUT ${spv_file}
        COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.1 ${shader_src} -o ${spv_file} ${GLSLANG_FLAGS}
        DEPENDS ${shader_src}
        COMMENT "Compiling ${shader_name}"
    )
    add_custom_command(
        OUTPUT ${cpp_file} ${hpp_file}
        COMMAND ${CMAKE_COMMAND}
            -DSPV_FILE=${spv_file}
            -DNAME=${cpp_name}
            -DOUTPUT_CPP=${cpp_file}
            -DOUTPUT_HPP=${hpp_file}
            -P ${CMAKE_SOURCE_DIR}/cmake/SpvToCpp.cmake
        DEPENDS ${spv_file}
        COMMENT "Embedding ${shader_name} -> ${cpp_name}"
    )
    list(APPEND GENERATED_SHADER_SOURCES ${cpp_file})
endforeach()
target_sources(${PROJECT_NAME} PRIVATE ${GENERATED_SHADER_SOURCES})

# Embed the license into the code
file(READ "${CMAKE_SOURCE_DIR}/LICENSE" licenseText)
foreach(var licenseText)
    string(REPLACE "\"" "\\\"" ${var} "${${var}}") # escape quotation marks
    string(REPLACE "\n" "\\n\"\n\"" ${var} "${${var}}") # convert newline characters
endforeach()
file(WRITE "${PROJECT_BINARY_DIR}/src/licenseText.cpp" "const char* licenseText = \"${licenseText}\";\n\n")

# add imguis code since they dont have their own (useable) cmake
set(IMGUI_SOURCES
    "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp"
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
    "${PROJECT_BINARY_DIR}/src/licenseText.cpp"
)
# This appends -w to the compile command for ONLY these files, AFTER all other options
set_source_files_properties(${IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS -w)
target_sources(${PROJECT_NAME} PRIVATE ${IMGUI_SOURCES})

# include dependencies
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE
    "${glm_SOURCE_DIR}/"
    "${glfw_SOURCE_DIR}/include/"
    "${imgui_SOURCE_DIR}/"
    "${imgui_SOURCE_DIR}/backends/"
    "${imgui_SOURCE_DIR}/misc/cpp"
    "${nfd_SOURCE_DIR}/src/include"
    "${spdlog_SOURCE_DIR}/include"
    "${inipp_SOURCE_DIR}/"
    "${rapidcsv_SOURCE_DIR}/src"
)

# link libraries to the executable
target_link_libraries(${PROJECT_NAME} PRIVATE
    "glfw;nfd;inipp"
    Vulkan::Vulkan
    vk-bootstrap
    GPUOpen::VulkanMemoryAllocator
    glm::glm
)

if(OpenMP_CXX_FOUND)
    target_link_libraries(${PROJECT_NAME} PRIVATE OpenMP::OpenMP_CXX)
    target_compile_definitions(${PROJECT_NAME} PRIVATE HAS_OPENMP)
endif()

# add definitions
target_compile_definitions(${PROJECT_NAME} PUBLIC
    NFD_THROWS_EXCEPTIONS # for the nfd-extended library
    GLM_ENABLE_EXPERIMENTAL
    # Vulkan-Hpp static dispatch: we link the Vulkan loader directly (no volk),
    # so the default dispatcher is statically resolved against the linked symbols.
    VULKAN_HPP_DISPATCH_LOADER_DYNAMIC=0
)

if (CMAKE_BUILD_TYPE STREQUAL "Debug" OR CMAKE_BUILD_TYPE STREQUAL "DebugRelease")
    target_compile_definitions(${PROJECT_NAME} PUBLIC DEBUG_LOGGING)
    target_sources(${PROJECT_NAME} PRIVATE "${imgui_SOURCE_DIR}/imgui_demo.cpp")
endif()

# if x11 / wayland forward the info to the program
if(DAGREADER_BACKEND STREQUAL "Wayland")
    target_compile_definitions(${PROJECT_NAME} PRIVATE BACKEND_WAYLAND)
elseif(DAGREADER_BACKEND STREQUAL "X11")
    target_compile_definitions(${PROJECT_NAME} PRIVATE BACKEND_X11)
endif()

# --- Add the font to the binary ---

add_executable(bin2c ${imgui_SOURCE_DIR}/misc/fonts/binary_to_compressed_c.cpp)
if(TARGET bin2c)
    target_compile_options(bin2c PRIVATE -w)
endif()

set(FONT_TTF ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf)
set(FONT_HDR ${PROJECT_BINARY_DIR}/src/Roboto_Medium.hpp)

add_custom_command(
  OUTPUT  ${FONT_HDR}
  COMMAND bin2c ${FONT_TTF} Roboto_Medium > ${FONT_HDR}
  DEPENDS bin2c ${FONT_TTF}
  COMMENT "Embedding Roboto-Medium.ttf into Roboto_Medium.hpp"
)
add_custom_target(embed_fonts DEPENDS ${FONT_HDR})

add_dependencies(${PROJECT_NAME} embed_fonts)
target_include_directories(${PROJECT_NAME} PRIVATE ${PROJECT_BINARY_DIR})
