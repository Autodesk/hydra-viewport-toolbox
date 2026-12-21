# Copyright 2025 Autodesk, Inc.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Prepare data needed for the target.
# NOTE: The target name is also provided to the parent scope.
set(_TARGET "hvt_test")
set(_TEST_TARGET ${_TARGET} PARENT_SCOPE)

# The directory holding the shared test precompiled header, for use by the sub-directories.
set(_HVT_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

#---------------------------------------------------------------------------------------------------

# This section lists all the third-party dependencies only needed by the unit tests.

# Find vcpkg-provided packages
find_package(GTest CONFIG REQUIRED)
find_package(SDL2 CONFIG REQUIRED)
find_package(glew CONFIG REQUIRED)

# Find Google Benchmark if benchmarks are enabled
if (ENABLE_BENCHMARKS)
    find_package(benchmark CONFIG REQUIRED)
endif()

#---------------------------------------------------------------------------------------------------

# The rendering test framework library (hvt_test_framework) is defined at the top level, guarded by
# HVT_BUILD_TEST_FRAMEWORK, so that embedders can build it too. It is already available here.

#---------------------------------------------------------------------------------------------------

add_executable(${_TARGET}
    main.cpp
    howTos/howTo01_CreateHgiImplementation.cpp
    howTos/howTo02_CreateOneFramePass.cpp
    howTos/howTo03_CreateTwoFramePasses.cpp
    howTos/howTo04_CreateACustomRenderTask.cpp
    howTos/howTo05_UseSSAORenderTask.cpp
    howTos/howTo06_UseFXAARenderTask.cpp
    howTos/howTo07_UseIncludeExclude.cpp
    howTos/howTo08_UseBoundingBoxSceneIndex.cpp
    howTos/howTo09_UseWireFrameSceneIndex.cpp
    howTos/howTo10_CustomListOfTasks.cpp
    howTos/howTo11_UseSkyDomeTask.cpp
    howTos/howTo19_UseWBOITRenderTask.cpp
    howTos/howTo20_UseOutlineTasks.cpp
    howTos/howTo21_UseOutlineManager.cpp
    howTos/howTo22_UseOutlineInstanceTargets.cpp
    howTos/howTo23_UseTileIterator.cpp
    tests/composeTaskHelpers.cpp
    tests/composeTaskHelpers.h
    tests/testComposeTask.cpp
    tests/testMaterial.cpp
    tests/testEngineHelpers.cpp
    tests/testFramePass.cpp
    tests/testFramePasses.cpp
    tests/testGeometryHelpers.cpp
    tests/testGlobalMaterial.cpp
    tests/testTaskHelpers.cpp
    tests/testMultiSampling.cpp
    tests/testPartialModel.cpp
    tests/testPartialDisplay.cpp
    tests/testSearches.cpp
    tests/testTaskManager.cpp
    tests/testThreeFramePasses.cpp
    tests/testTileIterator.cpp
    tests/testTransparencyTaskOrder.cpp
    tests/testVisualizeAOV.cpp
    tests/testDataSource.cpp
    tests/testPathUtils.cpp
    tests/testRenderPipelineRendering.cpp
    tests/testRenderPipelineTasks.cpp
    tests/testWboitTask.cpp
    tests/testPageableBuffer.cpp
    tests/testOutlineTasks.cpp
    tests/testOutlineManager.cpp
    tests/testBoundingBoxSceneIndex.cpp
)

# Use the shared test precompiled header.
# NOTE: A group of its own, because the test executable and the test framework library do not
# compile with the same preprocessor definitions.
hvt_enable_precompiled_header(${_TARGET} "${_HVT_TEST_DIR}/pch.h" test)

# Is the generator a multi-config one?
# Note: The multi-configuration generators always append the build type to the output directories
# (where the single-configuration generators do not) invalidating/changing some predefined paths.
get_cmake_property(_MULTI_CONFIG GENERATOR_IS_MULTI_CONFIG)

# On Windows, copy USD DLLs and plugins to the test executable directory
if (WIN32)
    if(_MULTI_CONFIG)
        set(_CONFIGS ${CMAKE_CONFIGURATION_TYPES})
    else()
        set(_CONFIGS ${CMAKE_BUILD_TYPE})
    endif()

    foreach(_CONFIG IN LISTS _CONFIGS)
        if(_MULTI_CONFIG)
            if(_CONFIG STREQUAL Debug)
                set(_SRC "${OPENUSD_INSTALL_PATH_DEBUG}")
            else()
                set(_SRC "${OPENUSD_INSTALL_PATH}")
            endif()
            set(_DST "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${_CONFIG}")
        else()
            set(_SRC "${OPENUSD_INSTALL_PATH}")
            set(_DST "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        endif()

        # By default, the OpenUSD build from vcpkg only uses the official repo and the 'origin/dev' branch.
        # Then the ENABLE_ADSK_OPENUSD_PENDING cmake variable can only be false.
        if (NOT USE_LOCAL_USD)
            if (ENABLE_ADSK_OPENUSD_PENDING)
                message(FATAL_ERROR "ENABLE_ADSK_OPENUSD_PENDING and vcpkg cannot be defined at the same time")
            endif()

            # vcpkg & origin/dev
            file(GLOB dll_files "${_SRC}/bin/*.dll")
            file(COPY ${dll_files} DESTINATION "${_DST}")
            file(GLOB pdb_files "${_SRC}/bin/*.pdb")
            file(COPY ${pdb_files} DESTINATION "${_DST}")

            file(GLOB plugin_files "${_SRC}/plugin/usd/*")
            file(COPY ${plugin_files} DESTINATION "${_DST}/usd")

            file(GLOB more_plugin_files "${_SRC}/bin/usd/*")
            file(COPY ${more_plugin_files} DESTINATION "${_DST}/usd")
            # Older usd vcpkg ports install the top-level plugInfo.json under lib/usd instead of bin/usd
            if (EXISTS "${_SRC}/lib/usd/plugInfo.json")
                file(COPY "${_SRC}/lib/usd/plugInfo.json" DESTINATION "${_DST}/usd")
            endif()
        else()
            # local USD
            file(GLOB dll_files "${_SRC}/bin/*.dll")
            file(COPY ${dll_files} DESTINATION "${_DST}")
            file(GLOB pdb_files "${_SRC}/bin/*.pdb")
            file(COPY ${pdb_files} DESTINATION "${_DST}")

            file(GLOB dll_files "${_SRC}/lib/*.dll")
            file(COPY ${dll_files} DESTINATION "${_DST}")

            file(GLOB plugin_files "${_SRC}/plugin/usd/*")
            file(COPY ${plugin_files} DESTINATION "${_DST}/usd")

            file(GLOB more_plugin_files "${_SRC}/lib/usd/*")
            file(COPY ${more_plugin_files} DESTINATION "${_DST}/usd")
        endif()

    endforeach()
endif()

target_link_libraries(${_TARGET}
    PRIVATE
        GTest::gtest_main
        OpenGL::GL
        hdx
        hvt_test_framework
)

# Link Vulkan only if enabled.
if(HVT_ENABLE_VULKAN)
    target_link_libraries(${_TARGET}
        PRIVATE
            Vulkan::Vulkan
    )
endif()

#---------------------------------------------------------------------------------------------------

# This section defines & discovers the unit tests.

include(GoogleTest)

# Delay test discovery which has a better chance at finding appropriate runtime dependencies
# fixing the error of running test executable during the build.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

# On headless Vulkan hosts, HdRendererPlugin::CreateDelegate() probes the platform default Hgi
# (HgiGL unless HGI_ENABLE_VULKAN is set) and refuses Storm. When the Vulkan backend is selected and
# the variable is unset, hvt_test restarts itself with it, including when ctest runs the binary.
# Register the test with CTest and allow more time to discover the tests.
gtest_discover_tests(hvt_test
    DISCOVERY_TIMEOUT 30
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
)

#---------------------------------------------------------------------------------------------------

# This section defines the benchmark executable (if enabled).

option(ENABLE_BENCHMARK_MEMORY_TRACKER
    "Enable memory tracking in benchmarks via benchmark::MemoryManager" OFF)

if (ENABLE_BENCHMARKS)
    set(_BENCHMARK_TARGET "hvt_benchmark")

    add_executable(${_BENCHMARK_TARGET}
        benchmarks/benchmarkPageableBuffer.cpp
    )

    hvt_enable_precompiled_header(${_BENCHMARK_TARGET} "${_HVT_TEST_DIR}/pch.h" benchmark)

    target_link_libraries(${_BENCHMARK_TARGET}
        PRIVATE
            benchmark::benchmark
            OpenGL::GL
            hdx
            hvt_test_framework
    )

    if (ENABLE_BENCHMARK_MEMORY_TRACKER)
        target_compile_definitions(${_BENCHMARK_TARGET} PRIVATE ENABLE_MEMORY_TRACKER)
        if (WIN32)
            target_link_libraries(${_BENCHMARK_TARGET} PRIVATE psapi)
        endif()
    else()
        target_link_libraries(${_BENCHMARK_TARGET} PRIVATE benchmark::benchmark_main)
    endif()

    # Set output directory for benchmark executable
    set_target_properties(${_BENCHMARK_TARGET} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    )
endif()
