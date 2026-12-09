# =============================================================================
#  MAGE v1 - Maxdemyd0's Advanced Game Engine
#  Root build script: MAGE_Engine (static core) + MAGE_Runtime + MAGE_Editor
# =============================================================================
cmake_minimum_required(VERSION 3.24)

# Several third-party projects still declare very old cmake_minimum_required()
# versions, which CMake 4.x rejects. This keeps them configurable.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

project(MAGE VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(MAGE_ENABLE_DOTNET "Embed the .NET CoreCLR runtime for C# scripting" ON)
option(MAGE_BUILD_SHARED "Build MAGE_Engine as a shared library (DLL/.so) - recommended for LGPL compliance" ON)

# Dynamic CRT everywhere (Jolt defaults to the static CRT, which we override).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

# All executables land in build/bin/<Config>/ next to their assets and scripts.
set(MAGE_BIN_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${MAGE_BIN_DIR}")
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(Dependencies)
include(DotNet)
include(Vulkan)
include(Import)
include(Navigation)

# -----------------------------------------------------------------------------
#  MAGE_Engine - the core engine library (shared by default)
# -----------------------------------------------------------------------------
set(MAGE_ENGINE_SOURCES
    src/core/Export.h
    src/core/Log.h                  src/core/Log.cpp
    src/core/Profiler.h
    src/core/Window.h               src/core/Window.cpp
    src/core/Input.h                src/core/Input.cpp
    src/core/Camera.h               src/core/Camera.cpp
    src/core/ECS.h                  src/core/ECS.cpp
    src/core/Engine.h               src/core/Engine.cpp src/core/EngineEnvironment.cpp
    src/renderer/GL.h               src/renderer/GL.cpp
    src/renderer/Mesh.h             src/renderer/Mesh.cpp
    src/renderer/Material.h
    src/renderer/Texture.h          src/renderer/Texture.cpp
    src/animation/Animation.h       src/animation/Animation.cpp
    src/animation/AnimationSystem.h src/animation/AnimationSystem.cpp
    src/assets/Importers.h          src/assets/Importers.cpp
    src/assets/AssetManager.h       src/assets/AssetManager.cpp
    src/audio/AudioEngine.h         src/audio/AudioEngine.cpp
    src/audio/SoundBank.h           src/audio/SoundBank.cpp
    src/core/JobSystem.h            src/core/JobSystem.cpp
    src/environment/Environment.h   src/environment/Environment.cpp src/environment/EnvironmentConfig.cpp
    src/environment/WaterPhysics.h  src/environment/WaterPhysics.cpp
    src/environment/EnvironmentAudio.h src/environment/EnvironmentAudio.cpp
    src/environment/AcousticTracing.h src/environment/AcousticTracing.cpp
    src/renderer/EnvironmentRender.h src/renderer/EnvironmentShaders.h src/renderer/RendererEnvironment.cpp
    src/renderer/Shader.h           src/renderer/Shader.cpp
    src/renderer/Renderer.h         src/renderer/Renderer.cpp
    src/renderer/PhysicsDebugRenderer.h src/renderer/PhysicsDebugRenderer.cpp
    src/raytracing/PathTracer.h     src/raytracing/PathTracer.cpp
    src/renderer/vk/RenderGraph.h   src/renderer/vk/RenderGraph.cpp
    src/renderer/vk/VulkanRaster.h  src/renderer/vk/VulkanRaster.cpp
    src/navigation/NavWorld.h       src/navigation/NavWorld.cpp
    src/physics/PhysicsWorld.h      src/physics/PhysicsWorld.cpp src/physics/CharacterPhysics.inl
    src/streaming/SectorStreamer.h  src/streaming/SectorStreamer.cpp
    src/scripting/InteropTypes.h
    src/scripting/ScriptHost.h      src/scripting/ScriptHost.cpp
    src/gameplay/GameplayDriver.h   src/gameplay/GameplayDriver.cpp
    src/scene/GameplayGround.h      src/scene/GameplayGround.cpp
    src/scene/Testbed.h             src/scene/Testbed.cpp
    src/scene/EnvironmentDemo.h     src/scene/EnvironmentDemo.cpp
    src/scene/CityDemo.h            src/scene/CityDemo.cpp  src/scene/CityDemoEditor.cpp
    src/scene/CityAudio.h           src/scene/CityAudio.cpp
    src/scene/CityTextures.h        src/scene/CityTextures.cpp
    src/city/CityWorld.h            src/city/CityWorld.cpp
    src/scene/SoakTest.h            src/scene/SoakTest.cpp
    src/scene/Benchmark.h           src/scene/Benchmark.cpp
    src/tools/EnvironmentPanel.h    src/tools/EnvironmentPanel.cpp
    src/tools/EnvironmentActions.h  src/tools/EnvironmentActions.cpp
)

if(MAGE_BUILD_SHARED)
    add_library(MAGE_Engine SHARED ${MAGE_ENGINE_SOURCES} $<TARGET_OBJECTS:mage_imgui> $<TARGET_OBJECTS:mage_import> $<TARGET_OBJECTS:mage_recast>)
    set_target_properties(MAGE_Engine PROPERTIES
        DEFINE_SYMBOL MAGE_ENGINE_BUILD
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})
    target_compile_definitions(MAGE_Engine INTERFACE MAGE_ENGINE_SHARED)
    if(WIN32)
        set(_imgui_export "__declspec(dllexport)")
        set(_imgui_import "__declspec(dllimport)")
    else()
        set(_imgui_export "__attribute__((visibility(\"default\")))")
        set(_imgui_import "${_imgui_export}")
    endif()
    target_compile_definitions(mage_imgui PRIVATE "IMGUI_API=${_imgui_export}")
    target_compile_definitions(MAGE_Engine PRIVATE "IMGUI_API=${_imgui_export}" INTERFACE "IMGUI_API=${_imgui_import}")
else()
    add_library(MAGE_Engine STATIC ${MAGE_ENGINE_SOURCES} $<TARGET_OBJECTS:mage_imgui> $<TARGET_OBJECTS:mage_import> $<TARGET_OBJECTS:mage_recast>)
endif()

target_include_directories(MAGE_Engine PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
    $<TARGET_PROPERTY:mage_imgui,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:glfw,INTERFACE_INCLUDE_DIRECTORIES>)   # GLFW key codes for apps
target_include_directories(MAGE_Engine SYSTEM PRIVATE $<TARGET_PROPERTY:mage_import,INTERFACE_INCLUDE_DIRECTORIES> $<TARGET_PROPERTY:mage_recast,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_definitions(MAGE_Engine
    PUBLIC
        GLFW_INCLUDE_NONE
        GLM_ENABLE_EXPERIMENTAL
        GLM_FORCE_RADIANS
    PRIVATE
        MAGE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        $<$<PLATFORM_ID:Windows>:NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS>
)
if(WIN32)
    target_link_libraries(MAGE_Engine PRIVATE winmm)
endif()
target_link_libraries(MAGE_Engine
    PUBLIC  glm::glm
    PRIVATE glfw Jolt nlohmann_json::nlohmann_json $<$<PLATFORM_ID:Windows>:opengl32>
)
if(MAGE_HAS_VULKAN_RT)
    target_sources(MAGE_Engine PRIVATE
        src/raytracing/VulkanContext.h src/raytracing/VulkanContext.cpp
        src/raytracing/VulkanMemory.cpp
        "${MAGE_VOLK_SOURCE}")
    set_source_files_properties("${MAGE_VOLK_SOURCE}" src/raytracing/VulkanMemory.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/W0>")
    target_link_libraries(MAGE_Engine PRIVATE mage_vulkan)
    # Dear ImGui's Vulkan backend (display path): volk-loaded, dynamic rendering, compiled into the engine.
    target_sources(MAGE_Engine PRIVATE "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp")
    set_source_files_properties("${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp" PROPERTIES
        COMPILE_DEFINITIONS "IMGUI_IMPL_VULKAN_USE_VOLK"
        COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/W0>")
    add_dependencies(MAGE_Engine MAGE_Shaders)
endif()
if(MAGE_HAS_DOTNET)
    target_compile_definitions(MAGE_Engine PRIVATE MAGE_HAS_DOTNET=1)
    target_link_libraries(MAGE_Engine PRIVATE mage_nethost)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(MAGE_Engine PRIVATE ${CMAKE_DL_LIBS} pthread)
endif()

if(MSVC)
    target_compile_options(MAGE_Engine PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus /MP)
    # Exported classes hold STL members; safe because every module shares the same /MD CRT.
    target_compile_options(MAGE_Engine PUBLIC /wd4251 /wd4275)
else()
    target_compile_options(MAGE_Engine PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# -----------------------------------------------------------------------------
#  Executables
# -----------------------------------------------------------------------------
# Ship sector JSON + other assets next to the binaries (one target, so parallel builds don't race).
add_custom_target(MAGE_Assets ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets" "${MAGE_BIN_DIR}/assets"
    COMMENT "Copying assets"
    VERBATIM)

function(mage_add_executable target)
    add_executable(${target} ${ARGN})
    target_link_libraries(${target} PRIVATE MAGE_Engine)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus)
        set_property(TARGET ${target} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>")
    endif()
    if(UNIX)
        set_target_properties(${target} PROPERTIES BUILD_RPATH "\$ORIGIN" INSTALL_RPATH "\$ORIGIN")
    endif()

    add_dependencies(${target} MAGE_Assets)

    if(MAGE_HAS_DOTNET)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:mage_nethost>" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
        if(TARGET MAGE_Scripts)
            add_dependencies(${target} MAGE_Scripts)
        endif()
    endif()
endfunction()

mage_add_executable(MAGE_Runtime src/main.cpp)
mage_add_executable(MAGE_Editor  src/editor/EditorMain.cpp)

# -----------------------------------------------------------------------------
#  Tests (headless: no window, GPU or audio device):  ctest --test-dir build -C Release
# -----------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    mage_add_executable(MAGE_Tests tests/ImportTests.cpp)
    target_include_directories(MAGE_Tests SYSTEM PRIVATE $<TARGET_PROPERTY:mage_import,INTERFACE_INCLUDE_DIRECTORIES>)
    add_test(NAME import COMMAND MAGE_Tests)
    mage_add_executable(MAGE_AnimationTests tests/AnimationTests.cpp)
    add_test(NAME animation COMMAND MAGE_AnimationTests)
    mage_add_executable(MAGE_CharacterTests tests/CharacterTests.cpp)
    add_test(NAME character COMMAND MAGE_CharacterTests)
    mage_add_executable(MAGE_GameplayTests tests/GameplayTests.cpp)
    add_test(NAME gameplay COMMAND MAGE_GameplayTests)
    add_test(NAME gameplay_city_gl COMMAND MAGE_Runtime --city-gameplay-check --city-vehicles 28 --city-peds 30 --gl --raster --background --no-scripts --quit-after 70)
    set_tests_properties(gameplay_city_gl PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 150)
    if(MAGE_HAS_VULKAN_RT)
        add_test(NAME gameplay_city_vk COMMAND MAGE_Runtime --city-gameplay-check --city-vehicles 28 --city-peds 30 --vulkan --raster --background --no-scripts --quit-after 70)
        set_tests_properties(gameplay_city_vk PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 150)
        add_test(NAME gameplay_city_scripted COMMAND MAGE_Runtime --city-gameplay-check --city-vehicles 28 --city-peds 30 --vulkan --raster --background --quit-after 70)
        set_tests_properties(gameplay_city_scripted PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 150)
    endif()
    add_test(NAME gameplay_runtime COMMAND MAGE_Runtime --gameplay-check --gl --raster --background --no-scripts --quit-after 35)
    set_tests_properties(gameplay_runtime PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 90)
    if(MAGE_HAS_DOTNET)
        add_test(NAME gameplay_csharp COMMAND MAGE_Runtime --gameplay-check --gl --raster --background --quit-after 35)
        set_tests_properties(gameplay_csharp PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 90)
    endif()
    mage_add_executable(MAGE_NavTests tests/NavTests.cpp)
    add_test(NAME navigation COMMAND MAGE_NavTests)
    mage_add_executable(MAGE_CityAudioTests tests/CityAudioTests.cpp)
    add_test(NAME city_audio COMMAND MAGE_CityAudioTests)
    add_test(NAME city_editor_mouse COMMAND MAGE_Runtime --city --city-mode explore --city-editor --city-edit-test --gl --raster --background --no-scripts --quit-after 14)
    set_tests_properties(city_editor_mouse PROPERTIES WORKING_DIRECTORY "${MAGE_BIN_DIR}" TIMEOUT 120)
    mage_add_executable(MAGE_AudioTests tests/AudioTests.cpp)
    add_test(NAME audio COMMAND MAGE_AudioTests)
    mage_add_executable(MAGE_AudioSignalTests tests/AudioSignalTests.cpp)
    add_test(NAME audio_signal COMMAND MAGE_AudioSignalTests)
    mage_add_executable(MAGE_EnvironmentTests tests/EnvironmentTests.cpp)
    add_test(NAME environment COMMAND MAGE_EnvironmentTests)
    mage_add_executable(MAGE_VulkanRasterTests tests/VulkanRasterTests.cpp)
    add_test(NAME vulkan_raster COMMAND MAGE_VulkanRasterTests)
    # The real runtime through the Vulkan display path (falls back to OpenGL on machines without Vulkan); writes a scene screenshot.
    add_test(NAME vulkan_display_smoke COMMAND MAGE_Runtime --vulkan --raster --background --no-scripts --no-streaming --quit-after 4
             --screenshot ${CMAKE_BINARY_DIR}/vulkan_display_smoke.bmp)
    set_tests_properties(vulkan_display_smoke PROPERTIES TIMEOUT 75 PASS_REGULAR_EXPRESSION "Screenshot saved")
    add_test(NAME vulkan_editor_smoke COMMAND MAGE_Editor --vulkan --background --quit-after 4 --screenshot ${CMAKE_BINARY_DIR}/vulkan_editor_smoke.bmp)
    set_tests_properties(vulkan_editor_smoke PROPERTIES TIMEOUT 75 PASS_REGULAR_EXPRESSION "Screenshot saved")
    # Path tracing (when the GPU has ray queries) shown through the Vulkan display path.
    add_test(NAME vulkan_pt_smoke COMMAND MAGE_Runtime --vulkan --background --no-scripts --no-streaming --weather rain --quit-after 5
             --screenshot ${CMAKE_BINARY_DIR}/vulkan_pt_smoke.bmp)
    set_tests_properties(vulkan_pt_smoke PROPERTIES TIMEOUT 75 PASS_REGULAR_EXPRESSION "Screenshot saved")
endif()

# -----------------------------------------------------------------------------
#  mage_city - renderer independent city simulation (road/lane graph, signals, traffic,
#  pedestrians). Depends only on glm + nlohmann_json; the tests and the benchmark pull in the
#  engine's JobSystem source directly so they build without the renderer.
# -----------------------------------------------------------------------------
add_library(mage_city STATIC
    src/city/CityTypes.h
    src/city/SpatialGrid.h
    src/city/CityDesc.h             src/city/CityDesc.cpp
    src/city/RoadNetwork.h          src/city/RoadNetwork.cpp
    src/city/TrafficSignals.h       src/city/TrafficSignals.cpp
    src/city/CityShared.h
    src/city/TrafficSim.h           src/city/TrafficSim.cpp
    src/city/PedestrianSim.h        src/city/PedestrianSim.cpp
    src/city/CitySim.h              src/city/CitySim.cpp
    src/city/CityGeometry.h         src/city/CityGeometry.cpp
    src/city/CameraPath.h           src/city/CameraPath.cpp
    src/city/CityEditor.h           src/city/CityEditor.cpp)
target_include_directories(mage_city PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(mage_city PUBLIC GLM_FORCE_RADIANS)
target_link_libraries(mage_city PUBLIC glm::glm PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(mage_city PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(MAGE_Engine PRIVATE mage_city)   # city simulation / geometry used by the Project Metropolis demo
if(MSVC)
    target_compile_options(mage_city PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus /MP)
else()
    target_compile_options(mage_city PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
# Engine integration (ECS sync, streaming, interpolation, visual state). Needs the engine's ECS
# (Registry/components); the engine target links this library, the standalone tests compile
# src/core/ECS.cpp themselves (mage_city_ecs).
add_library(mage_city_world STATIC src/city/CityWorld.h src/city/CityWorld.cpp src/city/CityDebugView.h src/city/CityDebugView.cpp)
target_link_libraries(mage_city_world PUBLIC mage_city)
set_target_properties(mage_city_world PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(mage_city_world PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus /MP)
endif()
if(BUILD_TESTING)
    add_library(mage_city_ecs STATIC src/core/ECS.h src/core/ECS.cpp)
    target_include_directories(mage_city_ecs PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(mage_city_ecs PUBLIC glm::glm)
    set_target_properties(mage_city_ecs PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(mage_city_jobs STATIC src/core/JobSystem.h src/core/JobSystem.cpp)
    target_include_directories(mage_city_jobs PUBLIC "${CMAKE_SOURCE_DIR}/src")
    set_target_properties(mage_city_jobs PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(UNIX AND NOT APPLE)
        target_link_libraries(mage_city_jobs PUBLIC pthread)
    endif()
    function(mage_add_city_executable target)
        add_executable(${target} ${ARGN})
        target_link_libraries(${target} PRIVATE mage_city mage_city_jobs)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus)
        endif()
        set_target_properties(${target} PROPERTIES FOLDER "city")
    endfunction()
    mage_add_city_executable(MAGE_CityTests tests/CityTests.cpp)
    add_test(NAME city COMMAND MAGE_CityTests)
    mage_add_city_executable(MAGE_CityBench tests/CityBench.cpp)
    add_test(NAME city_bench_smoke COMMAND MAGE_CityBench --smoke)
    mage_add_city_executable(MAGE_CityIntegrationTests tests/CityIntegrationTests.cpp)
    target_link_libraries(MAGE_CityIntegrationTests PRIVATE mage_city_world mage_city_ecs)
    target_compile_definitions(MAGE_CityIntegrationTests PRIVATE MAGE_CITY_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets/city")
    add_test(NAME city_integration COMMAND MAGE_CityIntegrationTests)
    mage_add_city_executable(MAGE_CityIntegrationBench tests/CityIntegrationBench.cpp)
    target_link_libraries(MAGE_CityIntegrationBench PRIVATE mage_city_world mage_city_ecs)
    target_compile_definitions(MAGE_CityIntegrationBench PRIVATE MAGE_CITY_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets/city")
    add_test(NAME city_integration_bench_smoke COMMAND MAGE_CityIntegrationBench --smoke)
    mage_add_city_executable(MAGE_CityToolsTests tests/CityToolsTests.cpp)
    target_compile_definitions(MAGE_CityToolsTests PRIVATE MAGE_CITY_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets/city")
    add_test(NAME city_tools COMMAND MAGE_CityToolsTests)
    # Software showcase / screenshot tool: renders the generated district with the CPU debug rasterizer.
    mage_add_city_executable(MAGE_CityShowcase src/tools/CityShowcase.cpp)
    target_link_libraries(MAGE_CityShowcase PRIVATE mage_city_world mage_city_ecs)
endif()

if(MSVC)
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT MAGE_Runtime)
endif()

message(STATUS "MAGE: shared engine ${MAGE_BUILD_SHARED}, Vulkan RT ${MAGE_HAS_VULKAN_RT}, C# scripting ${MAGE_HAS_DOTNET}  (binaries -> ${CMAKE_BINARY_DIR}/bin/<Config>)")
