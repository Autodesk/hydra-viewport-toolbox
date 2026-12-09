# Render pipeline schema: analysis and workplan

## Goal

Move the render-task creation in Revit's `RhTaskCreationHelper::createRevitTasks`
(`Source/USD/AccGraphUSD/TaskAdapters/RhTaskCreationHelper.cpp`) into a Hydra 2.0 schema
(`HdRenderPipelineSchema`) so that:

1. **Task creation** comes from data: HVT builds the Storm task list from the schema, and render
   delegates that own their pipeline (HdFlash) build their own stage graph from the same prim.
2. **Runtime parameters** come from data: values that change at runtime (UI settings,
   interaction toggles, camera-derived values) are edits to the schema's data source, picked up by
   dirtying its locators. They no longer need host callbacks.

The schema describes *what* the pipeline draws, in order, never *how*: no task class names, no
algorithm choices (OIT vs WBOIT), no AOV-clearing rules.

The current `features` schema (one on/off switch per known effect) is a list of existing tasks.
It does not express Revit's pipeline and will be replaced.

## Baseline: `createRevitTasks` is the oracle

The schema is an implementation of today's Storm task creation, not a redesign of it. The
acceptance criterion: **from a schema describing Revit's pipeline, HVT produces the same Storm
task list as `createRevitTasks`**. Any difference is either a bug in the schema implementation
or a deliberate, documented decision (see findings below).

### What "the same" means

For the two task managers (one filled by the baseline, one by the schema builder), compare:

| Aspect | How |
|---|---|
| Task order | `TaskManager::GetTaskPaths(kExecutableBit, …)`, all tasks and enabled-only |
| Task type | `typeid(*TaskManager::GetTask(id))` |
| Task flags | render task vs not (`kRenderTaskBit`) |
| Enabled state | the enabled-only list, e.g. `silhouette` starts disabled |
| Committed values | after `CommitTaskValues`: `GetTaskValue(id, params)`, `collection`, `renderTags`; `HdxRenderTaskParams` has `operator==`, other params structs too |

Task *names* may differ (they are not semantics), but keeping them identical
(`renderTask_<materialTag>`, `rtGradientBackground`, …) makes the diff readable and keeps
`EnableTask(name)` call sites working. Compare by position, report by name.

Compare not only the first frame but also after **runtime changes**, since that is the schema's
second job:

- toggle `silhouette` on (baseline: `EnableTask`; schema: edit `enabled`);
- change the SSAO settings (baseline: shared `SSAOSettings`; schema: edit step params);
- change the frame pass params (camera, framing, render buffer size) and check every task follows.

### Where the oracle lives

`createRevitTasks` is in the Revit repo and depends on Revit types, so the HVT test carries a
**port** of it as the baseline (`test/tests/testRenderPipelineBaseline.cpp`):

- The Storm-only parts are copied as-is: the custom draw tasks with their depth and blend
  overrides, the order, the HVT helper calls, the debug-mode branches fixed to their defaults.
- The Revit-only task classes (`RhImageBackgroundTask`, `RhGradientBackgroundTask`,
  `RhSkyBackgroundTask`, `RhDirectContextTask`, `RhModelAnnotationRenderTask`,
  `RhWeightedBlendOitRenderTask`) are replaced by **stand-in classes** with the same base class
  and params type. The schema side registers the same stand-ins as host steps, so both sides
  create identical types. Revit later swaps in the real classes on both sides.
- The port records the Revit revision it was taken from, so it can be re-synced.

The comparison is CPU-only (task creation and committed values; no `Execute`), so it runs
without a GPU, unlike the image-baseline tests.

## Case 1: `HdxRenderTask` with overrides

On the Storm path, `createRevitTasks` creates these tasks, in this order:

| # | Material tag | Depth | Blend | Notes |
|---|---|---|---|---|
| 1 | *skydome* (`HdxSkydomeTask`) | — | — | First render task, so it clears the AOVs (case 2) |
| 2–4 | *image, gradient, sky background* | — | — | Revit fullscreen tasks (case 3) |
| 5 | `detailBackground` | test+write | opaque | |
| 6 | `underlay` | test+write | opaque | |
| 7 | `defaultMaterialTag` | material default | material default | HVT `CreateRenderTask` |
| 8 | *DirectContext* | — | — | Revit host task (case 3) |
| 9 | `lines` | test+write | opaque | |
| 10 | `retouched` | test+write | opaque | |
| 11 | `foreground` | test, no write | opaque | AVF labels |
| 12 | `silhouette` | test+write | opaque | Starts disabled, toggled during interaction |
| 13 | `modelAnnotationSurface` | test, no write | alpha-over | |
| 14 | `modelAnnotation` | off | alpha-over | Subclass: samples the depth AOV as `depthReadback` |
| 15 | `noDepthSurface` | off | opaque | |
| 16 | `noDepth` | off | opaque | |
| 17 | `additive`, `draworder` | material default | material default | HVT `CreateRenderTask` |
| 18 | `translucent` | — | — | WBOIT, or exact OIT behind a debug flag |
| 19 | `volume`, `detailForeground` | material default / test+write | material default / opaque | |

These are followed by the non-draw tasks: AOV input, bounding box, OIT/WBOIT resolve, selection,
SSAO, color correction, visualize AOV, present and pick.

### What varies between draws

- **Prims:** a material tag.
- **Depth:** test+write, test only, or off.
- **Blend:** material-implied (`SetBlendStateForMaterialTag`: additive, draworder) or alpha-over.
- **Depth as input:** only `modelAnnotation` reads the depth AOV (`depthReadback`).
- **Enabled:** a runtime toggle (`silhouette`).
- **Constant across all custom draws:** `enableLighting = true`, no-clear AOV bindings, and the
  camera and viewport from the frame pass.

### Findings

1. **Order is the semantics.** The sequence reproduces Revit's `GViewportAlgoBase::drawModelPass`
   layering. The schema needs an ordered list of steps.
2. **The custom draws ignore the frame pass collection.** `createCustomRenderTask` hard-codes root
   path `/` and repr `smoothHull`; HVT's `CreateRenderTask` uses `BasicLayerParams::collection`.
   Include and exclude paths would therefore not apply to draws 5–16. Deliberate or not? (Open
   question 1.)
3. **AOV clearing depends on position.** "The first render task clears" is computed at runtime
   (`GetFirstRenderTaskName`). It follows from the order and stays out of the schema.
4. **Two subclasses are workarounds, not pipeline features:**
   - `RhWeightedBlendOitRenderTask` restores the camera framing that `HdxWbOitRenderTask::Prepare`
     discards. This is a bug to fix in the task, not something to describe in the schema.
   - `RhModelAnnotationRenderTask` (drop the depth attachment, sample depth in the shader) is a
     real capability. It fits as a depth mode of `readback`.
5. **OIT vs WBOIT is a renderer option.** It is a Revit debug flag today; it belongs in render
   settings, not in the schema.

## Case 2: `CreateLightingTask`, `CreateShadowTask`, `CreateSkyDomeTask`

None of these is an ordinary rprim draw:

| Helper | Hydra task | What it does | Draws rprims? |
|---|---|---|---|
| `CreateLightingTask` | `HdxSimpleLightTask` (`HdTask`) | Gathers light sprims into a `GlfSimpleLightingContext` and publishes `lightingContext` and `lightingShader` to the task context. Values come from `LightingSettingsProvider`: excluded lights, shadows on/off, ambient, material, camera. | No. It produces state used by every lit draw. |
| `CreateShadowTask` | `HdxShadowTask` (`HdTask`) | Reads `lightingContext` and creates its own render passes: one per shadow map for each of the default, masked and translucent-to-shadow tags. Render tags fixed to `geometry`. Params: depth bias, cull style. | Yes, into shadow maps, not the frame. Requires lighting. |
| `CreateSkyDomeTask` | `HdxSkydomeTask` (`HdxTask`) | Fullscreen shader sampling the dome cubemap from `lightingShader`; honors the `domeLightCameraVisibility` render setting. Registered as a render task only to get AOV bindings, camera and framing, which also makes it the AOV-clearing first task. | No. Fullscreen fill. Requires lighting. |

So, besides draw steps, the schema needs:

- **Lighting and shadows as pipeline-level services.** They are not in the ordered sequence; they
  run before the draws. Runtime values: shadows enabled, ambient, excluded lights, optionally
  shadow depth bias.
- **Skydome as an ordered background step**, in the same slot as Revit's own backgrounds.
- **Implied dependencies.** Shadows and skydome need lighting; HVT infers that rather than asking
  the author to declare it.

## Case 3: custom tasks

### Backgrounds (`Background/`)

`RhImageBackgroundTask`, `RhGradientBackgroundTask` and `RhSkyBackgroundTask` all derive from
`RhBackgroundTask`, which is an `HdxTask` and has the same structure in every case:

- An `HdxFullscreenShader` running a Revit glslfx fragment (`backgroundGradient.glslfx`,
  `backgroundImage.glslfx`, `backgroundSky.glslfx`) that writes color and depth.
- A constant buffer of shader uniforms, plus an optional texture (image background).
- An internal `HdxRenderSetupTask` that unpacks `HdxRenderTaskParams` for the AOV bindings,
  camera and framing. The framing comes from Revit's view and crop rectangles
  (`computeFraming`), not from the view framing.
- `activate` / `deactivate`: all three are created and only the one matching the view's background
  setting runs. That is a runtime enable flag.

The uniform values are where the coupling to Revit lies:

| Background | Uniforms | Where they come from |
|---|---|---|
| Gradient | sky, horizon and ground RGBA; ground, horizon and sky split positions | Colors from `ViewDisplayMgr`. Splits computed in `Prepare` from the `GView` camera, ground height and crop rect. |
| Image | image texture; UV scale and offset | Path, fit and offsets from `ViewDisplayMgr`. Scale and offset depend on the image's pixel size and DPI and on the view zoom (`projToPageScale`). |
| Sky | sun direction + haze, ground color, camera basis, camera position, inverse view-projection, UV scale/bias | Sun from Revit's `SolarCalculator`. Cloudiness from the view setting. Camera data from the Hydra camera. Horizon fix-ups for elevation and ortho views. |

Flash already ports all three (`gradientBackgroundStage`, `imageBackgroundStage`,
`skyBackgroundStage`). Revit already sends the runtime values to Flash as scene-index prims, with
ad-hoc conventions:

- Gradient: `flGradientBackground`, a 15-float array
  `[skyRGBA, horizonRGBA, groundRGBA, groundPos, horizonPos, skyPos]`.
- Image: a 4-float array `[fit, offsetWidth, offsetHeight, viewDpi]` plus an `SdfAssetPath`.
  Flash derives scale and offset itself because it decodes the image.

These conventions are the first runtime parameters the schema should formalize, as typed
schemas instead of packed float arrays.

**Values the host must still compute** (they need Revit's view model): gradient split positions,
sun direction, view DPI. Camera basis, position and inverse view-projection can be derived from
the Hydra camera by the renderer.

### DirectContext (`DirectContext/`)

`RhDirectContextTask` is an `HdxTask` that also implements Revit's `DirectContext3DImpl` API.
It renders add-in-submitted DirectContext3D batches through Hgi, with its own GPU buffer pool,
interruption and convergence budget. It is inserted after the default material draw.

It has no renderer-neutral meaning. It needs a **host step**: a step type the host registers
with HVT, carrying an opaque payload that only HVT + Revit implement and that Flash ignores.

## Proposed schema shape

```
renderPipelines/<passName>
    role, rootPaths, aovs
    lighting                     one light task and one shadow task, before the steps
    skydome                      the dome light as the background, after lighting, before the steps
    steps: ordered vector
        { name, type, enabled, <type params> }
        type = draw        → draw { materialTag, rootPaths, repr, depthTest, depthWrite,
                                    depthReadback, blend, enableLighting }
        type = boundingBox → boundingBox { color, dashSize }
        type = background  → { kind: skydome | gradient | image | sky, typed params }
        type = <host>      → registered by the host, e.g. directContext
    postProcess: ordered vector (selection, ssao, colorCorrection, ...)
```

The pipeline, draw step and bounding box step members are implemented in `source/schemas/renderPipelineSchemas.py`;
the rest is proposed.

- **First job, task creation:** the step list. Adding, removing or reordering steps rebuilds the
  task list (Flash: recompiles the graph).
- **Second job, runtime values:** each step's `enabled` and `params`. Editing them dirties the
  step's locator and updates values only. Examples: toggling `silhouette`, SSAO settings from the
  UI, background colors and per-frame camera-derived background values.
- **Ordered vectors** need an `HdVectorOfSchemasSchema` typedef in a custom-code section, because
  `hdGenSchema.py` does not generate them directly.
- **Host extensibility:** HVT needs a step-type registry mapping a type token to a factory (create
  the task) and a commit function (read the step's schema). Flash already has the equivalent
  (`HdFlStageRegistry`).

## Status

Implemented: the draw step (case 1), the bounding box step, the pipeline's `lighting` and `skydome`, the resolve tasks, and their builder, `CreateRenderPipelineTasks`
(`include/hvt/engine/renderPipelineTasks.h`). `TestRenderPipelineTasks.revitDrawTasks` compares
the schema-built tasks with the port of `createRevitTasks` (name, type, enabled, params,
collection, render tags, and the params of the light and shadow tasks), before and after runtime edits (repr, root paths, `silhouette` toggle).

Findings so far:

- **One update function for every draw step.** The builder passes the step's settings to the
  material tag overload of `CreateRenderTask` as an update function, so a step keeps its OIT or
  WBOIT task type. `DefaultRenderTaskUpdateFn` runs first, then the step's settings.
- **One transparency technique per frame pass.** OIT (sorted per-pixel fragments) and WBOIT
  (weighted blending) each need their own resolve, and `HdxOitVolumeRenderTask` only writes to
  the OIT buffers, so it can't be paired with WBOIT. The builder uses the pass options for every
  step, as `CreateRenderTask` does: with WBOIT, volume is a plain render task. Revit creates
  volume with the default options, so with WBOIT its OIT volume render task has no OIT resolve
  task and volumes aren't drawn (`TF_CODING_ERROR` in `HdxOitVolumeRenderTask::Execute`). The
  port uses the WBOIT option for volume: a deliberate difference.
- **One resolve task, right after the last transparency draw.** The builder adds the WBOIT
  resolve task when the pass has a WBOIT render task, or else the OIT resolve task when it has an
  OIT or OIT volume render task, right after the last translucent or volume draw step (with
  WBOIT, after the plain volume draw too, as `CreateDefaultTasks` does). The later draws cover
  the transparency; the steps in between, e.g. a bounding box, stay under it. Revit resolves after
  `detailForeground`, which composites translucent over it; the port resolves before it: a
  deliberate difference. The resolve is not a step: how the transparency and the volumes reach
  the color AOV is the renderer's business.
- **The bounding box is a step.** Its position decides what is composited over it: before the
  resolve, the translucent prims and the volumes cover the boxes, as in OpenUSD's task
  controllers. `HdxBoundingBoxTask` draws into the AOV textures the AOV input task publishes, so
  HVT's `BoundingBoxTask` gives it the AOVs of the render pass state instead (non-Storm render
  buffers are not Hgi textures, so there it falls back to the AOV input textures). The boxes stay
  runtime values of the task; the step only sets the line style. `CreateDefaultTasks` creates it
  between translucent and volume, and the AOV input task after the resolve; the Revit port does
  the same, where `createRevitTasks` creates both after `detailForeground`.
  `TestTransparencyTaskOrder` covers the first frame, which has no AOV input textures yet.
- **Revit's WBOIT task is not HVT's.** `createRevitTasks` draws translucent with
  `RhWeightedBlendOitRenderTask`, derived from `HdxWbOitRenderTask` (Autodesk's OpenUSD fork),
  and resolves with `HdxWbOitResolveTask`. The builder detects WBOIT by casting to HVT's
  `WbOitRenderTask`, so it creates no resolve for Revit's task: Revit has to declare the resolve
  its task needs (see the host step registry).
- **One WBOIT draw per frame pass (from the code, not observed).** Each `WbOitRenderTask`
  allocates and clears its own two buffers and publishes them under the same task context tokens,
  so `WbOitResolveTask` composites only the last one. It also consumes Hydra's
  `HdxTokens->oitRequestFlag`, so it can't run alongside an OIT resolve task. Supporting several
  WBOIT draws needs buffers shared by all of them, as Hydra's OIT does.
- **No resolve needs the AOV input task.** `HdxOitResolveTask` composites into the color AOV of
  the render pass state in the task context; `WbOitResolveTask` now does the same (it used to read
  the color texture the AOV input task publishes, so a resolve before it failed on the first
  frame). In Storm the AOV input task only publishes the AOV textures for the tasks that read the
  task context (bounding box, post-process), and the volume draw reads depth through its own AOV
  input bindings. `TestRenderPipelineRendering.renderWbOitTranslucent` covers it.
- **MSAA (open).** Translucent, volume and both resolves write the single-sampled AOV textures,
  and every MSAA draw resolves its AOVs into them when its pass ends, so an MSAA draw after them
  (e.g., Revit's `detailForeground`) overwrites them. Untested.
- **AOV clearing differs.** Revit's custom draws always use no-clear AOV bindings; the builder
  uses HVT's rule that the first render task clears. Untested: nothing renders, so the bindings
  are empty on both sides.
- **Lighting is per frame pass.** `HdxSimpleLightTask` publishes one lighting shader in the task
  context that every render task reads; a step only chooses lit or unlit (`enableLighting`).
  Shadow casters come from each light's shadow collection, not from the steps. So lighting
  is a pipeline member: the builder creates one light task and one shadow task before the steps
  (Storm only). Whether shadows are on stays a runtime setting (`LightingSettingsProvider`).
- **The sky dome is a pipeline member, not a step.** It fills the background with depth test off
  and writes far depth, so any position other than first would paint over the draws. Flash
  derives the same position from its data dependencies (`HdFlSkyBackgroundStage`, after Clear)
  and switches it with `showSkyBackground`. It shows the scene's active dome light: Storm and Flash
  both use the first dome light, for the background and for ambient lighting. In Storm the cubemap
  comes from the lighting shader, so `skydome` alone still creates the light task (not the shadow
  task). Toggling it adds or removes the task in HVT, while it's value-only in Flash.

`TestRenderPipelineTasks.defaultTasks` compares a schema pipeline with the Storm tasks of
`CreateDefaultTasks`, excluding by name the AOV input task and the screen space tasks after it.

Next: the post-process list, then a rendered image comparison of the two pipelines.

## Workplan

Every step ends with the baseline comparison passing for everything implemented so far. Steps
not yet covered by the schema are excluded from the comparison explicitly, never silently.

1. **Baseline port and comparator.** Port `createRevitTasks` into the HVT test with stand-in task
   classes, and write the comparator (order, type, flags, enabled, committed values). Run it
   baseline-vs-baseline first so the comparator itself is proven.
2. **Answer open question 1** (does a draw step inherit the frame pass collection?). The baseline
   reproduces today's behavior either way; the answer decides whether a difference is a bug or
   a documented change.
3. **Case 1 schema:** ordered step vector plus the draw step.
4. **HVT step registry and builder.** The case 1 draws match the baseline, including the
   `silhouette` toggle as a runtime edit.
5. **Case 2:** lighting and shadow services, and the skydome background step.
6. **Case 3:** background and DirectContext steps as host steps using the stand-ins; typed
   gradient, image and sky params schemas replacing Flash's float-array conventions.
7. **Post-process list:** AOV input (implicit, before the first screen space task), selection, SSAO (with the settings
   change as a runtime edit), color correction, visualize AOV, present, pick. At this point the
   whole Storm task list matches the baseline.
8. **Fix the WBOIT framing bug** in the task itself, independent of the schema. Both sides switch
   from the stand-in to the fixed task together.
9. **Flash:** build the stage graph from the same steps, including mapping Revit's custom material
   tags onto Flash's draw stages. Not covered by the Storm baseline; needs its own oracle (Flash's
   current default graph for the same scene).

## Open questions

1. Should the custom draws respect the frame pass collection (include/exclude paths, repr), or is
   the hard-coded `/` + `smoothHull` intentional?
2. Material tags: Revit's custom tags (`lines`, `silhouette`, `noDepth`, ...) are Storm material
   tags today. How does Flash bucket draws, and can it honor arbitrary tags in order?
3. Backgrounds: generic fullscreen-shader step in HVT (shader asset + typed constants), or typed
   background kinds implemented per renderer? The second keeps Flash parity; the first moves
   Revit's three tasks out of Revit.
4. Should camera-derived values (sky inverse view-projection, camera basis) be computed by the
   renderer from the Hydra camera, so the host only publishes what needs Revit's view model?
5. The current schema is keyed by pass name, matched to the rprim collection name. Is one pipeline
   per frame pass the right granularity for Revit's overlay passes?
