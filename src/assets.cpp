#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vera/assets.hpp>
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <future>
#include <span>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef VERA_ASSET_ZLIB
#include <zlib.h>
#endif

namespace vera::assets {
namespace {
using U = std::uint32_t;
using Size = std::uint64_t;
using Point = std::array<float, 3>;
struct Block {
    Size offset;
    U disk, raw;
};
struct Tile {
    Point center;
    float radius;
    Block level[3];
};
struct Counts {
    U v{}, i{}, m{}, t{};
    Size bytes() const {
        return Size(v) * sizeof(Vertex) + Size(i) * 4 + Size(m) * sizeof(Material) + Size(t) * 4;
    }
};
struct ActorEntry {
    float bindCenter[3], bindRadius;
    float animatedCenter[3], animatedRadius;
    Block blocks[5];
    std::uint64_t reserved0;
    std::uint32_t reserved1, reserved2;
};
struct Header {
    Size coarse{}, headerSize{}, actorOffset{};
    U actorCount{}, version{};
};
static_assert(sizeof(Tile) == 64 && sizeof(Counts) == 16 && sizeof(ActorEntry) == 128 &&
              std::endian::native == std::endian::little);

void require(bool valid, const char *what) {
    if (!valid)
        throw std::runtime_error(what);
}
Counts counts(const Scene &s) {
    return {U(s.vertices.size()), U(s.indices.size()), U(s.materials.size()), U(s.texels.size())};
}
struct Slice {
    Counts begin, count;
    U lod{};
};
struct Batch {
    std::shared_ptr<Scene> scene = std::make_shared<Scene>();
    std::vector<Slice> slices;
    Size bytes() const { return counts(*scene).bytes(); }
};
// Append one tile. All offsets are local to the source snapshot, so reusing
// a clean tile never requires touching the disk or the decompressor.
template <bool cached = false> void append(Batch &dst, const Scene &src, const Slice &slice) {
    auto &s = *dst.scene;
    auto a = slice.begin, n = slice.count, b = counts(s);
    require(Size(b.v) + n.v <= UINT32_MAX && Size(b.i) + n.i <= UINT32_MAX && Size(b.m) + n.m <= UINT32_MAX &&
                Size(b.t) + n.t <= UINT32_MAX,
            "Scene exceeds 32-bit addressing");
    dst.slices.push_back({b, n, slice.lod});
    // Stable offsets mean the validated ranges can be copied verbatim.
    if (cached && a.v == b.v && a.m == b.m && a.t == b.t) {
        s.vertices.insert(s.vertices.end(), src.vertices.begin() + a.v, src.vertices.begin() + a.v + n.v);
        s.indices.insert(s.indices.end(), src.indices.begin() + a.i, src.indices.begin() + a.i + n.i);
        s.materials.insert(s.materials.end(), src.materials.begin() + a.m, src.materials.begin() + a.m + n.m);
        s.texels.insert(s.texels.end(), src.texels.begin() + a.t, src.texels.begin() + a.t + n.t);
        return;
    }
    for (U k = 0; k < n.v; ++k) {
        Vertex v = src.vertices[a.v + k];
        require(v.material - a.m < n.m, "Invalid material index");
        v.material = b.m + (v.material - a.m);
        s.vertices.push_back(v);
    }
    for (U k = 0; k < n.i; ++k) {
        auto local = src.indices[a.i + k] - a.v;
        require(local < n.v, "Invalid vertex index");
        s.indices.push_back(b.v + local);
        if (k % 3)
            require(s.vertices[b.v + local].material == s.vertices[s.indices[b.i + k - 1]].material,
                    "Triangle has inconsistent materials");
    }
    for (U k = 0; k < n.m; ++k) {
        auto m = src.materials[a.m + k];
        auto integer = [&](int slot) {
            float f = m.values[slot];
            require(f >= 0 && f < 4294967296.f && std::trunc(f) == f, "Invalid texture metadata");
            return U(f);
        };
        U w = integer(Material::texture_width), h = integer(Material::texture_height);
        const bool detail = m.values[Material::graph_block] == -1.f;
        if (w || h || detail) {
            U off = integer(Material::texel_offset) - a.t;
            require(w && h && off <= n.t && Size(w) * h <= (n.t - off) / (detail ? 2u : 1u),
                    "Invalid texture range");
            m.values[Material::texel_offset] = float(b.t + off);
            require(double(m.values[Material::texel_offset]) == double(b.t + off),
                    "Unrepresentable texel offset");
        }
        if (auto block = detail ? 0u : integer(Material::graph_block)) {
            // Live instruction records are in a 1 KiB aligned texel block.
            Size offset = Size(block - 1) * 256;
            require(offset >= a.t && offset + 256 <= Size(a.t) + n.t && !(b.t % 256), "Invalid graph block");
            auto instructions = src.texels[offset];
            require(instructions <= 16, "Oversize MaterialX program");
            for (U pc = 0; pc < instructions; ++pc) {
                auto *words = &src.texels[offset + 1 + pc * 4];
                U op = words[0];
                if (op == 0) {
                    for (unsigned k = 1; k <= 3; k++)
                        require(std::isfinite(std::bit_cast<float>(words[k])), "Invalid graph constant");
                } else if (op > 3 && op != 17) {
                    auto count = op == 18 || op == 19 ? 3u : op <= 10 ? 2u : 1u;
                    for (unsigned k = 1; k <= count; k++)
                        require(words[k] < pc, "Invalid graph input");
                }
            }
            m.values[Material::graph_block] = float(1 + (offset - a.t + b.t) / 256);
        }
        s.materials.push_back(m);
    }
    s.texels.insert(s.texels.end(), src.texels.begin() + a.t, src.texels.begin() + a.t + n.t);
}

float distance(const Point &a, const Point &b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
void readExact(std::ifstream &in, void *dst, Size n) {
    require(bool(in.read(static_cast<char *>(dst), std::streamsize(n))), "Truncated asset pack");
}

Size length(std::ifstream &in) {
    in.seekg(0, std::ios::end);
    const Size len = Size(in.tellg());
    in.seekg(0);
    return len;
}

#ifdef __linux__
// Interleaved coarse pages can be separated by tens of MiB. Use the same
// descriptor for the directory and all pages, with no buffered overread.
struct RandomInput {
    int fd;
    Size offset = 0;
    explicit RandomInput(const std::filesystem::path &path) : fd(open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        require(fd >= 0, "Cannot open Vera asset pack");
    }
    ~RandomInput() { close(fd); }
    RandomInput(const RandomInput &) = delete;
    void readAt(Size pos, void *dst, Size bytes) const {
        auto *out = static_cast<char *>(dst);
        while (bytes) {
            const auto n = pread(fd, out, bytes, off_t(pos));
            if (n < 0 && errno == EINTR)
                continue;
            require(n > 0, "Failed to read asset page");
            bytes -= Size(n);
            pos += Size(n);
            out += n;
        }
    }
};
Size length(const RandomInput &in) {
    struct stat s{};
    require(fstat(in.fd, &s) == 0 && s.st_size >= 0, "Cannot stat Vera asset pack");
    return Size(s.st_size);
}
void readExact(RandomInput &in, void *dst, Size n) {
    in.readAt(in.offset, dst, n);
    in.offset += n;
}
void readExact(std::span<const char> &in, void *dst, Size n) {
    require(n <= in.size(), "Truncated coarse page");
    std::memcpy(dst, in.data(), n);
    in = in.subspan(n);
}
#endif

void setPosition(std::ifstream &in, Size pos) {
    in.clear();
    in.seekg(std::streamoff(pos));
}
#ifdef __linux__
void setPosition(RandomInput &in, Size pos) { in.offset = pos; }
#endif

std::vector<char> readBlock(auto &in, const Block &b) {
    require(b.raw >= 1 && b.raw <= (512u << 20) && b.disk && b.disk <= b.raw, "Invalid actor block");
    std::vector<char> raw;
    if (b.disk == b.raw) {
        raw.resize(b.raw);
        readExact(in, raw.data(), b.raw);
        return raw;
    }
#ifdef VERA_ASSET_ZLIB
    std::vector<unsigned char> packed(b.disk);
    readExact(in, packed.data(), b.disk);
    raw.resize(b.raw);
    uLongf len = b.raw;
    require(uncompress(reinterpret_cast<Bytef *>(raw.data()), &len, packed.data(), b.disk) == Z_OK &&
                len == b.raw,
            "Actor block decompression failed");
    return raw;
#else
    throw std::runtime_error("Compressed pack requires zlib. Repack with --raw");
#endif
}

void parseGeometry(const std::vector<char> &raw, Actor &actor) {
    require(raw.size() >= sizeof(Counts), "Invalid actor geometry");
    Counts c{};
    std::memcpy(&c, raw.data(), sizeof(c));
    require(c.v && c.i && c.m && c.i % 3 == 0 && c.bytes() + sizeof(c) == raw.size(),
            "Invalid actor geometry counts");
    const char *p = raw.data() + sizeof(c);
    auto take = [&](auto &vec, U n) {
        vec.resize(n);
        if (n)
            std::memcpy(vec.data(), p, Size(n) * sizeof(vec[0]));
        p += Size(n) * sizeof(vec[0]);
    };
    take(actor.vertices, c.v);
    take(actor.indices, c.i);
    take(actor.materials, c.m);
    take(actor.texels, c.t);
    for (const auto &v : actor.vertices)
        require(v.material < c.m, "Invalid actor material index");
    for (U k = 0; k < c.i; ++k) {
        require(actor.indices[k] < c.v, "Invalid actor vertex index");
        if (k % 3)
            require(actor.vertices[actor.indices[k]].material ==
                        actor.vertices[actor.indices[k - 1]].material,
                    "Actor triangle has inconsistent materials");
    }
    for (const auto &m : actor.materials) {
        for (float f : m.values)
            require(std::isfinite(f), "Invalid actor material value");
        U w = U(std::max(0.f, m.values[Material::texture_width]));
        U h = U(std::max(0.f, m.values[Material::texture_height]));
        if (w || h) {
            require(w && h, "Invalid actor texture size");
            float off = m.values[Material::texel_offset];
            require(off >= 0 && std::trunc(off) == off && off <= float(c.t),
                    "Invalid actor texture offset");
            require(Size(w) * h <= Size(c.t) - Size(off), "Invalid actor texture range");
        }
    }
}

void parseSkin(const std::vector<char> &raw, Actor &actor) {
    require(raw.size() >= 16, "Invalid actor skin block");
    U n{};
    std::memcpy(&n, raw.data(), 4);
    require(n == actor.vertices.size() && raw.size() == 16 + Size(n) * 16, "Invalid actor skin counts");
    actor.joints.resize(n);
    actor.weights.resize(n);
    const char *p = raw.data() + 16;
    for (U i = 0; i < n; ++i) {
        std::uint16_t j[4], w[4];
        std::memcpy(j, p, 8);
        std::memcpy(w, p + 8, 8);
        p += 16;
        float sum = 0;
        for (int k = 0; k < 4; ++k) {
            actor.joints[i][k] = j[k];
            actor.weights[i][k] = float(w[k]) / 65535.f;
            sum += actor.weights[i][k];
        }
        require(sum > 0, "Actor vertex has zero skin weight");
    }
}

void parseMorph(const std::vector<char> &raw, Actor &actor) {
    const char *p = raw.data(), *end = raw.data() + raw.size();
    auto take = [&](void *dst, Size n) {
        require(Size(end - p) >= n, "Truncated actor morph block");
        std::memcpy(dst, p, n);
        p += n;
    };
    U targets{};
    take(&targets, 4);
    require(targets <= 1024, "Too many actor morph targets");
    actor.targets.resize(targets);
    actor.default_weights.resize(targets);
    if (targets)
        take(actor.default_weights.data(), Size(targets) * 4);
    for (U t = 0; t < targets; ++t) {
        U count{};
        take(&count, 4);
        require(Size(count) * 28 <= Size(end - p), "Truncated actor morph entries");
        auto &target = actor.targets[t];
        target.vertices.resize(count);
        target.position_delta.resize(Size(count) * 3);
        target.normal_delta.resize(Size(count) * 3);
        for (U i = 0; i < count; ++i) {
            U vi{};
            float pd[3], nd[3];
            take(&vi, 4);
            take(pd, 12);
            take(nd, 12);
            require(vi < actor.vertices.size(), "Actor morph vertex out of range");
            require(std::isfinite(pd[0]) && std::isfinite(pd[1]) && std::isfinite(pd[2]) &&
                        std::isfinite(nd[0]) && std::isfinite(nd[1]) && std::isfinite(nd[2]),
                    "Non-finite actor morph delta");
            target.vertices[i] = vi;
            std::memcpy(&target.position_delta[Size(i) * 3], pd, 12);
            std::memcpy(&target.normal_delta[Size(i) * 3], nd, 12);
        }
    }
    require(p == end, "Trailing actor morph data");
}

void parseSkeleton(const std::vector<char> &raw, Actor &actor) {
    const char *p = raw.data(), *end = raw.data() + raw.size();
    auto take = [&](void *dst, Size n) {
        require(Size(end - p) >= n, "Truncated actor skeleton");
        std::memcpy(dst, p, n);
        p += n;
    };
    U nodeCount{}, jointCount{}, meshNode{}, nameLength{};
    take(&nodeCount, 4);
    take(&jointCount, 4);
    take(&meshNode, 4);
    take(&nameLength, 4);
    require(nodeCount && nodeCount <= 100000 && jointCount && jointCount <= 100000 && meshNode < nodeCount,
            "Invalid actor skeleton header");
    require(Size(nameLength) <= Size(end - p), "Invalid actor name");
    actor.name.assign(p, nameLength);
    p += nameLength;
    actor.nodes.resize(nodeCount);
    for (U i = 0; i < nodeCount; ++i) {
        std::int32_t parent{}, gltf{};
        float t[3], r[4], s[3];
        U nlen{};
        take(&parent, 4);
        take(&gltf, 4);
        take(t, 12);
        take(r, 16);
        take(s, 12);
        take(&nlen, 4);
        require(parent >= -1 && parent < std::int32_t(nodeCount), "Invalid actor node parent");
        require(gltf >= 0, "Invalid actor node glTF index");
        require(std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]) &&
                    std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) &&
                    std::isfinite(r[3]) && std::isfinite(s[0]) && std::isfinite(s[1]) &&
                    std::isfinite(s[2]),
                "Non-finite actor node transform");
        require(Size(nlen) <= Size(end - p), "Invalid actor node name");
        auto &node = actor.nodes[i];
        node.parent = parent;
        node.gltf_index = gltf;
        std::memcpy(node.translation, t, 12);
        std::memcpy(node.rotation, r, 16);
        std::memcpy(node.scale, s, 12);
        node.name.assign(p, nlen);
        p += nlen;
    }
    actor.joint_nodes.resize(jointCount);
    take(actor.joint_nodes.data(), Size(jointCount) * 4);
    for (auto j : actor.joint_nodes)
        require(j < nodeCount, "Invalid actor joint node");
    actor.inverse_bind.resize(jointCount);
    take(actor.inverse_bind.data(), Size(jointCount) * 64);
    for (const auto &m : actor.inverse_bind)
        for (float f : m)
            require(std::isfinite(f), "Non-finite actor inverse bind matrix");
    actor.mesh_node = meshNode;
    require(p == end, "Trailing actor skeleton data");
    for (const auto &j : actor.joints)
        for (int k = 0; k < 4; ++k)
            require(j[k] < jointCount, "Actor joint index out of range");
}

void parseClips(const std::vector<char> &raw, Actor &actor) {
    const char *p = raw.data(), *end = raw.data() + raw.size();
    auto take = [&](void *dst, Size n) {
        require(Size(end - p) >= n, "Truncated actor clips");
        std::memcpy(dst, p, n);
        p += n;
    };
    U clipCount{};
    take(&clipCount, 4);
    require(clipCount <= 100000, "Too many actor clips");
    actor.clips.resize(clipCount);
    for (U ci = 0; ci < clipCount; ++ci) {
        U nameLength{};
        take(&nameLength, 4);
        require(Size(nameLength) <= Size(end - p), "Invalid clip name");
        auto &clip = actor.clips[ci];
        clip.name.assign(p, nameLength);
        p += nameLength;
        U samplerCount{}, channelCount{};
        take(&samplerCount, 4);
        take(&channelCount, 4);
        require(samplerCount <= 100000 && channelCount <= 100000, "Too many clip channels");
        clip.samplers.resize(samplerCount);
        for (U si = 0; si < samplerCount; ++si) {
            U interp{}, width{}, timeCount{}, valueCount{};
            take(&interp, 4);
            take(&width, 4);
            take(&timeCount, 4);
            take(&valueCount, 4);
            require(interp <= 2 && width && timeCount && valueCount, "Invalid clip sampler");
            require(Size(timeCount) * 4 <= Size(end - p) && Size(valueCount) * 4 <= Size(end - p),
                    "Truncated clip sampler");
            auto &s = clip.samplers[si];
            s.interpolation = interp;
            s.width = width;
            s.times.resize(timeCount);
            s.values.resize(valueCount);
            take(s.times.data(), Size(timeCount) * 4);
            take(s.values.data(), Size(valueCount) * 4);
            for (U k = 0; k < timeCount; ++k)
                require(std::isfinite(s.times[k]) && (k == 0 || s.times[k] > s.times[k - 1]),
                        "Invalid clip key times");
            for (float v : s.values)
                require(std::isfinite(v), "Non-finite clip value");
            require(Size(valueCount) == Size(timeCount) * width * (interp == 2 ? 3u : 1u),
                    "Invalid clip sampler count");
        }
        clip.channels.resize(channelCount);
        for (U ch = 0; ch < channelCount; ++ch) {
            U target{}, path{}, sampler{};
            take(&target, 4);
            take(&path, 4);
            take(&sampler, 4);
            require(path <= 3 && sampler < samplerCount, "Invalid clip channel");
            const auto &s = clip.samplers[sampler];
            if (path == 3)
                require(s.width == actor.targets.size(), "Invalid weights animation width");
            else if (path == 1)
                require(s.width == 4, "Invalid rotation animation width");
            else
                require(s.width == 3, "Invalid transform animation width");
            clip.channels[ch] = {target, path, sampler};
        }
    }
    require(p == end, "Trailing actor clip data");
}

template <class Input> void loadActors(Input &in, const Header &header, Actors &actors) {
    const Size len = length(in);
    require(header.actorCount && header.actorOffset >= header.headerSize &&
                Size(header.actorCount) * sizeof(ActorEntry) <= len - header.actorOffset,
            "Invalid actor table");
    setPosition(in, header.actorOffset);
    std::vector<ActorEntry> entries(header.actorCount);
    readExact(in, entries.data(), entries.size() * sizeof(ActorEntry));
    actors.list.resize(header.actorCount);
    for (U i = 0; i < header.actorCount; ++i) {
        const auto &e = entries[i];
        auto &a = actors.list[i];
        std::memcpy(a.bind_center, e.bindCenter, 12);
        a.bind_radius = e.bindRadius;
        std::memcpy(a.animated_center, e.animatedCenter, 12);
        a.animated_radius = e.animatedRadius;
        require(std::isfinite(a.bind_radius) && a.bind_radius >= 0 && std::isfinite(a.animated_radius) &&
                    a.animated_radius >= 0 && std::isfinite(a.bind_center[0]) &&
                    std::isfinite(a.bind_center[1]) && std::isfinite(a.bind_center[2]) &&
                    std::isfinite(a.animated_center[0]) && std::isfinite(a.animated_center[1]) &&
                    std::isfinite(a.animated_center[2]),
                "Invalid actor bounds");
        std::vector<char> raw[5];
        for (int b = 0; b < 5; ++b) {
            const auto &block = e.blocks[b];
            require(block.offset >= header.headerSize && block.offset <= len && block.disk &&
                        block.disk <= len - block.offset && block.disk <= block.raw && block.raw >= 1 &&
                        block.raw <= (512u << 20),
                    "Invalid actor block");
            setPosition(in, block.offset);
            raw[b] = readBlock(in, block);
        }
        parseGeometry(raw[0], a);
        parseSkin(raw[1], a);
        parseMorph(raw[2], a);
        parseSkeleton(raw[3], a);
        parseClips(raw[4], a);
    }
}

Header directory(auto &in, std::vector<Tile> &tiles, U &districts) {
    const Size len = length(in);
    char magic[8];
    U n, version;
    readExact(in, magic, 8);
    readExact(in, &n, 4);
    readExact(in, &version, 4);
    require(!std::memcmp(magic, "VERAAS01", 8) && (version == 1 || version == 2 || version == 3) &&
                n <= 1000000 && (n || version == 3),
            "Invalid Vera asset header");
    Header header{};
    header.version = version;
    header.headerSize = version == 3 ? 32 : 16;
    require(header.headerSize + Size(n) * 64 <= len, "Invalid Vera asset header");
    if (version == 3) {
        Size actorOffset{};
        U actorCount{}, reserved{};
        readExact(in, &actorOffset, 8);
        readExact(in, &actorCount, 4);
        readExact(in, &reserved, 4);
        require(actorCount <= 100000 && actorOffset >= header.headerSize + Size(n) * 64 && actorOffset <= len &&
                    Size(actorCount) * sizeof(ActorEntry) <= len - actorOffset,
                "Invalid actor table");
        header.actorOffset = actorOffset;
        header.actorCount = actorCount;
    }
    if (version == 2) {
        require(n % 81 == 0, "Invalid profile district count");
        districts = n / 81;
    }
    tiles.resize(n);
    readExact(in, tiles.data(), Size(n) * 64);
    Size coarse = 0;
    const Size pageLimit = version == 3 ? header.actorOffset : len;
    for (const auto &t : tiles) {
        require(std::isfinite(t.radius) && t.radius >= 0 && std::isfinite(distance(t.center, {})),
                "Invalid tile bounds");
        for (const auto &b : t.level)
            require(b.offset >= header.headerSize + Size(n) * 64 && b.offset <= pageLimit && b.disk &&
                        b.disk <= pageLimit - b.offset && b.disk <= b.raw && b.raw >= 16 &&
                        b.raw <= (512u << 20),
                    "Invalid asset page");
        coarse += t.level[0].raw - 16;
    }
    header.coarse = coarse;
    return header;
}

void decode(auto &in, const Block &b, Scene &s) {
    // For raw packs read the page directly into reusable vectors. Compressed
    // packs decode into a bounded temporary before validating the counts.
    std::vector<char> raw;
    if (b.disk != b.raw) {
#ifdef VERA_ASSET_ZLIB
        raw.resize(b.raw);
        std::vector<unsigned char> packed(b.disk);
        readExact(in, packed.data(), b.disk);
        uLongf len = b.raw;
        require(uncompress(reinterpret_cast<Bytef *>(raw.data()), &len, packed.data(), b.disk) == Z_OK &&
                    len == b.raw,
                "Asset decompression failed");
#else
        throw std::runtime_error("Compressed pack requires zlib. Repack with --raw");
#endif
    }
    Size pos = 0;
    auto take = [&](void *data, Size bytes) {
        if (raw.empty())
            readExact(in, data, bytes);
        else
            std::memcpy(data, raw.data() + pos, bytes);
        pos += bytes;
    };
    Counts c;
    take(&c, sizeof(c));
    require(c.i % 3 == 0 && c.bytes() + sizeof(c) == b.raw, "Invalid asset counts");
    auto extract = [&](auto &vec, U n) {
        vec.resize(n);
        if (n)
            take(vec.data(), Size(n) * sizeof(vec[0]));
    };
    extract(s.vertices, c.v);
    extract(s.indices, c.i);
    extract(s.materials, c.m);
    extract(s.texels, c.t);
}
} // namespace

void appendScene(const std::shared_ptr<Scene> &dst, const Scene &src) {
    require(dst && dst.get() != &src, "Invalid scene append");
    // Graph instructions address whole 1 KiB blocks even after relocation.
    dst->texels.resize((dst->texels.size() + 255) & ~size_t(255));
    Batch out{dst, {}};
    append(out, src, {{}, counts(src), 0});
}

std::uint64_t Actor::bytes() const {
    std::uint64_t n = vertices.size() * sizeof(Vertex) + indices.size() * 4 +
                      materials.size() * sizeof(Material) + texels.size() * 4;
    n += joints.size() * sizeof(joints[0]) + weights.size() * sizeof(weights[0]) +
         default_weights.size() * 4;
    for (const auto &t : targets)
        n += t.vertices.size() * 4 + t.position_delta.size() * 4 + t.normal_delta.size() * 4;
    for (const auto &node : nodes)
        n += sizeof(ActorNode) + node.name.size();
    n += joint_nodes.size() * 4 + inverse_bind.size() * 64;
    for (const auto &clip : clips) {
        n += sizeof(ActorClip) + clip.name.size();
        for (const auto &s : clip.samplers)
            n += sizeof(ActorSampler) + (s.times.size() + s.values.size()) * 4;
        n += clip.channels.size() * sizeof(ActorChannel);
    }
    return n;
}
std::uint64_t Actors::bytes() const {
    std::uint64_t n = 0;
    for (const auto &a : list)
        n += a.bytes();
    return n;
}

void sweep(const std::filesystem::path &file, const std::function<bool(const SweepStats &)> &visit) {
    std::ifstream in(file, std::ios::binary);
    require(bool(in), "Cannot open Vera asset pack");
    std::vector<Tile> tiles;
    U districts = 0;
    const auto header = directory(in, tiles, districts);
    const auto stride = districts ? 81u : U(tiles.size());
    Size cursor = header.headerSize + 64 * tiles.size();
    Scene part;
    Batch checked;
    SweepStats stats{};
    for (U i = 0; i < tiles.size(); ++i) {
        for (U lod = 0; lod < 3; ++lod) {
            const auto &block = tiles[i].level[lod];
            require(block.offset == cursor, "Sequential sweep requires contiguous nonoverlapping pages");
            decode(in, block, part);
            auto &dst = *checked.scene;
            dst.vertices.clear();
            dst.indices.clear();
            dst.materials.clear();
            dst.texels.clear();
            checked.slices.clear();
            append(checked, part, {{}, counts(part), lod});
            stats.texel_sum = std::accumulate(dst.texels.begin(), dst.texels.end(), stats.texel_sum);
            stats.peak_page_bytes = std::max(stats.peak_page_bytes, checked.bytes());
            stats.bytes += block.disk;
            stats.decoded_bytes += block.raw;
            ++stats.pages;
            cursor += block.disk;
        }
        if ((i + 1) % stride == 0) {
            stats.district = i / stride;
            if (!visit(stats))
                return;
        }
    }
}

struct Stream::Impl {
#ifdef __linux__
    RandomInput in;
    std::vector<char> pageBuffer;
#else
    std::ifstream in;
#endif
    Budgets budget;
    std::vector<Tile> tiles;
    std::vector<unsigned char> seen;
    std::shared_ptr<Batch> base = std::make_shared<Batch>();
    std::shared_ptr<Actors> actorSet;
    Size actorBytes{};
    U districts{};
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::shared_ptr<Batch> active, retired;
    Stats status{};
    bool stopping{}, paused{}, pending{};
    Size generation{}, revision{}, pageBudget = UINT64_MAX;
    Point eye{}, prediction{};
    std::thread worker;

    void load(const Block &b, Scene &part) {
#ifdef __linux__
        if (b.disk == b.raw && b.disk <= (1u << 20)) {
            pageBuffer.resize(b.disk);
            in.readAt(b.offset, pageBuffer.data(), b.disk);
            std::span<const char> page(pageBuffer);
            decode(page, b, part);
            return;
        }
        in.offset = b.offset;
#else
        in.clear();
        in.seekg(std::streamoff(b.offset));
#endif
        decode(in, b, part);
    }
    void pin(const Scene &tile, const Block &b) {
        append(*base, tile, {{}, counts(tile), budget.resident ? 2u : 0u});
        status.bytes_read += b.disk;
        ++status.pages_read;
    }
    void loadCoarse() {
        Scene tile;
        U i = 0;
#ifdef __linux__
        // Bound the staging window to 256 pages and 4 MiB. Parallel reads
        // overlap disk latency, then decode in canonical order on this thread.
        constexpr U window = 256, maxBytes = 4u << 20;
        std::array<U, window> offsets{};
        std::vector<char> staging;
        if (districts)
            posix_fadvise(in.fd, 0, 0, POSIX_FADV_RANDOM);
        while (districts && i < tiles.size()) {
            U count = 0, total = 0;
            while (count < window && i + count < tiles.size()) {
                auto bytes = tiles[i + count].level[0].disk;
                if (bytes > maxBytes - total)
                    break;
                offsets[count++] = total;
                total += bytes;
            }
            if (!count) {
                const auto &b = tiles[i++].level[0];
                load(b, tile);
                pin(tile, b);
                continue;
            }
            staging.resize(total);
            const U threads = std::min(12u, count);
            auto read = [&](U slot) {
                for (U k = slot; k < count; k += threads) {
                    const auto &b = tiles[i + k].level[0];
                    in.readAt(b.offset, staging.data() + offsets[k], b.disk);
                }
            };
            std::vector<std::future<void>> jobs;
            for (U j = 1; j < threads; ++j)
                jobs.push_back(std::async(read, j));
            read(0);
            for (auto &job : jobs)
                job.get();
            for (U k = 0; k < count; ++k) {
                const auto &b = tiles[i + k].level[0];
                std::span<const char> page(staging.data() + offsets[k], b.disk);
                decode(page, b, tile);
                pin(tile, b);
            }
            i += count;
        }
        if (districts)
            posix_fadvise(in.fd, 0, 0, POSIX_FADV_NORMAL);
#endif
        for (; i < tiles.size(); ++i) {
            const auto &b = tiles[i].level[0];
            load(b, tile);
            pin(tile, b);
        }
    }
    explicit Impl(const std::filesystem::path &file, Budgets limits)
#ifdef __linux__
        : in(file), budget(limits){
#else
        : in(file, std::ios::binary), budget(limits) {
        require(bool(in), "Cannot open Vera asset pack");
#endif
                        require(limits.near_distance >= 0 && limits.far_distance >= limits.near_distance &&
                                    limits.prefetch_seconds >= 0,
                                "Invalid streaming distances");
    const auto header = directory(in, tiles, districts);
    if (header.actorCount) {
        actorSet = std::make_shared<Actors>();
        loadActors(in, header, *actorSet);
        actorBytes = actorSet->bytes();
    }
    U n = U(tiles.size());
    Size pinned = header.coarse + actorBytes;
    if (budget.resident) {
        pinned = actorBytes;
        for (const auto &t : tiles)
            pinned += t.level[2].raw - 16;
    }
    require(pinned <= budget.ram && pinned <= budget.vram, "Permanent scene exceeds asset cache");
    require(pinned <= budget.max_buffer_bytes, "Permanent scene exceeds storage buffer limit");
    base->slices.reserve(n);
    if (budget.resident) {
        Scene tile;
        for (const auto &t : tiles) {
            load(t.level[2], tile);
            pin(tile, t.level[2]);
        }
        status.resident_pages = status.desired_pages = n;
    } else {
        seen.resize(n);
        loadCoarse();
    }
    status.unique_bytes_read = status.bytes_read;
    status.total_pages = n;
    status.actor_bytes = actorBytes;
    status.coarse_bytes = status.ram_bytes = status.vram_bytes = base->bytes() + actorBytes;
    base->scene->revision = status.revision = ++revision;
    active = base;
    if (!budget.resident)
        worker = std::thread([this] { run(); });
} ~Impl() {
    {
        std::lock_guard lock(mutex);
        stopping = true;
        ++generation;
    }
    cv.notify_one();
    if (worker.joinable())
        worker.join();
}
void run() {
    std::unique_lock lock(mutex);
    while (true) {
        cv.wait(lock, [this] { return stopping || retired || (pending && !paused); });
        if (stopping)
            break;
        if (retired) {
            auto discarded = std::move(retired);
            lock.unlock();
            discarded.reset();
            lock.lock();
            continue;
        }
        const Point camera = eye, ahead = prediction;
        const auto ticket = generation, limit = pageBudget;
        auto prev = active;
        pending = false;
        status.busy = true;
        lock.unlock();
        try {
            refresh(camera, ahead, ticket, *prev, limit);
        } catch (const std::exception &) {
            std::lock_guard guard(mutex);
            ++status.errors;
        }
        // A publication can leave this worker as the final owner of the
        // previous snapshot. Reclaim it outside the render-facing mutex.
        prev.reset();
        lock.lock();
        status.busy = false;
    }
}
void refresh(Point origin, Point ahead, Size ticket, const Batch &prev, Size limit) {
    std::vector<std::pair<float, U>> order;
    std::vector<U> requested(tiles.size()), lod(tiles.size());
    for (U i = 0; i < tiles.size(); ++i) {
        const auto &t = tiles[i];
        float d = std::min(distance(origin, t.center), distance(ahead, t.center)) - t.radius;
        requested[i] = d <= budget.near_distance ? 2u : d <= budget.far_distance ? 1u : 0u;
        if (requested[i])
            order.emplace_back(d, i);
    }
    std::sort(order.begin(), order.end());
    const Size fixed = base->bytes() + actorBytes;
    const Size old = prev.scene == base->scene ? 0 : prev.bytes();
    Size size = fixed, temp = 0, loaded = 0;
    for (auto [d, i] : order) {
        for (U j = requested[i]; j > 0; --j) {
            const auto &t = tiles[i];
            Size next = size - t.level[0].raw + t.level[j].raw;
            Size scratch = std::max(temp, Size(t.level[j].raw) * 2);
            // Budget both generations even on the first refresh. Using the
            // full cache initially would force eviction at an unchanged camera.
            auto overlap = std::max(old, next);
            if (next <= budget.max_buffer_bytes && fixed + overlap + next + scratch <= budget.ram &&
                fixed + next + overlap <= budget.vram) {
                const auto oldLevel = prev.slices[i].lod;
                if (oldLevel != j && loaded && loaded + t.level[j].raw > limit) {
                    // Carry an existing page across the next frame when it
                    // fits the budget reserved for this tile. Otherwise its
                    // permanently available coarse version stays visible.
                    if (oldLevel && t.level[oldLevel].raw <= t.level[j].raw) {
                        lod[i] = oldLevel;
                        size = size - t.level[0].raw + t.level[oldLevel].raw;
                    }
                    break;
                }
                if (oldLevel != j)
                    loaded += t.level[j].raw;
                lod[i] = j;
                size = next;
                temp = scratch;
                break;
            }
        }
    }
    U wanted = U(order.size()), missing = 0, resident = 0, changed = 0, evictions = 0;
    for (U i = 0; i < tiles.size(); ++i) {
        missing += lod[i] < requested[i];
        resident += lod[i] != 0;
        changed += lod[i] != prev.slices[i].lod;
        evictions += lod[i] < prev.slices[i].lod;
    }
    if (!changed) {
        std::lock_guard lock(mutex);
        if (generation == ticket) {
            status.desired_pages = wanted;
            status.fallback_pages = missing;
        }
        return;
    }
    auto next = resident ? std::make_shared<Batch>() : base;
    if (resident) {
        auto n = counts(*base->scene);
        // Avoid repeated reallocations while assembling the new snapshot.
        next->scene->vertices.reserve(n.v);
        next->scene->indices.reserve(n.i);
        next->scene->materials.reserve(n.m);
        next->scene->texels.reserve(n.t + (size > fixed ? size_t((size - fixed) / 4) : 0));
        next->slices.reserve(tiles.size());
    }
    if (resident)
        for (U i = 0; i < tiles.size(); ++i) {
            if (!lod[i])
                append<true>(*next, *base->scene, base->slices[i]);
            else if (prev.slices[i].lod == lod[i])
                append<true>(*next, *prev.scene, prev.slices[i]);
            else {
                {
                    std::lock_guard lock(mutex);
                    if (ticket != generation)
                        return;
                }
                const auto &b = tiles[i].level[lod[i]];
                Scene part;
                load(b, part);
                append(*next, part, {{}, counts(part), lod[i]});
                std::lock_guard lock(mutex);
                status.bytes_read += b.disk;
                ++status.pages_read;
                auto bit = static_cast<unsigned char>(1u << lod[i]);
                if (!(seen[i] & bit)) {
                    seen[i] |= bit;
                    status.unique_bytes_read += b.disk;
                }
            }
        }
    std::lock_guard lock(mutex);
    if (ticket != generation)
        return;
    if (resident)
        next->scene->revision = ++revision;
    status.revision = next->scene->revision;
    status.ram_bytes = status.vram_bytes = fixed + (resident ? next->bytes() : 0);
    status.desired_pages = wanted;
    status.resident_pages = resident;
    status.fallback_pages = missing;
    status.evictions += evictions;
    active = std::move(next);
}
}; // namespace vera::assets

Stream::Stream(const std::filesystem::path &file, Budgets budget)
    : impl(std::make_unique<Impl>(file, budget)) {}
Stream::~Stream() = default;
std::shared_ptr<const Scene> Stream::snapshot() const {
    std::lock_guard lock(impl->mutex);
    return impl->active->scene;
}
std::shared_ptr<const Scene> Stream::coarse() const { return impl->base->scene; }
std::shared_ptr<const Actors> Stream::actors() const { return impl->actorSet; }
Stats Stream::stats() const {
    std::lock_guard lock(impl->mutex);
    auto result = impl->status;
    result.busy |= impl->pending && !impl->paused;
    return result;
}
void Stream::update(float x, float y, float z, float vx, float vy, float vz) {
    updateBudgeted(x, y, z, UINT64_MAX, vx, vy, vz);
}
void Stream::updateBudgeted(float x, float y, float z, Size bytes, float vx, float vy, float vz) {
    if (impl->budget.resident)
        return;
    std::lock_guard lock(impl->mutex);
    impl->pageBudget = bytes;
    Point pos{x, y, z};
    if (distance(pos, impl->eye) > impl->budget.far_distance)
        ++impl->generation;
    impl->eye = pos;
    float dt = impl->budget.prefetch_seconds;
    impl->prediction = {x + dt * vx, y + dt * vy, z + dt * vz};
    impl->pending = true;
    impl->cv.notify_one();
}
void Stream::pause(bool value) {
    if (impl->budget.resident)
        return;
    std::lock_guard lock(impl->mutex);
    if (impl->paused != value) {
        impl->paused = value;
        impl->pending = true;
        ++impl->generation;
        impl->cv.notify_one();
    }
}
void Stream::evict() {
    if (impl->budget.resident)
        return;
    std::lock_guard lock(impl->mutex);
    ++impl->generation;
    impl->pending = false;
    if (impl->active != impl->base) {
        // Only the worker can publish another detail batch. It drains this
        // slot before starting another request, even while streaming is paused.
        impl->retired = std::exchange(impl->active, impl->base);
        impl->cv.notify_one();
    }
    auto &s = impl->status;
    s.evictions += s.resident_pages;
    s.resident_pages = 0;
    s.fallback_pages = s.desired_pages;
    s.ram_bytes = s.vram_bytes = s.coarse_bytes;
    s.revision = impl->base->scene->revision;
}

std::uint32_t Stream::districts() const { return std::max(1u, impl->districts); }
Camera Stream::camera(double seconds) const {
    auto pose = route(seconds);
    if (impl->districts) {
        const auto lap = std::floor(std::max(0., seconds) / 50.);
        const auto offset = 300.f * float(std::fmod(lap, double(impl->districts)));
        pose.eye[2] -= offset;
        pose.target[2] -= offset;
    }
    return pose;
}

Camera route(double seconds) {
    static constexpr Camera keys[] = {
        {{0, 2, 6}, {0, 2, -1}, 0},       {{0, 2, -2}, {0, 2, -10}, 0},     {{0, 2, -12}, {0, 2, -24}, 1},
        {{2, 2, -44}, {-2, 3, -55}, 1},   {{0, 2, -85}, {0, 2, -100}, 2},   {{-1, 2, -122}, {1, 3, -135}, 2},
        {{0, 4, -157}, {0, 2, -168}, 2},  {{30, 45, -130}, {0, 0, -58}, 3}, {{58, 65, -40}, {0, 0, -45}, 3},
        {{-36, 13, -34}, {0, 4, -67}, 4}, {{0, 2, 6}, {0, 2, -1}, 0}};
    double t = std::fmod(std::max(0., seconds), 50.) / 5.;
    auto i = unsigned(t);
    Camera out = keys[i];
    out.environment = i / 2;
    for (int k = 0; k < 3; ++k) {
        out.eye[k] = std::lerp(out.eye[k], keys[i + 1].eye[k], float(t - i));
        out.target[k] = std::lerp(out.target[k], keys[i + 1].target[k], float(t - i));
    }
    return out;
}
} // namespace vera::assets
