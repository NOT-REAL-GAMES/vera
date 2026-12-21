#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
#if defined(_WIN32)
#ifdef VERA_BUILD
#define VERA_API __declspec(dllexport)
#else
#define VERA_API __declspec(dllimport)
#endif
#else
#define VERA_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
#define VERA_ABI_VERSION 1u
#define VERA_IN_FLIGHT 3u
typedef struct Vera Vera;
typedef enum VeraPath {
    VERA_INDEXED = 0,
    VERA_MESH = 1,
    VERA_OBJECTS = 2,
    VERA_MESH_OBJECTS = 3,
    VERA_AUTO = 4,
    VERA_INDIVIDUAL = 5,
    VERA_INDIRECT = 6
} VeraPath;
typedef enum VeraWork { VERA_SINGLE = 0, VERA_PATCHES = 1, VERA_WORLD = 2 } VeraWork;
typedef enum VeraEffect { VERA_SHADOW = 1, VERA_REFLECTION = 2, VERA_AO = 4, VERA_GI = 8 } VeraEffect;
typedef enum VeraRTQuality {
    VERA_RT_OFF = 0,
    VERA_RT_LOW = 1,
    VERA_RT_MEDIUM = 2,
    VERA_RT_HIGH = 3
} VeraRTQuality;
typedef enum VeraFlags {
    VERA_VALIDATE = 1,
    VERA_ENABLE_RT = 2,
    VERA_CHECK_IDS = 4,
    VERA_PRESENT = 8,
    VERA_ENABLE_OBJECTS = 16,
    VERA_NO_CULL = 32,
    VERA_COMPACT = 64,
    VERA_PREPASS = 128,
    VERA_DEFERRED = 256,
    VERA_RESIDENT = 512,  /* pin all finest pages at scene creation */
    VERA_DAYLIGHT = 1024, /* disable the procedural street lamps */
    /* Select at most one RT override. Coherent full-rate daylight shares AO and GI by default. */
    VERA_REFERENCE_RT = 2048,   /* use the full-precision fragment ray path for comparisons */
    VERA_INDEPENDENT_AO = 4096, /* trace a separate AO ray on the coherent path */
    VERA_RESTIR_GI = 8192,      /* experimental GI resampling on the coherent path */
    VERA_RESTIR_FAST = 16384,   /* experimental fast GI resampling on the coherent path */
    VERA_POINT_LIGHTS = 32768,  /* direct and one-bounce diffuse lighting, resident deferred RT at full rate or with VERA_SPARSE_RT; see vera_set_daylight */
    VERA_RESTIR_DI = 65536,     /* temporal and spatial resampling of point lights */
    VERA_DI_REFERENCE = 131072, /* enumerate primary point lights, retain sampled diffuse bounce */
    /* Optional night experiments (-DVERA_SER=ON). Choose one with POINT_LIGHTS, RESTIR_DI and RESTIR_FAST.
       RAYGEN is the same two-pass control with no invocation reorder instruction. */
    VERA_RAYGEN = 1u << 18,
    VERA_SER_DIRECTION = 1u << 19,
    VERA_SER_MATERIAL = 1u << 20,
    VERA_SER_BOUNCE = 1u << 21,
    VERA_SER_VALIDATION = 1u << 22,
    VERA_SER_HITS = 1u << 23,
    VERA_SER_STRATUM = 1u << 24,
    VERA_SER_SURFACE = 1u << 25,
    VERA_DENOISE_RT = 1u << 26, /* filter coherent full-rate RT lighting before KRU */
    // Trace a grid of shadow, reflection and shared AO/GI queries. Requires
    // resident deferred daylight RT, KRU and mask 15. The grid starts at one
    // site per 2x4 block. A positive frame budget adapts this shared grid
    // between 2x2 (densest) and 5x4 (fallback) instead of using per-effect limits.
    VERA_SPARSE_RT = 1u << 27,
    /* Optional starting grid for VERA_SPARSE_RT. Choose at most one. */
    VERA_SPARSE_2X4 = 1u << 28, /* the default, kept for existing callers */
    VERA_SPARSE_2X2 = 1u << 29, /* start at the densest grid */
    VERA_SPARSE_5X4 = 1u << 30, /* start at the fallback grid */
    // Use general hit records for pack scenes that accept arbitrary live materials.
    VERA_LIVE_ASSETS = 1u << 31
} VeraFlags;
typedef struct VeraPointLight {
    float position[3], radius; /* world units, finite range */
    float intensity[3];        /* linear RGB radiant intensity */
} VeraPointLight;
// Configured path when all four effects run at 100%. Sparse-only renderers return VERA_GI_NONE.
typedef enum VeraFullRateGI {
    VERA_GI_NONE = 0,
    VERA_GI_FRAGMENT = 1,
    VERA_GI_SHARED = 2,
    VERA_GI_INDEPENDENT = 3,
    VERA_GI_RESTIR = 4,
    VERA_GI_FAST = 5
} VeraFullRateGI;
typedef enum VeraCapabilities {
    /* meshShader, shaderObject, dynamicRendering, synchronization2, timelineSemaphore,
       maintenance4 and shaderDemoteToHelperInvocation */
    VERA_CAP_REQUIRED = 1,
    VERA_CAP_RT = 2,       /* accelerationStructure,bufferDeviceAddress,rayQuery */
    VERA_CAP_GEOMETRY = 4, /* primitive ID verification */
    VERA_CAP_INDIRECT_COUNT = 16,
    VERA_CAP_MULTIDRAW = 8, /* multiDrawIndirect and drawIndirectFirstInstance */
    VERA_CAP_SER_NV = 32    /* rayTracingPipeline and rayTracingInvocationReorder (NV) */
} VeraCapabilities;
// The callback submits the supplied batch in order before returning, under the host's queue lock.
typedef VkResult (*VeraSubmit)(void *user, VkQueue queue, const VkSubmitInfo2 *submit);
typedef struct VeraBackend {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family, enabled;
    VeraSubmit submit; // NULL for an exclusively assigned queue
    void *user;
} VeraBackend;
typedef struct VeraConfig {
    uint32_t abi_version, width, height, gpu, flags;
    const VeraBackend *host; // NULL for Vera ownership
    const char *const *instance_extensions;
    uint32_t instance_extension_count;
    const char *scene; // NULL for the two grid workloads
    uint64_t ram_bytes, vram_bytes;
    uint32_t scale_percent; // per axis, 33 with performance selects exactly 1/3 rounded
    uint32_t temporal;      // 0 off, 1 performance, 2 balanced, 3 quality, 4 native filter
    uint32_t jitter;
    const char *cache_path;
} VeraConfig;
typedef struct VeraFrame {
    uint32_t work, path, effects, capture;
    float seconds;
    uint32_t camera_cut, manual_camera;
    uint32_t allow_calibration; // opt in to sampling alternative grid paths during idle frames
    float eye[3], target[3];
    float budget_ms; // zero selects fixed quality at maximum
    float minimum[4], maximum[4], priority[4];
    VkImage destination; // optional transfer destination, same queue family and resolution
    VkImageLayout initial_layout, final_layout;
    VkSemaphore wait_binary, signal_binary;
    double eye64[3], target64[3];
    uint32_t has_camera64; // non-zero selects eye64/target64 for floating-origin precision
} VeraFrame;
typedef struct VeraTicket {
    uint64_t value;
    VkSemaphore complete;
    VkImage image; // internal output retained until this slot is reused
    VkImageLayout layout;
} VeraTicket;
typedef struct VeraMetrics {
    double gpu_ms, reconstruction_ms, cpu_ms;
    uint64_t gpu_end_ticks;
    float rates[4]; // fraction of input pixels scheduled per effect, including sparse edge cells
    uint64_t revision, bytes_read, ram_bytes, vram_bytes, ray_bytes;
    uint32_t missing_pages, environment;
    uint32_t selected_path, calibration_samples, upload_failures;
    // Consecutive GPU timestamp intervals. Setup includes culling, shadow maps and cube probes.
    double visibility_ms, lighting_ms, glass_ms, setup_ms, ray_build_ms, delivery_ms;
} VeraMetrics;
VERA_API VeraConfig vera_default_config(void);
VERA_API VeraFrame vera_default_frame(void);
VERA_API Vera *vera_create(const VeraConfig *);
// Optional scene controls. A null cache derives a private cache path from the stage.
// Completed VERAAS03 caches have no importer dependency.
typedef struct VeraCamera {
    char name[128];
    float eye[3], target[3], up[3], vertical_fov, near_plane, far_plane;
} VeraCamera;
typedef struct VeraSceneStatus {
    uint32_t camera_count, complete, revision, active_instances, visible_meshlets;
    uint32_t completed_groups, total_groups, resident_pages, total_pages;
    uint64_t reloads, importer_bytes, evictions, physical_bytes_read;
} VeraSceneStatus;
typedef struct VeraActorInfo {
    char name[128];
    uint32_t joint_count, target_count, clip_count;
} VeraActorInfo;
VERA_API Vera *vera_create_scene(const VeraConfig *, const char *scene_cache, const char *camera);
// Load a different scene cache into an existing Vera on the same Vulkan device, without
// recreating the device, swapchain or presentation surface. Waits for in-flight frames to
// finish first, so the old scene's acceleration structures can be released safely. The
// scene cache must be a resident pack or a v3 cache; pass a null camera to keep the old one.
VERA_API int vera_set_scene(Vera *, const char *scene_cache, const char *camera);
VERA_API int vera_scene_status(Vera *, VeraSceneStatus *);
VERA_API int vera_camera(Vera *, uint32_t index, VeraCamera *);
VERA_API int vera_select_camera(Vera *, const char *name);
// Live imports. Call on the submission thread between frames. A placement has
// a stable, nonzero id. Submit increasing revisions of an immutable pack, one
// at a time. The pack must remain readable for the lifetime of the placement.
// Matrices are row-major affine, with translation at 3, 7, 11 (null = identity).
// Status polls without waiting. It reports the latest revision prepared for
// drawing, including world-space bounds. Only commit enables animation.
// Cancel restores the placement (or whole scene with open_alone) as it was
// before the first revision. A failed submission remains cancellable.
typedef struct VeraAssetStatus {
    uint64_t revision;
    uint32_t pending, failed, committed, actor_count;
    char error[256];
    float center[3], radius;
} VeraAssetStatus;
VERA_API int vera_asset_submit(Vera *, uint64_t id, uint64_t revision, const char *pack,
                               const float *matrix4x4, uint32_t open_alone);
VERA_API int vera_asset_status(Vera *, uint64_t id, VeraAssetStatus *);
VERA_API int vera_asset_commit(Vera *, uint64_t id);
VERA_API int vera_asset_cancel(Vera *, uint64_t id);
// Drop all live placements and reveal the original scene.
VERA_API int vera_asset_clear(Vera *);
VERA_API int vera_asset_remove(Vera *, uint64_t id);
VERA_API int vera_asset_transform(Vera *, uint64_t id, const float *matrix4x4);
// Part numbers are local to the placement. Part transforms are relative to its root.
VERA_API int vera_asset_actor_info(Vera *, uint64_t id, uint32_t part, VeraActorInfo *);
VERA_API int vera_asset_actor_play(Vera *, uint64_t id, uint32_t part, uint32_t clip, uint32_t loop);
VERA_API int vera_asset_actor_transform(Vera *, uint64_t id, uint32_t part, const float *matrix4x4,
                                        uint32_t visible);
// Actor controls for packs containing skinned or morphing nodes. Permanent
// functions return 0 and set vera_error() on invalid indices or arguments.
VERA_API uint32_t vera_actor_count(Vera *);
VERA_API int vera_actor_info(Vera *, uint32_t actor, VeraActorInfo *);
// Pass as the clip to vera_actor_play to select the rest pose (no clip). Valid
// for every actor, including actors with clip_count == 0.
#define VERA_ACTOR_CLIP_NONE 0xffffffffu
// Select built-in clip playback at frame.seconds + start_seconds. loop=0 clamps
// at the last key; loop=1 wraps within the clip's [first key, last key] span.
// Clears manual joint and weight overrides for this actor. VERA_ACTOR_CLIP_NONE
// clears them and returns to the rest pose and default morph weights.
VERA_API int vera_actor_play(Vera *, uint32_t actor, uint32_t clip, float start_seconds, uint32_t loop);
// Global joint transforms in world space, row-major, ordered like the skin's
// joint list. Vera multiplies each by its inverse bind matrix. Overrides the
// built-in joint pose until changed or cleared by vera_actor_play.
VERA_API int vera_actor_set_joints(Vera *, uint32_t actor, const float *matrices4x4, uint32_t count);
// Morph target weights in target order. Overrides built-in weights until
// changed or cleared by vera_actor_play.
VERA_API int vera_actor_set_weights(Vera *, uint32_t actor, const float *weights, uint32_t count);
// Root transform applied after the pose (clip or vera_actor_set_joints), as a
// row-major affine 4x4 matrix with translation in elements 3, 7 and 11 and a
// last row of 0 0 0 1. Identity by default. Normals use its linear part, so
// prefer rotation, translation and uniform scale. Does not reset history; call
// vera_actor_reset_history as well for a teleport.
VERA_API int vera_actor_set_transform(Vera *, uint32_t actor, const float *matrix4x4);
// visible=0 hides the actor from raster, shadows, motion vectors and ray
// queries from the next frame on; visible=1 (default) shows it again.
VERA_API int vera_actor_set_visible(Vera *, uint32_t actor, uint32_t visible);
// Drop temporal history (reconstruction, sparse reuse and ReSTIR) on the next
// frame, e.g. after a teleport or an abrupt pose cut, and rebuild the actor
// acceleration structures instead of refitting them. History is shared, so this
// resets it for the whole frame, not only this actor.
VERA_API int vera_actor_reset_history(Vera *, uint32_t actor);
VERA_API void vera_destroy(Vera *);
VERA_API const char *vera_error(void); // thread local
VERA_API VeraBackend vera_backend(Vera *);
VERA_API VeraFullRateGI vera_full_rate_gi(Vera *);
// Copies up to 65535 lights. Replace between frames to invalidate lighting and color history.
// Needs VERA_POINT_LIGHTS at creation, on a pack or a "voxels" world.
VERA_API int vera_set_point_lights(Vera *, const VeraPointLight *, uint32_t count);
// Environment of a VERA_POINT_LIGHTS renderer. enabled=0 is night: a faint moon and a
// dim sky, so the point lights dominate. enabled=1 keeps the full sun and sky and adds
// the point lights to them. Packs start at night and voxel worlds in daylight. Switch
// between frames; it invalidates lighting and color history like a new light list.
VERA_API int vera_set_daylight(Vera *, uint32_t enabled);
// The pose a pack's route or a voxel world's orbit uses at frame.seconds when
// manual_camera is 0, with the fixed 68 degree lens. Stage scenes use vera_camera.
VERA_API int vera_route_camera(Vera *, float seconds, VeraCamera *);
// Toggle between the two prebuilt estimators on a VERA_RESTIR_DI renderer.
VERA_API int vera_set_restir_di(Vera *, uint32_t enabled);
// Per-effect RT quality tiers for [shadow, reflection, AO, GI] (0=Off, 1=Low, 2=Medium default, 3=High).
VERA_API int vera_set_rt_quality(Vera *, const uint32_t quality[4]);
VERA_API void vera_rt_quality(const Vera *, uint32_t quality[4]);
VERA_API uint32_t vera_validation_errors(Vera *);
VERA_API int vera_render(Vera *, const VeraFrame *, VeraTicket *);
// Optional input-sized RGBA16F or RGBA32F sampled view in SHADER_READ_ONLY_OPTIMAL.
// XY = previous minus current unjittered UV, Z = previous Vulkan depth, W = 1 on
// moving surfaces, 0 for camera reprojection, negative for newly visible surfaces.
// Synchronize before compute (wait_binary is honored) and retain until ticket completion.
VERA_API int vera_render_with_motion(Vera *, const VeraFrame *, VkImageView motion, VeraTicket *);
VERA_API int vera_wait(Vera *, uint64_t value, VeraMetrics *);
// Reads the captured frame into width*height 32-bit words. Call before its slot is reused.
VERA_API int vera_read(Vera *, uint64_t value, uint32_t *pixels, float *depth, uint64_t count);
VERA_API int vera_stream_control(Vera *, uint32_t paused, uint32_t evict);

// Custom procedural voxel generator for "voxels" scenes.
// Callbacks may be invoked concurrently from multiple Vera worker threads and
// must be thread-safe for the lifetime of the installed generator.
typedef struct VeraVoxelColumn {
    float height;          // terrain surface elevation in meters
    float water_level;     // water surface elevation in meters (e.g. -2.25f, or -1e6f for dry)
    float slope;           // approximate terrain slope (rise/run)
    float tree_density;    // 0..1 optional foliage density hint
    uint16_t surface_mat;  // Vera voxel palette index (0..23) for top layer
    uint16_t sub_mat;      // Vera voxel palette index for shallow subsurface
    uint16_t rock_mat;     // Vera voxel palette index for deep bedrock
    uint16_t water_mat;    // Vera voxel palette index for water (0 defaults to 20)
} VeraVoxelColumn;

typedef void (*VeraVoxelEvalColumn)(void *user_data, float x, float z, VeraVoxelColumn *out);

// Optional 3D voxel evaluator for caves, overhangs, arches, and procedural foliage.
// Returns 0 for air, or (palette_index + 1) for a solid voxel (e.g. 1 => material 0, 21 => water).
// If NULL, Vera synthesizes solid terrain + water layering directly from VeraVoxelColumn.
typedef uint8_t (*VeraVoxelEvalVoxel)(void *user_data, float x, float y, float z,
                                      const VeraVoxelColumn *col, float voxel_size, uint32_t lod);

typedef struct VeraVoxelGenerator {
    void *user_data;
    VeraVoxelEvalColumn eval_column; // required when non-NULL generator is installed
    VeraVoxelEvalVoxel eval_voxel;   // optional (NULL = column height + water layering)
    float default_water_level;       // global water plane for horizon/min-height hints
    uint64_t generation;             // optional caller-supplied version tag
} VeraVoxelGenerator;

// Install or clear (gen == NULL) a custom procedural voxel generator on a "voxels" scene.
// Drains any in-flight voxel worker threads before swapping so previous user_data can be
// safely released immediately after this call returns. Rebuilds the clipmap & 32.5 km
// horizon around the camera on the next rendered frame.
VERA_API int vera_set_voxel_generator(Vera *, const VeraVoxelGenerator *gen);

// Request an immediate full rebuild of the voxel clipmap and 32.5 km horizon around the
// current camera on the next rendered frame.
VERA_API int vera_rebuild_voxel_world(Vera *);

#define VERA_VOXEL_PALETTE_SIZE 24u

typedef struct VeraVoxelMaterial {
    float base_color[3]; /* linear RGB albedo */
    float roughness;     /* [0, 1] specular roughness */
    float emissive[3];   /* linear RGB emission (already luminance-scaled) */
    float metallic;      /* [0, 1] metalness */
    uint32_t flags;      /* reserved for future material flags */
} VeraVoxelMaterial;
/* Pass NULL or count == 0 to reset to Vera's built-in 24-material palette. */
VERA_API int vera_set_voxel_palette(Vera *v, const VeraVoxelMaterial *materials, uint32_t count);
/* Returns palette count (24). If v is NULL, copies Vera's built-in default palette. */
VERA_API uint32_t vera_get_voxel_palette(Vera *v, VeraVoxelMaterial *out_materials, uint32_t max_count);
#ifdef __cplusplus
}
#endif
