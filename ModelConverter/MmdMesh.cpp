#include "MmdMesh.h"
#include <windows.h>
#include <fstream>
#include <stdexcept>

namespace {
void check(bool valid)
{
    if (!valid) throw std::runtime_error("Invalid or truncated MMD model");
}

class Reader {
    std::ifstream file;
    uint64_t remaining;
public:
    explicit Reader(const std::filesystem::path& path)
        : file(path, std::ios::binary), remaining(std::filesystem::file_size(path))
    {
        file.exceptions(std::ios::badbit | std::ios::failbit);
    }

    void read(void* dest, uint32_t bytes)
    {
        check(bytes <= remaining);
        file.read(static_cast<char*>(dest), bytes);
        remaining -= bytes;
    }

    void skip(uint32_t bytes)
    {
        check(bytes <= remaining);
        file.ignore(bytes);
        remaining -= bytes;
    }

    template<class T> T get()
    {
        T value;
        read(&value, sizeof(value));
        return value;
    }

    uint32_t count(unsigned minimumBytes)
    {
        auto n = get<uint32_t>();
        check(n <= INT_MAX && n <= remaining / minimumBytes);
        return n;
    }

    uint32_t index(unsigned width)
    {
        uint32_t value = 0;
        read(&value, width);
        return value;
    }

    std::string texture(bool utf8)
    {
        auto bytes = count(1);
        if (utf8) {
            std::string name(bytes, '\0');
            read(name.data(), bytes);
            return name;
        }
        check(bytes % 2 == 0);
        std::wstring name(bytes / 2, L'\0');
        read(name.data(), bytes);
        auto text = std::filesystem::path(name).u8string();
        return {text.begin(), text.end()};
    }
};

std::string pmdTexture(Reader& file)
{
    char field[21]{};
    file.read(field, 20);
    std::string name(field);
    name = name.substr(0, name.find('*'));
    if (name.empty()) return {};
    wchar_t wide[21]{};
    check(MultiByteToWideChar(932, 0, name.c_str(), -1, wide, 21) > 0);
    std::filesystem::path path(wide);
    auto ext = path.extension().wstring();
    if (!_wcsicmp(ext.c_str(), L".sph") || !_wcsicmp(ext.c_str(), L".spa")) return {};
    auto text = path.u8string();
    return {text.begin(), text.end()};
}
}

Meshes loadMmd(const std::filesystem::path& path, bool pmx)
{
    Reader file(path);
    bool utf8 = false;
    unsigned extraUV = 0, vertexSize = 2, textureSize = 0, boneSize = 0;
    if (pmx) {
        check(file.get<uint32_t>() == 0x20584d50); // "PMX "
        float version = file.get<float>();
        check(version == 2.0f || version == 2.1f);
        auto headerSize = file.get<uint8_t>();
        check(headerSize >= 8);
        auto encoding = file.get<uint8_t>();
        extraUV = file.get<uint8_t>();
        check(encoding <= 1 && extraUV <= 4);
        utf8 = encoding == 1;
        vertexSize = file.get<uint8_t>();
        textureSize = file.get<uint8_t>();
        file.skip(1);
        boneSize = file.get<uint8_t>();
        for (auto size : {vertexSize, textureSize, boneSize})
            check(size == 1 || size == 2 || size == 4);
        file.skip(headerSize - 6);
        for (int i = 0; i < 4; ++i) file.skip(file.count(1)); // names and comments
    } else {
        check(file.index(3) == 0x646d50 && file.get<float>() == 1.0f); // "Pmd"
        file.skip(20 + 256);
    }

    std::vector<Vertex> vertices(file.count(38));
    for (auto& vertex : vertices) {
        file.read(&vertex, sizeof(vertex));
        if (!pmx) {
            file.skip(6);
            continue;
        }
        file.skip(extraUV * 16);
        switch (file.get<uint8_t>()) {
        case 0: file.skip(boneSize); break;              // BDEF1
        case 1: file.skip(2 * boneSize + 4); break;      // BDEF2
        case 2: case 4: file.skip(4 * boneSize + 16); break; // BDEF4, QDEF
        case 3: file.skip(2 * boneSize + 4 + 36); break; // SDEF
        default: throw std::runtime_error("Unknown PMX skinning type");
        }
        file.skip(4); // edge scale
    }
    std::vector<uint32_t> indices(file.count(vertexSize));
    for (auto& index : indices) {
        index = file.index(vertexSize);
        check(index < vertices.size());
    }

    std::vector<std::string> textures;
    if (pmx) {
        auto n = file.count(4);
        for (uint32_t i = 0; i < n; ++i) textures.push_back(file.texture(utf8));
    }

    Meshes meshes;
    std::vector<uint32_t> local(vertices.size(), UINT32_MAX);
    uint32_t offset = 0;
    auto materials = file.count(pmx ? 84 : 70);
    for (uint32_t i = 0; i < materials; ++i) {
        Mesh mesh;
        uint32_t n;
        if (pmx) {
            file.skip(file.count(1));
            file.skip(file.count(1));
            file.skip(16 + 12 + 4 + 12 + 1 + 16 + 4); // lighting, flags, edge
            auto id = file.index(textureSize);
            if (id != (UINT32_MAX >> (32 - 8 * textureSize))) {
                check(id < textures.size());
                mesh.texture = textures[id];
            }
            file.skip(textureSize + 1); // sphere
            auto sharedToon = file.get<uint8_t>();
            check(sharedToon <= 1);
            file.skip(sharedToon ? 1 : textureSize);
            file.skip(file.count(1)); // memo
            n = file.get<uint32_t>();
        } else {
            file.skip(46);
            n = file.get<uint32_t>();
            mesh.texture = pmdTexture(file);
        }

        check(n % 3 == 0 && n <= indices.size() - offset);
        if (!n) continue;
        // MMD shares a vertex pool across materials. PZM indices are mesh-local.
        for (uint32_t j = offset; j < offset + n; ++j) {
            auto id = indices[j];
            if (local[id] == UINT32_MAX) {
                local[id] = static_cast<uint32_t>(mesh.vertices.size());
                mesh.vertices.push_back(vertices[id]);
            }
            mesh.indices.push_back(local[id]);
        }
        for (uint32_t j = offset; j < offset + n; ++j) local[indices[j]] = UINT32_MAX;
        offset += n;
        meshes.push_back(std::move(mesh));
    }
    check(offset == indices.size());
    return meshes;
}
