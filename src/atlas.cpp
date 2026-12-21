#include "atlas.hpp"
#include "core.hpp"
#include "fsShadow.hpp"
#include "vsAtlas.hpp"

#include <vera/assets.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/vec4.hpp>
#include <limits>

namespace vera {
namespace {
// Each row of the atlas holds the six cube faces of one procedural light.
// Table entries contain its actual world position. Reused slots therefore
// never cast shadows for a previous light with the same table index.
constexpr unsigned rows = 8, lamps = 2 * rows, faces = 6, side = 128;
constexpr VkExtent2D extent{faces * side, lamps *side};
constexpr float znear = .08f, zfar = 9.5f;
constexpr glm::vec3 directions[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
constexpr glm::vec3 up[] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
using Table = std::array<glm::vec4, lamps>;
static_assert(sizeof(Table) == lamps * 16);

constexpr std::size_t indicesPerLeaf = 3 * 64;
constexpr std::size_t fanout = 8;
} // namespace

// Each face points along a world axis. Test the five independent frustum
// bounds conservatively using the node's farthest corner. Taking the union of
// child boxes can only enlarge the range passing this test.
bool AtlasClusters::Node::visible(glm::vec3 eye, unsigned face) const {
    const auto a = lo - eye, b = hi - eye;
    int axis = int(face >> 1);
    float near = (face & 1) ? -b[axis] : a[axis];
    float far = (face & 1) ? -a[axis] : b[axis];
    if (far < znear || near > zfar)
        return false;
    far = std::min(zfar, far);
    int u = (axis + 1) % 3, v = (axis + 2) % 3;
    return a[u] <= far && b[u] >= -far && a[v] <= far && b[v] >= -far;
}

AtlasClusters::AtlasClusters(const assets::Scene &scene, std::span<const std::uint32_t> uploadedIndices) {
    if (uploadedIndices.empty())
        uploadedIndices = scene.indices;
    const auto size = uploadedIndices.size();
    require(size <= UINT32_MAX && size % 3 == 0, "Invalid shadow triangle list");
    if (size == 0)
        return;
    const std::size_t leaves = 1 + (size - 1) / indicesPerLeaf;
    std::size_t capacity = leaves, span = 1;
    for (auto n = leaves; n > 1;) {
        n = 1 + (n - 1) / fanout;
        capacity += n;
        span *= fanout;
    }
    nodes_.reserve(capacity);
    // Emit a preorder traversal with skip links. Consecutive tiles of a
    // distant district can then be rejected in groups.
    auto build = [&](auto &self, std::size_t begin, std::size_t end, std::size_t width) -> void {
        const auto index = nodes_.size();
        constexpr float limit = std::numeric_limits<float>::max();
        const auto first = begin * indicesPerLeaf;
        const auto stop = std::min(end * indicesPerLeaf, size);
        Node node{glm::vec3(limit), glm::vec3(-limit), std::uint32_t(first), std::uint32_t(stop - first),
                  std::uint32_t(index + 1)};
        if (end == begin + 1) {
            for (std::size_t i = first; i < stop; ++i) {
                const auto id = uploadedIndices[i];
                require(id < scene.vertices.size(), "Missing shadow vertex");
                const auto *p = scene.vertices[id].position;
                glm::vec3 v(p[0], p[1], p[2]);
                node.lo = glm::min(node.lo, v);
                node.hi = glm::max(node.hi, v);
            }
            nodes_.push_back(node);
            return;
        }
        nodes_.emplace_back();
        do {
            width /= fanout;
        } while (width >= end - begin);
        for (auto i = begin; i < end; i += width) {
            const auto child = nodes_.size();
            self(self, i, std::min(i + width, end), width);
            node.lo = glm::min(node.lo, nodes_[child].lo);
            node.hi = glm::max(node.hi, nodes_[child].hi);
        }
        node.next = std::uint32_t(nodes_.size());
        nodes_[index] = node;
    };
    build(build, 0, leaves, span);
}

template <class Classify>
void AtlasClusters::traverse(VkCommandBuffer cmd, const Classify &classify, std::uint32_t begin,
                             std::uint32_t end) const {
    std::uint32_t start = 0, total = 0;
    for (std::size_t i = 0; i < nodes_.size();) {
        const auto &node = nodes_[i++];
        const auto action = classify(node);
        if (action == Action::Descend)
            continue;
        i = node.next;
        if (action == Action::Skip)
            continue;
        // Both limits are multiples of three, so a clipped node keeps whole triangles.
        const auto first = std::max(node.first, begin);
        const auto last = std::min(node.first + node.count, end);
        if (first >= last)
            continue;
        // Merge adjacent ranges even across visible group boundaries.
        if (total && start + total != first) {
            vkCmdDrawIndexed(cmd, total, 1, start, 0, 0);
            total = 0;
        }
        if (!total)
            start = first;
        total += last - first;
    }
    if (total)
        vkCmdDrawIndexed(cmd, total, 1, start, 0, 0);
}

void AtlasClusters::draw(VkCommandBuffer cmd, glm::vec3 origin, unsigned face) const {
    traverse(cmd, [&](const Node &node) {
        if (!node.visible(origin, face))
            return Action::Skip;
        return node.count <= indicesPerLeaf ? Action::Draw : Action::Descend;
    });
}

void AtlasClusters::drawFrustum(VkCommandBuffer cmd, const glm::mat4 &vp, std::uint32_t begin,
                                std::uint32_t end) const {
    // Clip inequalities in Vulkan are -w <= x,y <= w and 0 <= z <= w.
    // Derive rounding tolerance before subtracting rows. In particular, the
    // far plane w-z can be tiny compared with its two input coordinates.
    struct Plane {
        glm::vec4 coefficients, tolerance;
        glm::vec3 absolute;
    };
    const auto plane = [](glm::vec4 a, glm::vec4 b) -> Plane {
        return {a + b, 1.e-6f * (glm::abs(a) + glm::abs(b)), glm::abs(glm::vec3(a + b))};
    };
    const auto r = glm::transpose(vp);
    const Plane planes[] = {plane(r[3], r[0]),  plane(r[3], -r[0]),        plane(r[3], r[1]),
                            plane(r[3], -r[1]), plane(r[2], glm::vec4(0)), plane(r[3], -r[2])};
    const auto classify = [&](const Node &node) {
        // Work at double the center and half-extent to avoid scaling per box.
        const glm::vec4 center(node.lo + node.hi, 2.f);
        const glm::vec3 extent = node.hi - node.lo;
        const glm::vec4 magnitude = glm::abs(center) + glm::vec4(extent, 0.f);
        bool inside = true;
        for (const auto &p : planes) {
            const float distance = glm::dot(p.coefficients, center);
            const float radius = glm::dot(p.absolute, extent);
            const float slack = 1.e-6f + glm::dot(p.tolerance, magnitude);
            if (distance + radius < -slack)
                return Action::Skip;
            inside &= distance - radius >= slack;
        }
        // Submit fully enclosed groups in one range. Stop at 512 triangles
        // for boundary groups and let raster clipping handle the remainder.
        return inside || node.count <= indicesPerLeaf * fanout ? Action::Draw : Action::Descend;
    };
    traverse(cmd, classify, begin, end);
}

struct Atlas::Impl {
    Context &ctx;
    VkPipelineLayout layout;
    Pipeline pipeline;
    Image image;
    Handle<VkSampler, vkDestroySampler> sampler;
    Buffer tableBuffers[VERA_IN_FLIGHT];
    VkDescriptorSet prepared[VERA_IN_FLIGHT]{};
    Table table{};
    std::uint64_t revision{};
    bool ready{};
    std::uint32_t refreshed{};

    Impl(Context &context, VkPipelineLayout pipelineLayout) : ctx(context), layout(pipelineLayout) {
        VkVertexInputBindingDescription binding{0, sizeof(assets::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(assets::Vertex, position)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(assets::Vertex, uv)},
            {3, 0, VK_FORMAT_R32_UINT, offsetof(assets::Vertex, material)}};
        VkPipelineVertexInputStateCreateInfo vertex{};
        vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertex.vertexBindingDescriptionCount = 1;
        vertex.pVertexBindingDescriptions = &binding;
        vertex.vertexAttributeDescriptionCount = 3;
        vertex.pVertexAttributeDescriptions = attrs;
        graphics(ctx, pipeline, layout, VK_FORMAT_UNDEFINED, {spv::vsAtlas, "vsAtlas"},
                 {spv::fsShadow, "fsShadow"}, false, &vertex);
        image.init(ctx, extent, depthFormat,
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        VkSamplerCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK(vkCreateSampler(ctx.device, &info, nullptr, sampler.put(ctx.device)));
        for (auto &buffer : tableBuffers)
            buffer.init(ctx, sizeof(Table), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    }

    void updateDescriptors(std::uint32_t slot, VkDescriptorSet set) {
        auto &dst = tableBuffers[slot];
        VkDescriptorImageInfo texture{sampler, image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo uniform{dst.buffer, 0, sizeof(Table)};
        VkWriteDescriptorSet writes[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = 10 + i;
            writes[i].descriptorCount = 1;
        }
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo = &texture;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo = &uniform;
        vkUpdateDescriptorSets(ctx.device, 2, writes, 0, nullptr);
    }

    void drawFace(VkCommandBuffer cmd, unsigned slot, unsigned face, const AtlasClusters &clusters) const {
        const glm::vec3 origin(table[slot]);
        const auto projection = glm::perspectiveRH_ZO(1.57079632679f, 1.0f, znear, zfar);
        const auto vp = projection * glm::lookAtRH(origin, origin + directions[face], up[face]);
        VkRect2D rect{{std::int32_t(face * side), std::int32_t(slot * side)}, {side, side}};
        VkViewport vpRect{float(rect.offset.x), float(rect.offset.y), float(side), float(side), 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &vpRect);
        vkCmdSetScissor(cmd, 0, 1, &rect);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(vp), &vp);
        clusters.draw(cmd, origin, face);
    }
};

Atlas::Atlas(Context &c, VkPipelineLayout layout) : impl_(std::make_unique<Impl>(c, layout)) {}
Atlas::~Atlas() = default;
std::uint32_t Atlas::refreshedPages() const { return impl_->refreshed; }

void Atlas::bind(std::uint32_t slot, VkDescriptorSet set) {
    require(slot < VERA_IN_FLIGHT, "atlas frame slot out of range");
    impl_->updateDescriptors(slot, set);
    impl_->prepared[slot] = set;
}

void Atlas::record(VkCommandBuffer cmd, std::uint32_t slot, VkDescriptorSet set, VkBuffer vertices,
                   VkBuffer indices, const assets::Scene &scene, glm::vec3 eye, glm::vec3 forward,
                   const AtlasClusters &clusters, bool enabled) {
    auto &state = *impl_;
    require(slot < VERA_IN_FLIGHT, "atlas frame slot out of range");
    const bool invalidate = !state.ready || state.revision != scene.revision;
    state.revision = scene.revision;
    state.refreshed = 0;
    std::array<bool, lamps> dirty{};
    // Hash the two lights in each six-metre street segment into a ring.
    // Bias the requested window toward the view, retaining rows behind us.
    const int begin = int(std::floor(std::clamp(eye.z / 6.f + 2.f * forward.z, -1e7f, 1e7f))) - 3;
    for (int row = begin; enabled && row < begin + int(rows); ++row) {
        for (unsigned i = 0; i < 2; ++i) {
            const unsigned page = 2 * (unsigned(row) % rows) + i;
            glm::vec4 light(i ? 4.f : -4.f, 3.f, float(row) * 6.f, 1.f);
            if (invalidate || state.table[page] != light) {
                dirty[page] = true;
                state.table[page] = light;
                state.refreshed += faces;
            }
        }
    }
    // Standalone users can record directly. When a deformation pass has
    // already bound this set, rewriting descriptors invalidates its commands.
    if (state.prepared[slot] != set)
        state.updateDescriptors(slot, set);
    state.prepared[slot] = VK_NULL_HANDLE;
    std::memcpy(state.tableBuffers[slot].mapped, state.table.data(), sizeof(Table));
    // A daylight-only scene still needs a valid, initialized sampled image.
    if (!state.refreshed && state.ready)
        return;
    auto &image = state.image;
    image.barrier(cmd, state.ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = image.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = invalidate ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1, 0};
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea.extent = extent;
    info.layerCount = 1;
    info.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &info);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, state.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, state.layout, 0, 1, &set, 0, nullptr);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &offset);
    vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT32);
    for (unsigned page = 0; page < lamps; ++page)
        if (dirty[page]) {
            if (!invalidate) {
                VkClearAttachment clear{};
                clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                clear.clearValue.depthStencil = {1, 0};
                VkClearRect rect{{{0, std::int32_t(page * side)}, {extent.width, side}}, 0, 1};
                vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
            }
            for (unsigned face = 0; face < faces; ++face)
                state.drawFace(cmd, page, face, clusters);
        }
    vkCmdEndRendering(cmd);
    image.barrier(cmd, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    state.ready = true;
}
} // namespace vera
