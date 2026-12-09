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

# Prepare data needed for the target.
# NOTE: The target name is also provided to the parent scope.
set(_TARGET "hvt_schemas")
set(_SCHEMAS_TARGET ${_TARGET} PARENT_SCOPE)
set(_SCHEMAS_INCLUDE_DIR "${_HVT_INCLUDE_DIR}/hvt/schemas")

# Collect the source and header files.
# NOTE: The schema classes are generated from renderPipelineSchemas.py by hdGenSchema.py; api.h,
#       schemaTypeDefs.h and renderPipelineSchemas.h are hand-written.
set(_SOURCE_FILES
    "renderPipelineBoundingBoxSchema.cpp"
    "renderPipelineDrawSchema.cpp"
    "renderPipelineSchema.cpp"
    "renderPipelineStepSchema.cpp"
    "renderPipelinesSchema.cpp"
)
set(_HEADER_FILES
    "${_SCHEMAS_INCLUDE_DIR}/api.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelineBoundingBoxSchema.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelineDrawSchema.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelineSchema.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelineSchemas.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelineStepSchema.h"
    "${_SCHEMAS_INCLUDE_DIR}/renderPipelinesSchema.h"
    "${_SCHEMAS_INCLUDE_DIR}/schemaTypeDefs.h"
)

# Define the library.
hvt_add_sublibrary(${_TARGET}
    SOURCES ${_SOURCE_FILES}
    HEADERS ${_HEADER_FILES}
)

# Set the required include directories for the library.
target_include_directories(${_TARGET}
    PUBLIC
        "$<BUILD_INTERFACE:${_HVT_INCLUDE_DIR}>"
        "$<INSTALL_INTERFACE:include>"
)

# The generated sources cannot be edited, so their TF_*_TOKENS macros (which pass an empty variadic
# argument) cannot be wrapped in pragmas as elsewhere in HVT. Clients use renderPipelineSchemas.h,
# which does wrap them.
if(CMAKE_CXX_COMPILER_ID MATCHES "[C|c]lang")
    target_compile_options(${_TARGET} PRIVATE -Wno-gnu-zero-variadic-macro-arguments)
elseif(MSVC)
    target_compile_options(${_TARGET} PRIVATE /wd4003)
endif()

# Link to the relevant OpenUSD targets. This will populate include directories, link libraries, etc.
# for both the OpenUSD targets and their own dependencies.
target_link_libraries(${_TARGET}
    PUBLIC hd
)

# Add the target to the export set for HVT.
hvt_install_sublibrary(${_TARGET} ${_EXPORT_NAME})
