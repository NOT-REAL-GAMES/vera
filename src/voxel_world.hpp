#pragma once
#include "core.hpp"
#include <glm/glm.hpp>
#include <vera/material.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace vera {
using glm::vec3;

static constexpr uint32_t VOXEL_LEVELS = 5;
static constexpr uint32_t VOXEL_GRID_X = 64;
static constexpr uint32_t VOXEL_GRID_Y = 32;
static constexpr uint32_t VOXEL_GRID_Z = 64;
static constexpr uint32_t VOXEL_LEVEL_CELLS = VOXEL_GRID_X * VOXEL_GRID_Y * VOXEL_GRID_Z;
static constexpr uint32_t VOXEL_MACRO_X = VOXEL_GRID_X / 4; // 16
static constexpr uint32_t VOXEL_MACRO_Y = VOXEL_GRID_Y / 4; // 8
static constexpr uint32_t VOXEL_MACRO_Z = VOXEL_GRID_Z / 4; // 16
static constexpr uint32_t VOXEL_MACRO_WORDS = (VOXEL_MACRO_X * VOXEL_MACRO_Y * VOXEL_MACRO_Z) / 32; // 64
static constexpr float VOXEL_BASE_SIZE = 0.125f; // 12.5 cm (8x8x8 = 512 voxels/m^3)
static constexpr uint32_t VOXEL_VISIBILITY_ID = 0x40000000u;
static constexpr uint32_t VOXEL_HORIZON_VISIBILITY_ID = 0x40000001u;
static constexpr uint32_t VOXEL_SOLID_BIT = 0x80000000u;
static constexpr uint32_t VOXEL_HORIZON_RINGS = 6;
static constexpr uint32_t VOXEL_HORIZON_SIZE = 256;
static constexpr uint32_t VOXEL_HORIZON_TEXELS = VOXEL_HORIZON_SIZE * VOXEL_HORIZON_SIZE;
static constexpr uint32_t VOXEL_HORIZON_MIPS = 6; // mips 1..6: 128, 64, 32, 16, 8, 4
static constexpr uint32_t VOXEL_HORIZON_MIP_CELLS = 16384 + 4096 + 1024 + 256 + 64 + 16; // 21840

struct VoxelBrick {
    uint32_t occ[16]{};   // 512-bit 8x8x8 occupancy: bit = (y<<6)|(z<<3)|x
    uint32_t mip4[2]{};   //  64-bit 4x4x4 occupancy: bit = ((y>>1)<<4)|((z>>1)<<2)|(x>>1)
    uint32_t flags = 0;   // bits 0..7: mip2, bits 8..9: matMode (0=uniform,1=2bit,2=8bit), bits 16..31: uniformMat
    uint32_t matOffset = 0;
};
static_assert(sizeof(VoxelBrick) == 80);

struct VoxelLevelInfo {
    int32_t originBrick[3]{};
    float brickSize = 1.0f;
    float voxelSize = 0.125f;
    float invBrickSize = 1.0f;
    uint32_t dirOffset = 0;
    uint32_t pad = 0;
    float originRel[3]{};
    float pad2 = 0.0f;
};
static_assert(sizeof(VoxelLevelInfo) == 48);

struct VoxelHorizonRing {
    int32_t originCell[2]{};
    float cellSize = 8.0f;
    float invCellSize = 0.125f;
    float halfExtent = 1016.0f;
    uint32_t baseOffset = 0;
    uint32_t mipOffset = 0;
    uint32_t pad = 0;
    float originRelXZ[2]{};
    float pad2[2]{};
};
static_assert(sizeof(VoxelHorizonRing) == 48);

struct VoxelUniforms {
    VoxelLevelInfo levels[VOXEL_LEVELS]{};
    float pixelAngle = 0.001f;
    float lodScale = 1.0f;
    float farPlane = 1200.0f;
    uint32_t numLevels = VOXEL_LEVELS;
    uint32_t macroOcc[VOXEL_LEVELS * VOXEL_MACRO_WORDS]{};
    VoxelHorizonRing horizonRings[VOXEL_HORIZON_RINGS]{};
    float horizonMaxDist = 32500.0f;
    float horizonMaxHeight = 160.0f;
    float horizonWaterLevel = -2.25f;
    uint32_t horizonEnabled = 1u;
    float originMod[3]{}; // camera origin mod 256 for world-locked UVs
    float originY = 0.0f; // camera origin world Y for heightfield/haze
    float lightShift[3]{}; // camera origin relative to the point-light grid anchor
    float pad3 = 0.0f;
};
static_assert(sizeof(VoxelUniforms) == 1872);

struct VoxelMaterial {
    float baseRough[4]{}; // rgb = linear base color, a = roughness
    float emitMetal[4]{}; // rgb = linear emission * luminance, a = metalness
};
static_assert(sizeof(VoxelMaterial) == 32);

struct VoxelHitCPU {
    bool hit = false;
    float distance = -1.0f;
    uint32_t face = 0;     // 0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z
    uint32_t material = 0; // < 0x8000
    uint32_t lod = 0;
    vec3 position{};
};

struct VoxelStats {
    uint64_t seed = 0;
    uint32_t totalBricks = 0;
    uint32_t solidBricks = 0;
    uint32_t uniformBricks = 0;
    uint32_t palette2Bricks = 0;
    uint32_t palette8Bricks = 0;
    uint32_t levelBricks[VOXEL_LEVELS]{};
    uint64_t vramBytes = 0;
    uint64_t horizonVramBytes = 0;
    double generateMs = 0.0;
    double horizonGenMs = 0.0;
};

struct VoxelWorldData {
    VoxelUniforms uniforms{};
    std::vector<uint32_t> directory;      // VOXEL_LEVELS * VOXEL_LEVEL_CELLS
    std::vector<VoxelBrick> bricks;       // 0-indexed, dir entry stores (index + 1)
    std::vector<uint32_t> matData;        // 2-bit / 8-bit brick material payloads
    std::vector<VoxelMaterial> palette;   // compact secondary shading palette
    std::vector<assets::Material> openpbr; // full OpenPBR materials for binding 0
    std::vector<uint32_t> horizonBase;    // VOXEL_HORIZON_RINGS * 256 * 256 packed height+mat
    std::vector<float> horizonMips;       // VOXEL_HORIZON_RINGS * 21840 max-height mips 1..6
    vec3 defaultEye{0.0f, 14.0f, 26.0f};
    vec3 defaultTarget{0.0f, 6.0f, -8.0f};
    VoxelStats stats{};
};

// Returns true if scene string selects the procedural voxel world ("voxels" or "voxels:<seed>").
bool isVoxelScene(const char *scene) noexcept;
uint64_t parseVoxelSeed(const char *scene) noexcept;

// Build standard 24-material biome OpenPBR + compact palette.
void buildVoxelPalette(std::vector<assets::Material> &openpbr, std::vector<VoxelMaterial> &palette);

// Pack an 8x8x8 brick (occMask[512] and matIds[512]) into VoxelBrick + matData.
// Returns directory entry (0 if empty, VOXEL_SOLID_BIT|mat if solid uniform, else brickIdx+1).
uint32_t packVoxelBrick(const uint8_t occ[512], const uint16_t mats[512],
                        std::vector<VoxelBrick> &bricks, std::vector<uint32_t> &matData,
                        VoxelStats *stats = nullptr);

// Recompute macro occupancy bits in data.uniforms.macroOcc from data.directory.
void rebuildVoxelMacroOccupancy(VoxelWorldData &data);

// Generate a randomized decimeter-scale procedural voxel terrain across 5 LOD levels.
VoxelWorldData generateProceduralVoxelWorld(uint64_t seed);
// Generate a procedural voxel world freshly centered around an arbitrary world position.
VoxelWorldData generateProceduralVoxelWorldAt(uint64_t seed, vec3 center);

// Generate a deterministic multi-brick, multi-LOD test scene covering all brick encodings.
VoxelWorldData buildTestVoxelWorld();

// CPU reference DDA matching shaders/voxel_trace.slang exactly.
VoxelHitCPU voxelTraceCPU(const VoxelWorldData &world, vec3 origin, vec3 dir,
                          float tMin, float tMax, float coneSpread, bool visibilityOnly = false);

vec3 voxelFaceNormalCPU(uint32_t face) noexcept;

// Sample the CPU distant horizon heightfield at world (x, z) using the finest covering ring.
bool sampleVoxelHorizonCPU(const VoxelWorldData &world, float x, float z, float &outHeight, uint16_t &outMat) noexcept;

struct VoxelStreamStats {
    uint64_t slabsCompleted = 0;
    uint64_t horizonStripsCompleted = 0;
    uint64_t teleports = 0;
    uint64_t stagedBytesTotal = 0;
    uint32_t brickCapacity = 0;
    uint32_t brickWatermark = 0;
    uint32_t activeBricks = 0;
    uint32_t freeBricks = 0;
    uint32_t retiredBricks = 0;
    uint32_t matCapacity = 0;
    uint32_t matWatermark = 0;
    uint32_t freeMat34 = 0;
    uint32_t freeMat128 = 0;
    uint32_t retiredMat34 = 0;
    uint32_t retiredMat128 = 0;
    uint32_t poolOverflows = 0;
};

struct VoxelStreamState;

// GPU-resident voxel world buffers with live toroidal clipmap streaming.
struct VoxelWorldGPU {
    VoxelWorldData cpu;
    Buffer directoryBuf;
    Buffer brickBuf;
    Buffer matDataBuf;
    Buffer paletteBuf;
    Buffer openpbrBuf;
    Buffer horizonBaseBuf;
    Buffer horizonMipBuf;
    Buffer uniformBuf[VERA_IN_FLIGHT];
    Buffer paletteStagingBuf[VERA_IN_FLIGHT];
    bool paletteDirty = false;
    uint64_t vramBytes = 0;
    std::unique_ptr<VoxelStreamState> stream;

    VoxelWorldGPU();
    ~VoxelWorldGPU();
    VoxelWorldGPU(const VoxelWorldGPU &) = delete;
    VoxelWorldGPU &operator=(const VoxelWorldGPU &) = delete;

    void init(Context &ctx, VoxelWorldData &&data);
    // Advance live toroidal clipmap & horizon ring streaming around camera position eye,
    // recording any GPU staging uploads + pipeline barriers onto cmd for frame slot.
    // Returns true if any GPU copies were recorded.
    bool updateStreaming(Context &ctx, VkCommandBuffer cmd, uint32_t slot, glm::dvec3 eye, bool cameraCut);
    void updateUniforms(uint32_t slot, float pixelAngle, float lodScale, float farPlane,
                        glm::dvec3 cameraOrigin = glm::dvec3(0.0),
                        bool prepassEnabled = false, bool horizonEnabled = true,
                        uint32_t lodFadeFlags = 1u);
    bool setGenerator(const VeraVoxelGenerator *gen);
    void requestRebuild();
    void setPalette(const VeraVoxelMaterial *materials, uint32_t count);
    uint32_t getPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) const noexcept;
    static uint32_t getDefaultPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) noexcept;
    bool uploadPaletteIfDirty(VkCommandBuffer cmd, uint32_t slot);
    VoxelStreamStats streamStats() const;
};

} // namespace vera
