// Copyright 2026 Autodesk, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

/// Includes all the render pipeline schemas. Include this header rather than the generated ones:
/// their TF_DECLARE_PUBLIC_TOKENS declarations warn with -Wpedantic, like the Pixar headers do.

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4003)
#endif
// clang-format on

#include <hvt/schemas/renderPipelineBoundingBoxSchema.h>
#include <hvt/schemas/renderPipelineDrawSchema.h>
#include <hvt/schemas/renderPipelineSchema.h>
#include <hvt/schemas/renderPipelineStepSchema.h>
#include <hvt/schemas/renderPipelinesSchema.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
