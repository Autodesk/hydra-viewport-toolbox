# Copyright 2026 Autodesk, Inc.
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

# The single, shared implementation of the vendored stb_image and stb_image_write libraries. The
# implementation is compiled once here so that the test framework and any consumer (e.g. a
# downstream library) link the same symbols instead of each embedding their own copy.
# Consumers include the headers as <stb/stb_image.h> and <stb/stb_image_write.h>.

set(_TARGET "hvt_stb")

add_library(${_TARGET} STATIC
    stb_image.h
    stb_image_write.h
    stb_image_impl.cpp
)
add_library(hvt::${_TARGET} ALIAS ${_TARGET})

# Consumers may embed this static library into a shared library.
set_target_properties(${_TARGET} PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    FOLDER "Externals"
)

target_include_directories(${_TARGET}
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/..>"
        "$<INSTALL_INTERFACE:include/hvt/externals>"
)

# Part of the main hvt package: a downstream project gets it through find_package(hvt).
install(TARGETS ${_TARGET}
    EXPORT hvtTargets
    ARCHIVE DESTINATION lib
)

install(FILES stb_image.h stb_image_write.h
    DESTINATION include/hvt/externals/stb
)
