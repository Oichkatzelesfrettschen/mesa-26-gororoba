# R3V expansion candidates

This list holds the open mechanisms that widen R3V beyond its executing routes. It comes from a source audit of the
driver against the Vulkan 1.0 core requirements and the R300 hardware documents. Each row is a proposal: its prediction
waits for a run, and its falsifier names what ends it. The active conformance queue stays in
[r3v-current-program-status.md](r3v-current-program-status.md), and the owner of that queue decides when a candidate
enters it.

Two limits bound every row. The fragment pipe computes in 24-bit floating point, whose precision and exponent range
miss the Vulkan requirement for undecorated 32-bit operations, so strict conformance stays out of reach on this
hardware. The host has no GPU reset, so each candidate that runs on the target needs an attended cell first.

| Candidate | Priority | Depends on | Next step or blocker |
|---|---|---|---|
| `general-submit-admission`: Design a submission rule that admits more than one digest per authorization | P1 | ready | Write the offline validator first and count the attended cells it saves. |
| `honest-surface-record`: Correct advertised off-feature limits, stale documents and the non-pass ledger | P1 | ready | Lower maxImageDimension1D, Cube and 3D to the sizes that image creation accepts, and correct the stale extent comment. |
| `fragment-baker-extraction`: Move the R300 US register baker out of Gallium into the shared r300 library | P2 | ready | Separate the baker from r300_context through a small option structure, and compare its output on the existing shader corpus byte for byte. |
| `fragment-precision-deviation`: Quantify the fragment precision deviation | P2 | ready | Include cancellation with a negative register operand, which the measured source-read law predicts to fail RelaxedPrecision addition, and the exponent range as a second bound. |
| `generated-deviation-profile`: Generate the published non-conformance profile from the ledgers | P2 | `honest-surface-record`, `fragment-precision-deviation` | Waits on the dependency. |
| `msaa-4x-resolve`: Native 4x multisampling with hardware resolve | P2 | `RADEON-CS-MULTISAMPLE-COLOR-SIZE` | Waits on the dependency. |
| `native-render-extent-ladder`: Raise the single-tile render ceiling from 256 toward 2560 | P2 | ready | Record the prediction for the next width rung and add its cell to the attended list. |
| `nir-shadow-front-end`: Link NIR and libr300_compiler into R3V in shadow mode | P2 | `fragment-baker-extraction` | Waits on the dependency. |
| `cpu-stage-executor`: Structured CPU executor for vertex and compute stages | P2 | `nir-shadow-front-end` | Waits on the dependency. |
| `compute-queue-on-host-route`: Advertise compute when the CPU route is complete | P2 | `cpu-stage-executor` | Waits on the dependency. |
| `fragment-compile-budget-refusal`: Compile general fragment shaders and refuse over-budget ones at pipeline creation | P2 | `nir-shadow-front-end` | Waits on the dependency. |
| `fragment-builtins-from-vertex-stage`: Supply FragCoord, FrontFacing and derivatives from the CPU vertex stage | P2 | `fragment-compile-budget-refusal` | Waits on the dependency. |
| `general-state-emitter`: Bounded state-vector emitter for topology, blend, depth, raster and multiple targets | P2 | `fragment-compile-budget-refusal` | Waits on the dependency. |
| `occlusion-queries`: Occlusion queries from the Z-pass counter | P2 | `general-state-emitter` | Waits on the dependency. |
| `swapchain-shm-then-dri3`: Present through X11 shared memory first, then DRI3 | P2 | `native-render-extent-ladder` | Waits on the dependency. |
| `texture-path-breadth`: Sampled formats, mipmaps, cube, 3D, sRGB, filtering and addressing | P2 | `fragment-compile-budget-refusal` | Waits on the dependency. |
| `composed-4096-surfaces`: Compose 4096 images from 2048 tiles | P2 | `native-render-extent-ladder`, `texture-path-breadth` | Waits on the dependency. |
| `vertex-format-admission`: Admit vertex formats in pipelines first, then advertise them | P2 | `cpu-stage-executor` | Waits on the dependency. |
| `zink-ceiling-probe`: Test the zink ceiling on the host model | P2 | `honest-surface-record` | Waits on the dependency. |

### Design a submission rule that admits more than one digest per authorization

Today an unarmed submit ends in device loss, and arming binds one exact stream digest to one attempt. Applications cannot run under that. Propose admission by stream class: every state register inside a retained-receipt range, offline kernel replay clean, hazard policy clean, and a per-session owner token. This item produces the design and its offline validator; enabling it is a separate owner decision with linux-radeon-gororoba and steinmarder-r300 review.

- Prediction: The offline validator accepts every retained good stream and rejects every known-bad stream and every single-register mutation outside receipt ranges.
- Falsifier: One known-bad stream accepted, or one retained good stream rejected without a named reason.
- Acceptance: Calibration results on both corpora are retained, and the owner records a decision. Until then the one-shot gate stays unchanged.
- Runs on: the RS485M target, attended.

### Correct advertised off-feature limits, stale documents and the non-pass ledger

With their features disabled, set maxSamplerAnisotropy to 1 and maxClipDistances and maxCombinedClipAndCullDistances to 0. Decide maxFragmentInputComponents separately: 40 is what the hardware can carry, 64 is the core minimum. Keep maxPerStageResources at 44. Update the 64x64 text in the boundary and WSI documents to 256. Split mandatory_format_feature_absent per format and feature bit into silicon, kernel and unbuilt. Reclassify the 14 commands that record work but are audited as fail-closed; the 15 commands that only poison stay listed as poison.

- Prediction: Zero dEQP Pass results change. The CTS checks for clip and anisotropy limits are minimum checks conditioned on the feature, so over-reporting never failed and correcting it moves nothing. dEQP-VK.info.device_properties stays Fail. The format ledger yields at least one CPU-routable row (storage texel buffer for compute) now filed as silicon.
- Falsifier: Any existing Pass turns to Fail, or the per-bit split finds every row to be silicon-forbidden.
- Acceptance: The advertised-surface and entry-point audits pass with the new classification, every ledger row names one bin and one evidence class, and no document states a render ceiling that differs from r3v_private.h.
- Runs on: the host model.

### Move the R300 US register baker out of Gallium into the shared r300 library

r300_emit_fs_code_to_buffer takes r300_context only to read capability flags. Extract its R300 branch into a function over the compiled code object and an explicit target descriptor, returning r300_fragment_binary. r300g calls the same function. The R400 bank path stays selectable by r300g and is never selected by R3V.

- Prediction: Every checked-in golden fragment block regenerates byte-for-byte, and r300g emission is byte-identical across the existing compiler tests.
- Falsifier: One differing dword in any golden block, or a hidden dependency on context state beyond the capability flags.
- Acceptance: The golden generator runs its --check mode without constructing a fake r300_screen or r300_context, and the shared library links without a Gallium include.
- Runs on: the host model.

### Quantify the fragment precision deviation

Sweep the FP24 host model for add, multiply, reciprocal, exponent and logarithm against two bounds: correctly rounded binary32 and the weaker RelaxedPrecision bound. Include the negative-source predecessor law. Then confirm selected worst cases on silicon and measure the unmodelled constant, texture and presubtract source reads.

- Prediction: Undecorated add and multiply fail the binary32 bound for almost all inputs whose exact result needs more than 17 significant bits. RelaxedPrecision add and multiply pass, since FP24 has more mantissa than half precision.
- Falsifier: A RelaxedPrecision operation exceeds its bound, or silicon disagrees with the model on a sampled value.
- Acceptance: A retained table gives worst error per operation and per decoration, states its sampling conditions, and is the cited source for the profile's precision row.
- Runs on: the RS485M target, attended.

### Generate the published non-conformance profile from the ledgers

Generate one table and one machine-readable profile from the limit receipts, format table, refusal ledger and precision results. Each row carries the Vulkan requirement, the actual value, the bin (silicon, kernel, unbuilt), the evidence class and the removal condition.

- Prediction: Every current dEQP info-surface Fail maps to at least one row, and no row lacks a source.
- Falsifier: A Fail with no row, or a row whose bin is contradicted by an executing route.
- Acceptance: The generator has a check mode in the test suite, and removing a receipt or changing a limit without its row fails the check.
- Runs on: the host model.

### Native 4x multisampling with hardware resolve

Add anti-alias configuration, sample positions, a four-times color footprint, and the resolve pass behind vkCmdResolveImage and subpass resolves. A 2x2 supersampled host render is the calibration arm. Correction from the critique: Test the 1/16 sample grid that can hold the standard positions, or report standardSampleLocations as false.

- Prediction: Resolved edge pixels equal the four-sample box filter. RGBA8 passes. Direct sampling of multisampled images stays unavailable, so 4x is withheld from any limit that promises it.
- Falsifier: Edge pixels differ from the box filter beyond one 8-bit step, or kernel replay refuses the resolve words.
- Acceptance: Color and depth framebuffer sample counts report 1 and 4 with a named receipt, and sampled-image sample counts are reported separately and honestly.
- Runs on: the RS485M target, attended.

### Raise the single-tile render ceiling from 256 toward 2560

Run the existing extent-probe rungs one at a time through replay and then an attended cell. The advertised limit follows the widest retained rung.

- Prediction: Each rung up to 2560 matches analytic coverage exactly, with canaries intact and no kernel message.
- Falsifier: One mismatched pixel, a canary change, a kernel refusal at a wider pitch, or a kernel log delta. Stop at the first.
- Acceptance: R3V_MAX_RENDER_EXTENT equals the widest retained rung and the limit receipt names it. 4096 remains a recorded deviation.
- Runs on: the RS485M target, attended.

### Link NIR and libr300_compiler into R3V in shadow mode

At pipeline creation, translate each module through SPIR-V to NIR beside the existing direct admitter, compare the results, and keep the direct admitter's output as the one that executes. Admission does not change. Needs the owner's decision on the 'no NIR' doctrine.

- Prediction: The separation audit passes unchanged, because it names Gallium and not NIR. For every module admitted today, the NIR route gives the same vertex job semantics and the same fragment block as the checked-in one.
- Falsifier: The separation audit reports a forbidden symbol or include, or any admitted module produces a differing job result or register word.
- Acceptance: The shadow comparison runs over the whole admitted-module corpus with zero unexplained differences, and deliberately corrupted modules are detected by both paths.
- Runs on: the host model.

### Structured CPU executor for vertex and compute stages

Extend the straight-line vertex job into a NIR-derived program with structured control flow, 32-bit integers, uniform and storage buffers, push constants, specialization constants, shared memory, barriers and atomics. Binary32 arithmetic here is ordinary SSE, so vertex and compute precision can meet the specification. Start as an interpreter; choose a JIT only after profiling on the K8.

- Prediction: The 111 blocking robustness cases, all of the index-from-uniform-buffer compute shape, leave Fail in the host model. Vertex-stage integer formats can then be admitted by pipelines before they are advertised.
- Falsifier: Any of the 111 cases still fails for a reason inside the executor, or results differ from a lavapipe reference on the same modules.
- Acceptance: The 111 cases pass host-side with bounds checks proven by known-bad inputs, and the executor contains no fallthrough that silently skips an operation.
- Runs on: the host model.

### Advertise compute when the CPU route is complete

The specification requires a graphics-plus-compute family and does not say where compute executes. Change the claim rule from 'every verb on both host and GPU routes' to 'the general CPU compute stage is complete', covering dispatch, indirect dispatch, storage buffers, storage texel buffers, atomics and barriers. GPU verbs become an optional accelerator.

- Prediction: The 5,888 cases refused for queue-family count do not all move, since some need a second family; the count falls and every newly running case is Pass or a named refusal, with zero new Fail.
- Falsifier: The refusal count does not fall, or a newly exposed case returns success without doing its work.
- Acceptance: The environment gate is gone, no compute command is a successful no-op, and the unconditional bit is backed by the host-model compute slice.
- Runs on: the host model.

### Compile general fragment shaders and refuse over-budget ones at pipeline creation

Replace the six recognized fragment shapes with compiled NIR. Unroll and flatten, then check 64 ALU, 32 TEX, four levels, 32 temps, 32 constants and 10 interpolators. Over-budget programs fail vkCreateGraphicsPipelines with a ledgered reason. Uniform and push-constant values become US constants, quantized to FP24 at draw time.

- Prediction: Host-side, a fixed sample of dEQP draw and pipeline fragment modules moves from shape refusal to either a compiled program or a named budget refusal. All six existing shapes keep identical blocks. On silicon, the first new compiled program matches the FP24 host model on every pixel.
- Falsifier: More than half of the fixed sample is refused for budget, which would make a general compiler poor value; or a silicon pixel differs from the FP24 model outside the documented unmeasured source classes.
- Acceptance: The refusal ledger contains no unnamed reason, an over-budget and an in-budget control behave as expected, and one attended cell per new program class is retained.
- Runs on: the RS485M target, attended.

### Supply FragCoord, FrontFacing and derivatives from the CPU vertex stage

After clipping, attach window position, facing and analytic varying gradients as extra varyings. Derivatives of arbitrary expressions are not covered by this method; those shaders are refused instead of being given zero.

- Prediction: FragCoord and FrontFacing match exactly at pixel centers within FP24. Derivatives of plain varyings match the analytic gradient. A shader using eight vec4 varyings plus derivatives is refused for interpolators.
- Falsifier: A FragCoord error above one FP24 step at the tested extents, or any derivative silently evaluating to zero.
- Acceptance: R3V never calls the derivative-to-zero pass, the three built-ins each have a retained cell, and the refusal ledger names the interpolator overflow.
- Runs on: the RS485M target, attended.

### Bounded state-vector emitter for topology, blend, depth, raster and multiple targets

Emit the complete graphics state from a validated state struct instead of a fixed cell: all Vulkan 1.0 core topologies without geometry or tessellation, by CPU assembly where needed; shared UNORM blending, blend constants, write masks, stencil state, depth bias, Z16 and Z24S8, and up to four same-state color targets. independentBlend stays off.

- Prediction: For every existing cell, the general emitter produces an identical command stream. New states pass the offline kernel command-stream replay before any attended run, and blended pixels match the UNORM blend model within one 8-bit step.
- Falsifier: An existing cell's stream changes, kernel replay refuses a state the emitter accepts, or a blend result is off by more than one step.
- Acceptance: The dynamic-state setters for blend constants, depth bias and stencil stop poisoning command buffers, and each new state family has one retained attended cell.
- Runs on: the RS485M target, attended.

### Occlusion queries from the Z-pass counter

Bracket draws with the ZB pass counter and write the count to a buffer. Implement vkCmdCopyQueryPoolResults on the host. Keep timestamps and precise occlusion off until exactness is shown.

- Prediction: Zero-coverage and full-coverage draws return zero and the exact pixel count at one sample.
- Falsifier: A nonzero count for a fully occluded draw, or a count that varies across identical runs.
- Acceptance: Query pools stop being zero-only, CopyQueryPoolResults stops poisoning, and a retained cell covers empty, partial and full coverage.
- Runs on: the RS485M target, attended.

### Present through X11 shared memory first, then DRI3

Expose VK_KHR_swapchain over the common WSI software route, which needs CPU-readable linear images, before attempting buffer export. For DRI3, wire the existing radeon export and import helpers, which have no R3V caller today.

- Prediction: The shared-memory route opens dEQP xcb swapchain creation cases that execute zero cases today. Window extents above the render ceiling remain refused until the extent ladder advances.
- Falsifier: Swapchain creation fails for a reason other than extent, or presented pixels differ from the rendered image.
- Acceptance: The shared-memory route passes under a virtual X server host-side; the DRI3 route has an attended display receipt before it becomes the default.
- Runs on: the RS485M target, attended.

### Sampled formats, mipmaps, cube, 3D, sRGB, filtering and addressing

Program the TX unit from descriptors for UNORM8, sRGB, 16-bit packed and BC formats, mip chains, cube and 3D images, wrap modes and linear filtering of UNORM data. Each format bit is advertised only when its complete meaning executes. Float formats keep nearest filtering and therefore lack the linear bit. Correction from the critique: Make the float-linear cell bypass r300g, which forces nearest filtering before the hardware sees the state.

- Prediction: UNORM linear filtering matches the dEQP tolerance. Float linear filtering stays unavailable, so the mandatory-format case for R16F-class formats remains Fail permanently.
- Falsifier: UNORM filtering misses the tolerance; or an attended float-linear cell filters correctly, which would refute the r300g comment and move a row out of the silicon bin.
- Acceptance: One retained cell per format class and addressing mode, plus the float-linear discriminator cell with its outcome recorded either way.
- Runs on: the RS485M target, attended.

### Compose 4096 images from 2048 tiles

Store a composed image as up to four tiles with an offset table. Copies split at tile edges. Rendering repeats the draw per tile with a translated scissor. Nearest and linear sampling need per-tile fetches or halo texels, which spend TEX and ALU budget. Correction from the critique: Design a three-chart cover for linear sampling at 4095 and 4096; the four-tile halo cover is exact to 4094.

- Prediction: Copies and rendering are exact across the seam. Sampling costs enough budget that some shaders legal at 2048 are refused at 4096.
- Falsifier: A seam pixel written twice or missed, or a linear seam sample that differs from the single-tile oracle.
- Acceptance: A checkerboard seam cell is retained for render and for sampling. maxImageDimension2D and framebuffer limits rise to 4096 only when both hold.
- Runs on: the RS485M target, attended.

### Admit vertex formats in pipelines first, then advertise them

Fetch every mandatory vertex-buffer format on the CPU, including integer formats, then grant the format bit in the same change that makes pipeline creation accept it. Honor instance divisors already modelled in the shared vertex stream.

- Prediction: The 213 cases that turned to Fail in the earlier grant-only experiment stay out of Fail, because pipeline creation now accepts the formats.
- Falsifier: Any of those 213 cases fails at vkCreateGraphicsPipelines after the grant.
- Acceptance: The advertised-surface audit names an executing fetch route per granted format, and the mandatory vertex-format list has no unexplained gap.
- Runs on: the host model.

### Test the zink ceiling on the host model

Load zink on R3V without hardware and record the first missing requirement, then model each later gate from source. Compare every GL extension zink would claim with what r300g claims and with what the R3V route can execute.

- Prediction: The first stop is a missing required device extension. With all gates hypothetically met, the version is GL 2.0 without sRGB sampling and GL 2.1 with it. Any entry above r300g comes from an unconditional zink capability with no executing route.
- Falsifier: One GL feature that renders correctly through R3V on RS485M and that r300g could not implement on the same blocks or CPU path.
- Acceptance: A table lists each gate, its source line and its bin. The result is recorded as a consumer test only; r300g remains the GL driver.
- Runs on: the host model.
