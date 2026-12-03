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
#pragma once

#include <hvt/api.h>

#include <hvt/engine/basicLayerParams.h>
#include <hvt/engine/lightingSettingsProvider.h>
#include <hvt/engine/renderBufferManager.h>
#include <hvt/engine/renderBufferSettingsProvider.h>
#include <hvt/engine/selectionDelegate.h>
#include <hvt/engine/selectionSettingsProvider.h>
#include <hvt/engine/taskManager.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/tasks/pickViewParams.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4003)
#endif
// clang-format on

#include <pxr/base/gf/plane.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/renderSetupTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/shadowTask.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on

namespace HVT_NS
{

class FramePassCamera;
using FramePassCameraPtr     = std::unique_ptr<FramePassCamera>;
using RenderBufferManagerPtr = std::shared_ptr<class RenderBufferManager>;
using LightingManagerPtr     = std::shared_ptr<class LightingManager>;
using SelectionHelperPtr     = std::shared_ptr<class SelectionHelper>;

/// Default frame pass identifier.
static const std::string defaultFramePassIdentifier { "/framePass" };

/// Input parameters for a render pipeline update.
struct HVT_API ModelParams
{
    /// Default constructor.
    ModelParams() = default;

    /// Default destructor.
    ~ModelParams() = default;

    /// Stores the world extent of the model.
    PXR_NS::GfRange3d worldExtent;

    /// Stores the up axis of the model.
    bool isZAxisUp { false };
};

/// Input parameters for a render pipeline update.
struct HVT_API ViewParams
{
    /// Default constructor.
    ViewParams() = default;

    /// Default destructor.
    ~ViewParams() = default;

    /// \name Setup around the view.
    /// @{

    PXR_NS::GfVec3d cameraPosition;

    /// Defines the framing.
    PXR_NS::CameraUtilFraming framing;

    /// Helper to get a default framing.
    static PXR_NS::CameraUtilFraming GetDefaultFraming(int width, int height)
    {
        /// \note This is to display all the render buffer content into the screen.
        return GetDefaultFraming(0, 0, width, height);
    }

    /// Helper to get a default framing.
    static PXR_NS::CameraUtilFraming GetDefaultFraming(int posX, int posY, int width, int height)
    {
        /// \note This is to display all the render buffer content into the screen potentially
        /// moving its origin and resizing it.
        return PXR_NS::CameraUtilFraming(
            PXR_NS::GfRect2i(PXR_NS::GfVec2i(posX, posY), width, height));
    }

    bool isOrtho { false };
    double cameraDistance { 0.0 };
    PXR_NS::GfVec3d focalPoint { 0.0, 0.0, 0.0 };
    double fov { 0.0 };
    bool initialized { false };

    PXR_NS::GfMatrix4d viewMatrix;
    PXR_NS::GfMatrix4d projectionMatrix;

    bool is3DCamera { true };

    /// Linear exposure scale applied to scene radiance (multiplied into the
    /// material output).  1.0 disables exposure (no visual change).  This
    /// flows through the camera prim's HdCameraSchema::linearExposureScale
    float linearExposureScale { 1.0f };

    /// @}

    /// \name Setup around the light(s).
    /// @{

    PXR_NS::GlfSimpleLightVector lights;
    PXR_NS::GlfSimpleMaterial material;
    PXR_NS::GfVec4f ambient { PXR_NS::GfVec4f(0.0f, 0.0f, 0.0f, 0.0f) };

    /// @}

    /// \name Setup around section planes for clipping.
    /// @{

    /// Section planes for clipping using GfPlane objects
    std::vector<PXR_NS::GfPlane> sectionPlanes;

    /// @}
};

/// Input parameters for a FramePass. This structure extends the BasicLayerParams with additional
/// parameters specific to the FramePass.
struct HVT_API FramePassParams : public BasicLayerParams
{
    /// Defines the inputs, outputs and the aov to visualize.
    /// @{

    /// The AOV buffer to visualize e.g., color, depth, etc.
    PXR_NS::TfToken visualizeAOV;

    /// The list of AOV buffers to render e.g., color, depth, etc.
    /// \note This is used to override the default render outputs.
    PXR_NS::TfTokenVector renderOutputs;

    /// View, model and world settings.
    /// @{
    ViewParams viewInfo;
    ModelParams modelInfo;
    /// @}

    /// Enable the color correction task if present.
    bool enableColorCorrection { true };

    /// Clear the background of the color buffer.
    bool clearBackgroundColor { true };
    /// The color to use when clearing the color buffer.
    PXR_NS::GfVec4f backgroundColor { 0.025f, 0.025f, 0.025f, 1.0f };

    /// Clear the background of the depth buffer.
    bool clearBackgroundDepth { false };
    /// The color to use when clearing the depth buffer.
    float backgroundDepth { 1.0f };

    /// MSAA settings.
    /// @{
    bool enableMultisampling { true };
    size_t msaaSampleCount { 4 };
    /// @}
};

/// A FramePass is used to render or select from a collection of Prims using a set of HdTasks and
/// settable input parameters.
///
/// The pass uses a \c TaskBackend chosen at construction time: Scene Index (SI, default on USD >=
/// 25.05) or Scene Delegate (SD). The backend is fixed for the lifetime of the pass after
/// \c Initialize(). See \c UseLegacySceneDelegate() / \c SetUseLegacySceneDelegate() in
/// \c taskBackend.h and [docs/framepass.md](../../../docs/framepass.md) for selection rules and the
/// \c HVT_USE_LEGACY_SCENE_DELEGATE environment variable. Use \c GetRetainedSceneIndex() only on
/// SI backends (\c framePassUtils.h).
class HVT_API FramePass
{
public:
    using Ptr = std::shared_ptr<FramePass>;

    /// Constructor
    /// \param name An identifier.
    /// \note An easy identifier can be a short description of the frame pass purpose.
    /// \note By default, a unique identifier is built.
    explicit FramePass(std::string const& name);

    /// Constructor
    /// \param name An identifier.
    /// \param uid The unique identifier of this frame pass instance.
    /// \note An easy identifier can be a short description of the frame pass purpose.
    FramePass(std::string const& name, PXR_NS::SdfPath const& uid);

    /// Destructor
    virtual ~FramePass();

    /// Returns the name.
    inline const std::string& GetName() const { return _name; }

    /// Returns the unique identifier.
    inline const PXR_NS::SdfPath& GetPath() const { return _uid; }

    /// Initializes the instance.
    /// \param frameDesc The parameters used to initialize this frame pass.
    void Initialize(FramePassDescriptor const& frameDesc);

    /// Uninitializes the instance.
    virtual void Uninitialize();

    /// Returns true if the frame pass was successfully initialized.
    bool IsInitialized() const;

    enum class PresetTaskLists
    {
        Default, ///< Mimic the list of tasks created to PXR_NS::TaskController
        Minimal,
        /// The tasks required to render the depth AOV only (see CreateDepthTasks). The pass
        /// authors no light in the render index.
        DepthOnly
    };

    /// Creates the default list of tasks.
    /// \return The list of created task & render task paths.
    std::tuple<PXR_NS::SdfPathVector, PXR_NS::SdfPathVector> CreatePresetTasks(
        PresetTaskLists listType);

    /// Returns the preset task list last created by CreatePresetTasks (Default when none was).
    PresetTaskLists GetPresetTaskLists() const { return _presetTaskLists; }

    /// Updates the underlying scene.
    /// \param frame The time code of the frame to display.
    virtual void UpdateScene(PXR_NS::UsdTimeCode frame = PXR_NS::UsdTimeCode::EarliestTime());
    
    /// Return the default list of available AOVs.
    PXR_NS::TfTokenVector GetDefaultAOVs() const;

    /// \brief Prepare and return the default list of render tasks.
    ///
    /// Before returning the list of render tasks to execute, the method first calls the underlying
    /// TaskController to go through all the registered tasks to create them in the render index and
    /// second, it finalizes their initialization by enabling or not a specific render task, by
    /// settings the render buffers when shared, adding (or not) the color correction step, etc.
    ///
    /// \param inputs The collection of aov render buffers to use.
    /// \note The list of AOV render buffers provides a way to reuse the same render buffers between
    /// frame pass instances. It then avoids intermediate (and useless) display to screen steps
    /// (i.e., PXR_NS::HdxPresentTask for example).
    /// \return The list of render tasks provided for a default frame pass.
    PXR_NS::HdTaskSharedPtrVector GetRenderTasks(RenderBufferBindings const& inputAOVs = {});

    /// Gets the render buffer associated to a specific AOV.
    /// \param aovToken The AOV token.
    /// \returns A pointer to the associated render buffer or null if not found.
    PXR_NS::HdRenderBuffer* GetRenderBuffer(PXR_NS::TfToken const& aovToken) const;

    /// Gets the texture handle associated to a specific AOV.
    /// \param aovToken The AOV token.
    /// \return An handle to the associated render texture or null if not found.
    PXR_NS::HgiTextureHandle GetRenderTexture(PXR_NS::TfToken const& aovToken) const;

    /// Return the render index used by this frame pass.
    PXR_NS::HdRenderIndex* GetRenderIndex() const;

    /// Render the scene defined by the renderIndex using the frame and render parameters set on the
    /// FramePass and the default render tasks.
    /// \return An estimate of the percent complete if not converged or 100% if fully
    /// converged.
    virtual unsigned int Render();

    /// Render the scene defined by the renderIndex using the frame and render parameters set on the
    /// FramePass and a collection of render tasks.
    /// \param renderTasks The list of render tasks to render with
    /// \returns An estimate of the percent complete if not converged or 100% if fully converged.
    unsigned int Render(PXR_NS::HdTaskSharedPtrVector const& renderTasks);

    /// \name Selection Helpers.
    /// @{

    /// Gets the default pick parameters.
    /// \note The projection matrix is used as a pick matrix to define the pick region.
    /// \return The default values of the pick parameters.
    PXR_NS::HdxPickTaskContextParams GetDefaultPickParams() const;

    /// Picks some objects by performing a rectangular search based on the current view and
    /// projection matrices.
    /// \param pickParams The pick parameters to used.
    /// \note To ease the use of the method GetDefaultPickParams() provides all the default
    /// parameter values.
    /// \note That's usually for selection or rollover highlighting using SetSelection().
    /// \note Pick tasks that render through a camera (FlashPickTask) use the camera and framing
    /// of the last render. When several views share this frame pass, use the overload taking a
    /// PickViewParams.
    /// \note The hits are appended to pickParams.outHits, which is never cleared: clear it
    /// before the pick to read only this pick's hits. A pick that cannot run adds nothing.
    void Pick(PXR_NS::HdxPickTaskContextParams const& pickParams);

    /// Picks some objects in a given view.
    /// \param pickParams The pick parameters to use. Their view and projection matrices must
    /// describe the pick region of \p view.
    /// \param view The camera and framing the picked view is drawn with, and the pick region.
    /// \note Pick tasks that render through a camera (FlashPickTask) render the pick region
    /// through the camera and framing of \p view, so the pick matches what is drawn in that view
    /// even when another view was rendered last. Pick tasks that render through the pick matrices
    /// (PXR_NS::HdxPickTask) do not use \p view.
    /// \note The hits are appended to pickParams.outHits, which is never cleared: clear it
    /// before the pick to read only this pick's hits. A pick that cannot run adds nothing.
    void Pick(PXR_NS::HdxPickTaskContextParams const& pickParams, PickViewParams const& view);

    /// Picks some specific objects.
    /// \param pickTarget The pick target defines the type of objects to search e.g., prims, edges,
    /// etc.
    /// \param resolveMode The resolve mode. Default is resolveNearestToCenter.
    /// \param filter An Optional filter function can be supplied to modify the selection.
    /// For instance to select a whole group when a child of the group is selected.
    /// \return The list of picked objects.
    /// \note That's usually for selection or rollover highlighting using SetSelection().
    /// \note Refer to PXR_NS::HdxPickTokens to have the list of pickTarget values.
    [[nodiscard]] PXR_NS::HdSelectionSharedPtr Pick(PXR_NS::TfToken const& pickTarget,
        PXR_NS::TfToken const& resolveMode = PXR_NS::HdxPickTokens->resolveNearestToCenter,
        ViewportEngine::SelectionFilterFn const& filter = ViewportEngine::noSelectionFilterFn);

    /// Selects a collection of objects.
    /// \param selection The selection to highlight in this frame pass.
    void SetSelection(PXR_NS::HdSelectionSharedPtr const& selection);

    /// Gets the selection stored for the provided highlight mode.
    /// \param highlightMode The highlight mode to get the selection for.
    /// \note This can be used to logically pass the selection to other HdTasks who may want to
    /// treat a set of objects differently, but may not explicitly want to assume the set is the
    /// selection. (as acquired from the the render context)
    PXR_NS::SdfPathVector GetSelection(PXR_NS::HdSelection::HighlightMode highlightMode) const;

    /// @}

    /// \brief Some progressive renderers use multiple frames to converge on a final output.
    /// This reports whether the rendering is complete or needs additional draw calls to complete.
    /// \return true if fully converged otherwise false.
    inline bool IsConverged() const { return _taskManager ? _taskManager->IsConverged() : true; }

    /// Accessor for the input parameters for this frame pass.
    /// \return A collection of parameters that can be set for this frame pass.
    inline FramePassParams& params() { return _passParams; }

    /// Accessor for the input parameters for this frame pass.
    /// \return A collection of parameters that can be set for this frame pass.
    inline FramePassParams const& params() const { return _passParams; }

    /// Accessor for the task creation options.
    /// \note This is used to control the task creation options for this frame pass so it
    /// can be a read-only accessor.
    /// \return The task creation options.
    inline TaskCreationOptions const& taskCreationOptions() const { return _taskCreationOptions; }

    /// Gets the display window position & dimension.
    inline const PXR_NS::GfRange2f GetDisplayWindow() const
    {
        return params().viewInfo.framing.displayWindow;
    }

    /// Gets the data window dimension.
    inline const PXR_NS::GfRect2i GetDataWindow() const
    {
        return params().viewInfo.framing.dataWindow;
    }

    /// \name Shadows
    /// @{
    /// Turns the shadow task on or off.
    void SetEnableShadows(bool enable);
    /// Get the 'shadow' parameters.
    [[nodiscard]] PXR_NS::HdxShadowTaskParams GetShadowParams() const;
    /// Set the 'shadow' parameters.
    void SetShadowParams(PXR_NS::HdxShadowTaskParams const& params);
    /// @}

    /// Sets some arbitrary context data to a specific task.
    /// \param id The task token.
    /// \param data The data to provide.
    void SetTaskContextData(PXR_NS::TfToken const& id, PXR_NS::VtValue const& data);

    /// Gets a value from the task context data, as set by SetTaskContextData() or written there
    /// by a task of this frame pass.
    /// \param id The task token.
    /// \param data Receives the value when it is found; left untouched otherwise.
    /// \return True if the token was found, false otherwise.
    bool GetTaskContextData(PXR_NS::TfToken const& id, PXR_NS::VtValue* data) const;

    /// The frame pass needs a depth buffer.
    bool needDepth { true };

    /// Outputs a summary of the FramePass state by enumerating all prims stored
    /// in the retained scene index under this frame pass's UID.
    friend HVT_API std::ostream& operator<<(std::ostream& out, FramePass const& framePass);

    /// Returns the task manager.
    inline TaskManagerPtr& GetTaskManager() { return _taskManager; }

    /// Returns the default render buffer manager.
    inline RenderBufferManagerPtr& GetRenderBufferManager() { return _bufferManager; }

    /// Returns the default lighting accessor.
    LightingSettingsProviderWeakPtr GetLightingAccessor() const;

    /// Returns the default render buffer settings accessor.
    RenderBufferSettingsProviderWeakPtr GetRenderBufferAccessor() const;

    /// Returns the default selection accessor.
    SelectionSettingsProviderWeakPtr GetSelectionSettingsAccessor() const;

    /// Sets the SelectionDelegate for selection propagation.
    /// \param selectionDelegate The selection delegate to use for selection updates.
    void SetSelectionDelegate(SelectionDelegateSharedPtr const& selectionDelegate);

    /// Returns true if the frame pass should be rendered.
    bool IsEnabled() const { return _enabled; }

    /// Enables or disables the frame pass rendering.
    void SetEnabled(bool enabled) { _enabled = enabled; }

    /// Returns the collection of render buffer bindings to use for the next render pass.
    /// \param aovs The list of aovs to reuse and continue to fill from the previous pass.
    /// \param copyContents Controls whether the results from the end of the tasks (non-MSAA) are
    /// copied to the next pass.  Set to false for simple task lists to avoid copying when
    /// unnecessary.
    hvt::RenderBufferBindings GetRenderBufferBindingsForNextPass(
        std::vector<PXR_NS::TfToken> const& aovs, bool copyContents = true);

protected:
    /// \brief Build a frame pass unique identifier.
    ///
    /// The frame pass identifier appends to the default frame pass identifier the short
    /// identifier plus the customPart if any. It makes a custom frame pass identifier different
    /// from other frame pass identifiers but it remains human readable.
    ///
    /// \note When sharing the same render index instance (in the share model case), all the render
    /// tasks from the task controllers are stored in the shared render index. It's then mandatory
    /// to have a unique render path for each render tasks to avoid conflicts between task
    /// controllers (e.g., a render task from the task controller A rendered when rendering render
    /// tasks from the task controller B). On the other hand, having human readable paths is
    /// critical when debugging the share model case.
    ///
    /// \param name The frame pass name.
    /// \param customPart An optional part to make the unique identifier unique.
    /// \return A path being the unique identifier.
    static PXR_NS::SdfPath _BuildUID(std::string const& name, std::string const& customPart);

private:
    /// Runs the picking tasks with the task context as it is.
    void _Pick(PXR_NS::HdxPickTaskContextParams const& pickParams);

    bool _enabled { true };

    /// \brief Short identifier.
    /// \note It should never be changed.
    const std::string _name;

    /// The unique identifier of the instance.
    PXR_NS::SdfPath _uid { defaultFramePassIdentifier };

    FramePassParams _passParams;

    /// Task creation options (OIT vs WBOIT, etc.), set during Initialize.
    TaskCreationOptions _taskCreationOptions;

    /// The preset task list last created by CreatePresetTasks.
    PresetTaskLists _presetTaskLists { PresetTaskLists::Default };

    /// The task manager i.e., manages the list of tasks to render.
    TaskManagerPtr _taskManager;

    /// The render buffer (memory buffers and textures) manager.
    RenderBufferManagerPtr _bufferManager;

    /// The lighting (render index light primitives) manager.
    LightingManagerPtr _lightingManager;

    /// This manages the selection and picking data needed for task execution.
    SelectionHelperPtr _selectionHelper;

    /// The selection delegate for propagating selection updates.
    SelectionDelegateSharedPtr _selectionDelegate;

    /// The shared task backend passed to TaskManager, RenderBufferManager and LightingManager.
    /// This can be a scene index (SI) or a scene delegate (SD).
    TaskBackendSharedPtr _taskBackend;

    /// The free camera (SI or SD based).
    FramePassCameraPtr _camera;

    /// The backend selected for this frame pass at Initialize() time. true for scene-delegate
    /// (SD), false for scene-index (SI). Captured here so the pass keeps a consistent backend even
    /// if the global UseLegacySceneDelegate() switch changes afterwards.
    bool _useLegacySceneDelegate { false };

    /// @}

    EnginePtr _engine;
};

namespace ViewportEngine
{

/// Create a frame pass with the given preset list of tasks.
/// \param passDesc The frame pass descriptor.
/// \param presetTasks The preset list of tasks to create in the frame pass.
/// \return Returns a frame pass instance.
/// \note The overload without a preset, declared in viewportEngine.h, creates the default list.
/// This one is declared here because it names FramePass::PresetTaskLists, and viewportEngine.h
/// is included by this header, so it only sees FramePass as an incomplete type.
HVT_API extern FramePassPtr CreateFramePass(
    FramePassDescriptor const& passDesc, FramePass::PresetTaskLists presetTasks);

} // namespace ViewportEngine

} // namespace HVT_NS
