// Copyright 2025 Autodesk, Inc.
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

#define _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING

#ifdef __APPLE__
#include "TargetConditionals.h"
#endif

// Include the appropriate test context declaration.
#include <RenderingFramework/TestContextCreator.h>
#include <RenderingFramework/TestFlags.h>
#include <RenderingFramework/TiledTestSupport.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/taskManager.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/tasks/aovInputTask.h>
#include <hvt/tasks/blurTask.h>
#include <hvt/tasks/pickViewParams.h>

#include <pxr/pxr.h>

#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hdSt/light.h>
#include <pxr/imaging/hdx/aovInputTask.h>
#include <pxr/imaging/hdx/colorCorrectionTask.h>
#include <pxr/imaging/hdx/colorizeSelectionTask.h>
#include <pxr/imaging/hdx/oitResolveTask.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/presentTask.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/shadowTask.h>
#include <pxr/imaging/hdx/simpleLightTask.h>
#include <pxr/imaging/hdx/tokens.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <stdexcept>

PXR_NAMESPACE_USING_DIRECTIVE

HVT_TEST(TestViewportToolbox, framePassUID)
{
    // The unit tests the name & unique identifier using the various ways to create a frame pass
    // instance.

    {
        // That's the case when code does not care about the content of the unique identifier.

        static const std::string name { "Main" };
        hvt::FramePass fp(name);
        ASSERT_EQ(fp.GetName(), name);

        static const std::string res { "/framePass_Main_" };
        ASSERT_TRUE(fp.GetPath().GetAsString().compare(0, res.length(), res) == 0);
    }

    {
        static const std::string name { "/Main" };
        hvt::FramePass fp(name);
        ASSERT_EQ(fp.GetName(), name);

        static const std::string res { "/Main_" };
        ASSERT_TRUE(fp.GetPath().GetAsString().compare(0, res.length(), res) == 0);
    }

    {
        static const std::string name { "Main" };
        hvt::FramePass fp(name, SdfPath::EmptyPath());
        ASSERT_EQ(fp.GetName(), name);

        static const std::string res { "/framePass_Main_" };
        ASSERT_TRUE(fp.GetPath().GetAsString().compare(0, res.length(), res) == 0);
    }

    {
        static const std::string name { "/Main" };
        hvt::FramePass fp(name, SdfPath::EmptyPath());
        ASSERT_EQ(fp.GetName(), name);

        static const std::string res { "/Main_" };
        ASSERT_TRUE(fp.GetPath().GetAsString().compare(0, res.length(), res) == 0);
    }

    // The next case is the most appropriate ones when code needs a very specific
    // unique identifier.

    {
        static const std::string name { "Main" };
        static const SdfPath uid { "/UniqueId" };

        hvt::FramePass fp(name, uid);
        ASSERT_EQ(fp.GetName(), name);
        ASSERT_EQ(fp.GetPath(), uid);
    }
}

// FIXME: Android unit test framework does not report the error message, make it impossible to fix
// issues. Refer to OGSMOD-5546.
//
#if defined(__ANDROID__) || defined(__APPLE__) || defined(__linux__)
HVT_TEST(TestViewportToolbox, DISABLED_testFramePassColorSpace)
#else
HVT_TEST(TestViewportToolbox, testFramePassColorSpace)
#endif
{
    // The goal of the unit test is to validate the colorspace value in FramePassParams is properly
    // assigned to the HdxColorCorrection parameters.

    // Prepares a test context and loads the sample file.

    auto testContext = TestHelpers::CreateTestContext();

    // Creates the render index.

    hvt::RenderIndexProxyPtr pRenderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(pRenderIndexProxy, rendererDesc);

    {
        // Creates the frame pass.

        static const SdfPath uid { "/TestFramePass" };
        hvt::FramePassDescriptor desc { pRenderIndexProxy->RenderIndex(), uid, {}, {} };
        auto framePass = std::make_unique<hvt::FramePass>(desc.uid.GetText());
        framePass->Initialize(desc);

        // Creates the default list of tasks.

        const auto [taskIds, renderTaskIds] =
            framePass->CreatePresetTasks(hvt::FramePass::PresetTaskLists::Default);

        // Sets a different colorspace using the FramePass params.

        static const TfToken kColorCorrectionMode("openColorIO");
        hvt::FramePassParams& params = framePass->params();
        params.colorspace            = kColorCorrectionMode;

        // Call the commit functions.

        hvt::TaskManagerPtr& taskManager = framePass->GetTaskManager();

        taskManager->CommitTaskValues(hvt::TaskFlagsBits::kExecutableBit);

        // Make sure the frame pass colorspace was assigned to the HdxColorCorrectionTaskParam.

        const SdfPath kColorCorrectionPath =
            taskManager->GetTaskPath(HdxPrimitiveTokens->colorCorrectionTask);
        auto paramValue = taskManager->GetTaskValue(kColorCorrectionPath, HdTokens->params);
        auto colorCorrectionParams = paramValue.Get<HdxColorCorrectionTaskParams>();
        ASSERT_EQ(colorCorrectionParams.colorCorrectionMode, kColorCorrectionMode);
    }
}

HVT_TEST(TestViewportToolbox, testFramePassSceneCameraBinding)
{
    auto testContext = TestHelpers::CreateTestContext();

    hvt::RenderIndexProxyPtr pRenderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(pRenderIndexProxy, rendererDesc);

    static const SdfPath uid { "/TestFramePass" };
    static const SdfPath sceneCameraPath { "/World/SceneCamera" };
    static const SdfPath freeCameraPath = uid.AppendChild(TfToken("camera"));

    hvt::FramePassDescriptor desc { pRenderIndexProxy->RenderIndex(), uid, {}, {} };
    auto framePass = std::make_unique<hvt::FramePass>(desc.uid.GetText());
    framePass->Initialize(desc);

    framePass->CreatePresetTasks(hvt::FramePass::PresetTaskLists::Minimal);

    hvt::FramePassParams& params = framePass->params();
    params.renderBufferSize      = GfVec2i(64, 64);
    params.viewInfo.framing      = hvt::ViewParams::GetDefaultFraming(64, 64);
    params.viewInfo.viewMatrix.SetIdentity();
    params.viewInfo.projectionMatrix.SetIdentity();

    // Host-bound scene camera must survive GetRenderTasks.
    params.renderParams.camera = sceneCameraPath;
    framePass->GetRenderTasks();
    EXPECT_EQ(params.renderParams.camera, sceneCameraPath);

    // Default (empty) path binds the HVT free camera.
    params.renderParams.camera = SdfPath();
    framePass->GetRenderTasks();
    EXPECT_EQ(params.renderParams.camera, freeCameraPath);
}

HVT_TEST(TestViewportToolbox, testFramePassTaskContextData)
{
    auto testContext = TestHelpers::CreateTestContext();

    hvt::RenderIndexProxyPtr pRenderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(pRenderIndexProxy, rendererDesc);

    static const SdfPath uid { "/TestFramePassTaskContext" };
    hvt::FramePassDescriptor desc { pRenderIndexProxy->RenderIndex(), uid, {}, {} };
    auto framePass = std::make_unique<hvt::FramePass>(desc.uid.GetText());
    framePass->Initialize(desc);

    static const TfToken key("testTaskContextKey");

    // A key that was never set is not found, and the output is left untouched.
    VtValue value(7);
    EXPECT_FALSE(framePass->GetTaskContextData(key, &value));
    ASSERT_TRUE(value.IsHolding<int>());
    EXPECT_EQ(value.UncheckedGet<int>(), 7);

    // A value set on the frame pass is read back.
    framePass->SetTaskContextData(key, VtValue(42));
    EXPECT_TRUE(framePass->GetTaskContextData(key, &value));
    ASSERT_TRUE(value.IsHolding<int>());
    EXPECT_EQ(value.UncheckedGet<int>(), 42);

    // Setting it again replaces the value.
    framePass->SetTaskContextData(key, VtValue(43));
    EXPECT_TRUE(framePass->GetTaskContextData(key, &value));
    EXPECT_EQ(value.UncheckedGet<int>(), 43);
}

namespace
{

// What the picking tasks found in the task context during the last pick.
struct PickViewRecord
{
    int executeCount { 0 };
    std::optional<hvt::PickViewParams> view;
};

PickViewRecord& _GetPickViewRecord()
{
    static PickViewRecord record;
    return record;
}

// A picking task that records the PickViewParams of the task context, as FlashPickTask reads it.
class PickViewRecorderTask : public HdTask
{
public:
    PickViewRecorderTask(HdSceneDelegate* /*delegate*/, SdfPath const& id) : HdTask(id) {}

    void Sync(
        HdSceneDelegate* /*delegate*/, HdTaskContext* /*ctx*/, HdDirtyBits* dirtyBits) override
    {
        *dirtyBits = HdChangeTracker::Clean;
    }

    void Prepare(HdTaskContext* /*ctx*/, HdRenderIndex* /*renderIndex*/) override {}

    void Execute(HdTaskContext* ctx) override
    {
        PickViewRecord& record = _GetPickViewRecord();
        ++record.executeCount;
        record.view.reset();
        const auto it = ctx->find(hvt::PickViewParams::GetToken());
        if (it != ctx->end() && it->second.IsHolding<hvt::PickViewParams>())
        {
            record.view = it->second.UncheckedGet<hvt::PickViewParams>();
        }
    }
};

} // anonymous namespace

HVT_TEST(TestViewportToolbox, testFramePassPickView)
{
    auto testContext = TestHelpers::CreateTestContext();

    hvt::RenderIndexProxyPtr pRenderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(pRenderIndexProxy, rendererDesc);

    // Declared before the frame pass, which keeps the commit callback reading it.
    bool throwOnCommit = false;

    static const SdfPath uid { "/TestFramePassPickView" };
    hvt::FramePassDescriptor desc { pRenderIndexProxy->RenderIndex(), uid, {}, {} };
    auto framePass = std::make_unique<hvt::FramePass>(desc.uid.GetText());
    framePass->Initialize(desc);

    // The only picking task. Its commit callback runs at each pick and can throw, as an
    // application's can.
    auto fnCommit = [&throwOnCommit](hvt::TaskManager::GetTaskValueFn const&,
                        hvt::TaskManager::SetTaskValueFn const&)
    {
        if (throwOnCommit)
        {
            throw std::runtime_error("Commit failure");
        }
    };
    framePass->GetTaskManager()->AddTask<PickViewRecorderTask>(TfToken("pickViewRecorderTask"), 0,
        fnCommit, SdfPath(), hvt::TaskManager::InsertionOrder::insertAtEnd,
        hvt::TaskFlagsBits::kPickingTaskBit);

    HdxPickHitVector hits;
    HdxPickTaskContextParams pickParams = framePass->GetDefaultPickParams();
    pickParams.outHits                  = &hits;

    hvt::PickViewParams view;
    view.cameraId             = SdfPath("/World/PickedViewCamera");
    view.framing              = CameraUtilFraming(GfRect2i(GfVec2i(0, 0), 64, 48));
    view.overrideWindowPolicy = CameraUtilDontConform;
    view.pickRegion           = GfRect2i(GfVec2i(10, 20), 4, 4);

    VtValue value;

    // The view reaches the picking tasks unchanged, and is only in the task context during the
    // pick.
    _GetPickViewRecord() = {};
    framePass->Pick(pickParams, view);
    EXPECT_EQ(_GetPickViewRecord().executeCount, 1);
    ASSERT_TRUE(_GetPickViewRecord().view.has_value());
    EXPECT_EQ(*_GetPickViewRecord().view, view);
    EXPECT_FALSE(framePass->GetTaskContextData(hvt::PickViewParams::GetToken(), &value));

    // An empty camera is replaced with the camera of the frame pass's last render.
    static const SdfPath lastRenderCamera { "/World/LastRenderCamera" };
    framePass->params().renderParams.camera = lastRenderCamera;
    hvt::PickViewParams viewWithoutCamera   = view;
    viewWithoutCamera.cameraId              = SdfPath();
    _GetPickViewRecord()                    = {};
    framePass->Pick(pickParams, viewWithoutCamera);
    ASSERT_TRUE(_GetPickViewRecord().view.has_value());
    EXPECT_EQ(_GetPickViewRecord().view->cameraId, lastRenderCamera);
    EXPECT_EQ(_GetPickViewRecord().view->pickRegion, view.pickRegion);

    // A later pick without a view finds none.
    _GetPickViewRecord() = {};
    framePass->Pick(pickParams);
    EXPECT_EQ(_GetPickViewRecord().executeCount, 1);
    EXPECT_FALSE(_GetPickViewRecord().view.has_value());

    // A pick that throws removes the view too, so a later pick without a view finds none.
    throwOnCommit = true;
    EXPECT_THROW(framePass->Pick(pickParams, view), std::runtime_error);
    throwOnCommit = false;
    EXPECT_FALSE(framePass->GetTaskContextData(hvt::PickViewParams::GetToken(), &value));

    _GetPickViewRecord() = {};
    framePass->Pick(pickParams);
    EXPECT_EQ(_GetPickViewRecord().executeCount, 1);
    EXPECT_FALSE(_GetPickViewRecord().view.has_value());
}

void TestDynamicFramePassParams(
    std::function<GfVec2i(const TestHelpers::TestContext&, int)> getRenderSize,
    std::function<GfMatrix4d(TestHelpers::TestStage&, int)> getViewMatrix,
    std::function<GlfSimpleLightVector(TestHelpers::TestStage&, int)> getLights,
    const std::string& imageFile, const std::string& baselineFile = "")
{
    auto context = TestHelpers::CreateTestContext();
    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;

    // Defines the main frame pass i.e., the one containing the scene to display.

    {
        // Creates the render index.

        hvt::RendererDescriptor renderDesc;
        renderDesc.hgiDriver    = &context->_backend->hgiDriver();
        renderDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndex, renderDesc);

        // Creates the scene index.

        auto sceneIndex = hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
        renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, SdfPath::AbsoluteRootPath());

        // Creates the frame pass instance.

        hvt::FramePassDescriptor passDesc;
        passDesc.renderIndex = renderIndex->RenderIndex();
        passDesc.uid         = SdfPath("/sceneFramePass");
        sceneFramePass       = hvt::ViewportEngine::CreateFramePass(passDesc);
    }

    // Renders 10 times (i.e., arbitrary number to guarantee best result).
    int frameCount = 10;

    auto render = [&]()
    {
        // Get parameters (some might be changing dynamically).
        auto renderSize = getRenderSize(*context, frameCount);
        auto lights     = getLights(stage, frameCount);
        auto viewMatrix = getViewMatrix(stage, frameCount);

        auto& params = sceneFramePass->params();

        params.renderBufferSize = renderSize;
        params.viewInfo.framing =
            hvt::ViewParams::GetDefaultFraming(renderSize[0], renderSize[1]);

        params.viewInfo.viewMatrix       = viewMatrix;
        params.viewInfo.projectionMatrix = stage.projectionMatrix();
        params.viewInfo.lights           = lights;
        params.viewInfo.material         = stage.defaultMaterial();
        params.viewInfo.ambient          = stage.defaultAmbient();

        params.colorspace      = HdxColorCorrectionTokens->disabled;
        params.backgroundColor = TestHelpers::ColorDarkGrey;
        params.selectionColor  = TestHelpers::ColorYellow;

        params.enablePresentation = context->presentationEnabled();

        sceneFramePass->Render();

        // Force GPU sync. Wait for all GPU commands to complete before proceeding.
        // This ensures render operations are fully finished before the next frame
        // or validation step, preventing race conditions and ensuring consistent results.
        context->_backend->waitForGPUIdle();

        return --frameCount > 0;
    };

    // Runs the render loop (i.e., that's backend specific).

    context->run(render, sceneFramePass.get());

    // Saves the rendered image and compares results.

    const std::string computedImageName = TestHelpers::appendParamToImageFile(imageFile);
    const std::string& baseline         = baselineFile.empty() ? imageFile : baselineFile;
    ASSERT_TRUE(context->validateImages(computedImageName, baseline));
}

namespace {
void testDynamicCameraAndLights_impl(
    std::string const& imageFile, std::string const& baselineFile)
{
    // Use a fixed resolution (the image width/height do not change).
    std::function<GfVec2i(const TestHelpers::TestContext&, int)> getRenderSize =
        [](const TestHelpers::TestContext& testContext, int)
    { return GfVec2i(testContext.width(), testContext.height()); };

    // Change the view matrix while rendering, to make sure it is properly updated.
    std::function<GfMatrix4d(TestHelpers::TestStage&, int)> getViewMatrix =
        [](TestHelpers::TestStage& testStage, int framesToRender)
    {
        // Use the test stage camera for the first frames.
        if (framesToRender > 5)
        {
            return testStage.viewMatrix();
        }

        // Use a different camera position and rotation for the last frames.
        GfMatrix4d viewMatrix = testStage.viewMatrix();
        GfVec3d rotationAxis(0.15, 1.0, 0.0);
        viewMatrix.SetRotateOnly(GfRotation(rotationAxis.GetNormalized(), 200.0));
        return viewMatrix;
    };

    // Change the lights while rendering, to make sure it is properly updated.
    std::function<GlfSimpleLightVector(TestHelpers::TestStage&, int)> getLights =
        [](TestHelpers::TestStage& testStage, int framesToRender)
    {
        // Use default lights for the first frames.
        if (framesToRender > 5)
        {
            return testStage.defaultLights();
        }

        // Modify the default lighting for the last frames.
        GlfSimpleLightVector lights = testStage.defaultLights();
        lights[0].SetDiffuse({ 0.3f, 0.3f, 2.0f, 1.0f });
        lights[0].SetSpecular({ 1.0f, 0.0f, 0.0f, 1.0f });
        lights[0].SetPosition({ -25.0f, -0.7f, -40.0f, 1.0f });
        return lights;
    };

    // Test the Task Controller with dynamic lighting and camera view.
    TestDynamicFramePassParams(getRenderSize, getViewMatrix, getLights, imageFile, baselineFile);
}
} // namespace

#if defined(__ANDROID__) || TARGET_OS_IPHONE == 1
HVT_TEST(TestViewportToolbox, DISABLED_testDynamicCameraAndLights)
#else
HVT_TEST(TestViewportToolbox, testDynamicCameraAndLights)
#endif
{
    testDynamicCameraAndLights_impl(TestHelpers::gTestNames.fixtureName, "");
}

// Scene-delegate (SD) backend coverage, reusing the scene-index (SI) baseline image.
#if PXR_VERSION >= 2505
#if defined(__ANDROID__) || TARGET_OS_IPHONE == 1
HVT_TEST(TestViewportToolbox, DISABLED_testDynamicCameraAndLights_SD)
#else
HVT_TEST(TestViewportToolbox, testDynamicCameraAndLights_SD)
#endif
{
    TestHelpers::ScopedSceneDelegateMode sd(true);
    testDynamicCameraAndLights_impl(
        TestHelpers::gTestNames.fixtureName, "testDynamicCameraAndLights");
}
#endif

#if defined(__ANDROID__) || TARGET_OS_IPHONE == 1
HVT_TEST(TestViewportToolbox, DISABLED_testDynamicResolution)
#else
HVT_TEST(TestViewportToolbox, testDynamicResolution)
#endif
{
    // Render at half resolution for the first few frames, then change the render size to the full
    // context width & height, for the last frames. This will test the task renders buffer update,
    // to make sure it is not only valid when initialized the first time, but also when the buffers
    // are dirty and need to be recreated, reassigned and properly referenced across all Tasks.
    std::function<GfVec2i(const TestHelpers::TestContext&, int)> getRenderSize =
        [](const TestHelpers::TestContext& testContext, int framesToRender)
    {
        if (framesToRender > 5)
        {
            return GfVec2i(testContext.width() / 2, testContext.height() / 2);
        }
        return GfVec2i(testContext.width(), testContext.height());
    };

    // Use a fixed camera view matrix (the camera does not move).
    std::function<GfMatrix4d(TestHelpers::TestStage&, int)> getViewMatrix =
        [](TestHelpers::TestStage& testStage, int) { return testStage.viewMatrix(); };

    // Use a fixed set of lights (the default lights do not change).
    std::function<GlfSimpleLightVector(TestHelpers::TestStage&, int)> getLights =
        [](TestHelpers::TestStage& testStage, int) { return testStage.defaultLights(); };

    // Test the Task Controller with a dynamic render resolution.
    TestDynamicFramePassParams(
        getRenderSize, getViewMatrix, getLights, TestHelpers::gTestNames.fixtureName);
}

#if defined(__ANDROID__)
HVT_TEST(TestViewportToolbox, DISABLED_TestFramePassSelectionSettingsProvider)
#else
HVT_TEST(TestViewportToolbox, TestFramePassSelectionSettingsProvider)
#endif
{
    // The goal of this unit test is to validate that the FramePass correctly provides
    // access to SelectionSettingsProvider and that the provider functions as expected.

    // Note: Added some useless scopes to impose a deletion order of the objects
    // i.e., not the 'reverse order' default one.

    auto testContext = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(testContext->_backend);
    ASSERT_TRUE(stage.open(testContext->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndexProxy;
    hvt::FramePassPtr framePass;

    {
        // Create the render index.
        hvt::RendererDescriptor rendererDesc;
        rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
        rendererDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

        // Create a FramePass which internally creates a SelectionHelper. (SelectionSettingsProvider)
        static const SdfPath framePassId("/TestFramePassSelection");
        hvt::FramePassDescriptor desc { renderIndexProxy->RenderIndex(), framePassId, {}, {} };
        framePass = hvt::ViewportEngine::CreateFramePass(desc);
    }

    // Get the SelectionSettingsProvider from the FramePass.
    hvt::SelectionSettingsProviderWeakPtr selectionSettingsProvider =
        framePass->GetSelectionSettingsAccessor();

    // Verify we got a valid provider.
    ASSERT_FALSE(selectionSettingsProvider.expired());
    auto provider = selectionSettingsProvider.lock();
    ASSERT_TRUE(provider != nullptr);

    // Test 1: Verify initial default settings.
    const hvt::SelectionSettings& initialSettings = provider->GetSettings();
    EXPECT_TRUE(initialSettings.enableSelection);
    EXPECT_TRUE(initialSettings.enableOutline);
    EXPECT_EQ(initialSettings.outlineRadius, 5);                         // Default value
    EXPECT_EQ(initialSettings.selectionColor, TestHelpers::ColorYellow); // Default yellow
    EXPECT_EQ(initialSettings.locateColor, TestHelpers::ColorBlue);      // Default blue

    // Test 2: Verify initial buffer paths. (should be empty initially)
    const hvt::SelectionBufferPaths& initialBuffers = provider->GetBufferPaths();
    EXPECT_TRUE(initialBuffers.primIdBufferPath.IsEmpty());
    EXPECT_TRUE(initialBuffers.instanceIdBufferPath.IsEmpty());
    EXPECT_TRUE(initialBuffers.elementIdBufferPath.IsEmpty());
    EXPECT_TRUE(initialBuffers.depthBufferPath.IsEmpty());

    // Test 3: Verify GetSelection functionality. (should return empty initially)
    auto selectPaths = framePass->GetSelection(HdSelection::HighlightModeSelect);
    auto locatePaths = framePass->GetSelection(HdSelection::HighlightModeLocate);
    EXPECT_TRUE(selectPaths.empty());
    EXPECT_TRUE(locatePaths.empty());

    // Test 4: Test setting selection data and verifying GetSelection returns correct results.

    // Create test selection with different highlight modes.
    auto testSelection = std::make_shared<HdSelection>();
    testSelection->AddRprim(HdSelection::HighlightModeSelect, SdfPath("/TestPrim1"));
    testSelection->AddRprim(HdSelection::HighlightModeSelect, SdfPath("/TestPrim2"));
    testSelection->AddRprim(HdSelection::HighlightModeLocate, SdfPath("/TestPrim3"));

    framePass->SetSelection(testSelection);

    // Verify GetSelection returns the correct paths for each highlight mode.
    auto selectedPaths = framePass->GetSelection(HdSelection::HighlightModeSelect);
    auto locatedPaths  = framePass->GetSelection(HdSelection::HighlightModeLocate);

    EXPECT_EQ(selectedPaths.size(), 2);
    EXPECT_EQ(locatedPaths.size(), 1);

    // Check specific paths.
    std::set<std::string> selectedStrings;
    for (const auto& path : selectedPaths)
    {
        selectedStrings.insert(path.GetAsString());
    }
    EXPECT_TRUE(selectedStrings.count("/TestPrim1"));
    EXPECT_TRUE(selectedStrings.count("/TestPrim2"));

    EXPECT_EQ(locatedPaths[0].GetAsString(), "/TestPrim3");

    // Test 5: Test dynamic updates through FramePass parameters.
    // (This is the typical way settings are updated in practice)
    {
        auto& framePassParams = framePass->params();

        framePassParams.enableSelection       = false;
        framePassParams.enableOutline         = false;
        framePassParams.selectionColor        = TestHelpers::ColorRed;
        framePassParams.locateColor           = TestHelpers::ColorGreen;

        // Simulate what happens during a render. - FramePass updates provider settings
        GfVec2i renderSize(testContext->width(), testContext->height());

        framePassParams.renderBufferSize = renderSize;
        framePassParams.viewInfo.framing =
            hvt::ViewParams::GetDefaultFraming(renderSize[0], renderSize[1]);

        framePassParams.viewInfo.viewMatrix       = stage.viewMatrix();
        framePassParams.viewInfo.projectionMatrix = stage.projectionMatrix();
        framePassParams.viewInfo.lights           = stage.defaultLights();
        framePassParams.viewInfo.material         = stage.defaultMaterial();
        framePassParams.viewInfo.ambient          = stage.defaultAmbient();

        framePassParams.colorspace         = HdxColorCorrectionTokens->disabled;
        framePassParams.backgroundColor    = TestHelpers::ColorDarkGrey;
        framePassParams.enablePresentation = false;

        framePass->Render();
    }

    // Verify the provider's settings were updated.
    const hvt::SelectionSettings& updatedSettings = provider->GetSettings();
    EXPECT_FALSE(updatedSettings.enableSelection);
    EXPECT_FALSE(updatedSettings.enableOutline);
    EXPECT_EQ(updatedSettings.selectionColor, TestHelpers::ColorRed);
    EXPECT_EQ(updatedSettings.locateColor, TestHelpers::ColorGreen);

    // Test 6: Test clearing selection.
    framePass->SetSelection(nullptr);

    // Verify GetSelection returns empty results.
    auto clearedSelectPaths = framePass->GetSelection(HdSelection::HighlightModeSelect);
    auto clearedLocatePaths = framePass->GetSelection(HdSelection::HighlightModeLocate);
    EXPECT_TRUE(clearedSelectPaths.empty());
    EXPECT_TRUE(clearedLocatePaths.empty());

    // Clean up. - FramePass destructor will handle cleanup
}

// The test is independent from the backend.
TEST(TestViewportToolbox, TestFramePassAOVs)
{
    // The goal of this unit test is to validate that the FramePass correctly provides
    // access to AOVs and that the AOVs are properly set.

    auto testContext = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(testContext->_backend);
    ASSERT_TRUE(stage.open(testContext->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndexProxy;
    hvt::FramePassPtr framePass;

    {
        // Create the render index.
        hvt::RendererDescriptor rendererDesc;
        rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
        rendererDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

        // Create a FramePass which internally creates a SelectionHelper.
        // (SelectionSettingsProvider)
        static const SdfPath framePassId("/sceneFramePass");
        hvt::FramePassDescriptor desc { renderIndexProxy->RenderIndex(), framePassId, {}, {} };
        framePass = hvt::ViewportEngine::CreateFramePass(desc);
    }

    auto& params = framePass->params();

    // Partial initialization of the FramePass parameters.
    const GfVec2i renderSize(testContext->width(), testContext->height());
    params.renderBufferSize          = renderSize;
    params.viewInfo.framing          = hvt::ViewParams::GetDefaultFraming(renderSize[0], renderSize[1]);
    params.viewInfo.viewMatrix       = stage.viewMatrix();
    params.viewInfo.projectionMatrix = stage.projectionMatrix();

    // The caller knows what AOVs to render.
    params               = framePass->params();
    params.renderOutputs = { HdAovTokens->color, HdAovTokens->depth };
    framePass->Render();

    // Verify the AOVs are properly set.
    auto aovs = framePass->GetRenderBufferManager()->GetRenderOutputs();
    ASSERT_EQ(aovs.size(), 2);
    ASSERT_EQ(aovs[0], HdAovTokens->color);
    ASSERT_EQ(aovs[1], HdAovTokens->depth);

    // The caller doesn't know what AOVs to render, so it's expected that the default AOVs are
    // rendered.
    params               = framePass->params();
    params.renderOutputs = {};
    framePass->Render();

    // Verify the AOVs are properly set.
    aovs = framePass->GetRenderBufferManager()->GetRenderOutputs();
    ASSERT_EQ(aovs.size(), 2);
    ASSERT_EQ(aovs[0], HdAovTokens->color);
    ASSERT_EQ(aovs[1], HdAovTokens->depth);

    // The caller doesn't know what AOVs to render so it's expected that the default AOVs are
    // rendered. However, the visualizeAOV is set to depth, so only the depth AOV is rendered.
    params               = framePass->params();
    params.renderOutputs = { HdAovTokens->color, HdAovTokens->depth };
    params.visualizeAOV  = HdAovTokens->depth;
    framePass->Render();

    // Verify the AOVs are properly set.
    aovs = framePass->GetRenderBufferManager()->GetRenderOutputs();
    ASSERT_EQ(aovs.size(), 2);
    ASSERT_EQ(aovs[0], HdAovTokens->color);
    ASSERT_EQ(aovs[1], HdAovTokens->depth);
}

TEST(TestViewportToolbox, testLightReconciliation)
{
    auto testContext = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(testContext->_backend);
    ASSERT_TRUE(stage.open(testContext->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndexProxy;
    hvt::FramePassPtr framePass;
    pxr::HdRenderIndex* renderIndex;

    {
        // Create the render index.
        hvt::RendererDescriptor rendererDesc;
        rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
        rendererDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

        // Create a FramePass with only the minimal set of tasks.
        renderIndex = renderIndexProxy->RenderIndex();
        static const SdfPath framePassId("/sceneFramePass");
        hvt::FramePassDescriptor desc { renderIndex, framePassId, {}, {} };
        framePass = std::make_unique<hvt::FramePass>(desc.uid.GetText());
        framePass->Initialize(desc);
        framePass->CreatePresetTasks(hvt::FramePass::PresetTaskLists::Minimal);
    }

    const TfToken lightType = renderIndex->IsSprimTypeSupported(HdPrimTypeTokens->simpleLight)
        ? HdPrimTypeTokens->simpleLight
        : HdPrimTypeTokens->distantLight;

    // Derive a second light from the stage's default light fixture rather than hand-rolling both.
    pxr::GlfSimpleLightVector lights = stage.defaultLights();
    pxr::GlfSimpleLight secondLight  = lights[0];
    secondLight.SetPosition(pxr::GfVec4f(0.5f, 0.5f, 0.5f, 1.0f));
    lights.push_back(secondLight);

    auto& params = framePass->params();

    // Partial initialization of the FramePass parameters and add lights.
    params.renderBufferSize          = GfVec2i(64, 64);
    params.viewInfo.framing          = hvt::ViewParams::GetDefaultFraming(64, 64);
    params.viewInfo.viewMatrix       = stage.viewMatrix();
    params.viewInfo.projectionMatrix = stage.projectionMatrix();
    params.viewInfo.lights           = lights;

    framePass->Render();

    SdfPathVector lightPaths = renderIndex->GetSprimSubtree(lightType, framePass->GetPath());

    ASSERT_EQ(lightPaths.size(), 2u);
    const SdfPath firstLightPath = lightPaths[0];

    // Remove a light.
    lights.pop_back();
    params.viewInfo.lights = lights;

    framePass->Render();

    lightPaths = renderIndex->GetSprimSubtree(lightType, framePass->GetPath());

    ASSERT_EQ(lightPaths.size(), 1u);
    ASSERT_EQ(lightPaths[0], firstLightPath);

    // Update the current light in place.
    const auto updatedAmbient = pxr::GfVec4f(2);
    lights[0].SetAmbient(updatedAmbient);
    params.viewInfo.lights = lights;

    framePass->Render();

    lightPaths = renderIndex->GetSprimSubtree(lightType, framePass->GetPath());

    ASSERT_EQ(lightPaths.size(), 1u);
    ASSERT_EQ(lightPaths[0], firstLightPath);

    auto* lightSprim = dynamic_cast<HdStLight*>(renderIndex->GetSprim(lightType, lightPaths[0]));
    ASSERT_NE(lightSprim, nullptr);
    const GlfSimpleLight updated = lightSprim->Get(HdLightTokens->params).Get<GlfSimpleLight>();
    ASSERT_EQ(updated.GetAmbient(), updatedAmbient);
}

HVT_TEST(TestViewportToolbox, depthOnlyPreset)
{
    TiledTestSupport::SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    EXPECT_EQ(f.PrepassFramePass()->GetPresetTaskLists(), hvt::FramePass::PresetTaskLists::DepthOnly);
    EXPECT_EQ(f.sceneFramePass->GetPresetTaskLists(), hvt::FramePass::PresetTaskLists::Default);

    // Only render tasks, the AOV input task and the present task: no lighting, shadow,
    // selection, color correction or effect task.
    hvt::TaskManagerPtr const& prepassTaskManager = f.PrepassFramePass()->GetTaskManager();
    SdfPathVector taskPaths;
    prepassTaskManager->GetTaskPaths(
        hvt::TaskFlagsBits::kAllTaskBits, /*ignoreDisabled=*/false, taskPaths);
    ASSERT_FALSE(taskPaths.empty());

    size_t renderTaskCount = 0;
    for (SdfPath const& taskPath : taskPaths)
    {
        HdTaskSharedPtr const task = prepassTaskManager->GetTask(taskPath);
        const bool isRenderTask    = dynamic_cast<HdxRenderTask const*>(task.get()) != nullptr;
        renderTaskCount += isRenderTask ? 1 : 0;
        EXPECT_TRUE(isRenderTask || dynamic_cast<hvt::AovInputTask const*>(task.get()) ||
            dynamic_cast<HdxPresentTask const*>(task.get()))
            << "Unexpected task " << taskPath << " in the depth-only pass.";
    }
    EXPECT_GT(renderTaskCount, 0u);

    // Both passes are given the default lights of the test stage, and render the same view.
    const GfMatrix4d viewMatrix = f.ViewMatrix();
    const CameraUtilFraming framing(
        GfRange2f(GfVec2f(0.f, 0.f), GfVec2f(TiledTestSupport::kTileSize)),
        GfRect2i(GfVec2i(0, 0), TiledTestSupport::kTileSize, TiledTestSupport::kTileSize));
    f.PrepassFramePass()->params().renderOutputs = { HdAovTokens->depth };
    auto renderPass = [&](hvt::FramePassPtr const& pass)
    {
        TiledTestSupport::SetRenderParams(pass, *f.testContext, f.stage, viewMatrix,
            GfVec2i(TiledTestSupport::kTileSize), framing);
        pass->Render();
    };
    f.testContext->run(
        [&]()
        {
            renderPass(f.sceneFramePass);
            renderPass(f.PrepassFramePass());
            return false; // Both passes are rendered, no more frame is needed.
        },
        f.PrepassFramePass().get());

    // The depth-only pass publishes its depth texture without a color AOV.
    EXPECT_TRUE(f.PrepassFramePass()->GetRenderTexture(HdAovTokens->depth));
    EXPECT_EQ(f.PrepassFramePass()->GetRenderBuffer(HdAovTokens->color), nullptr);

    // The lights of a pass are authored under its identifier in the shared render index, where
    // the lighting task of every pass would sync them.
    HdRenderIndex* renderIndex = f.renderIndex->RenderIndex();
    auto countLights           = [renderIndex](SdfPath const& root)
    {
        size_t count = 0;
        for (TfToken const& type :
            { HdPrimTypeTokens->simpleLight, HdPrimTypeTokens->distantLight })
        {
            if (renderIndex->IsSprimTypeSupported(type))
            {
                count += renderIndex->GetSprimSubtree(type, root).size();
            }
        }
        return count;
    };
    EXPECT_GT(countLights(SdfPath("/sceneFramePass")), 0u); // The count does see lights.
    EXPECT_EQ(countLights(SdfPath("/depthPrepassFramePass")), 0u);
}
