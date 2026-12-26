#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct Vertex {
    float position[3], normal[3], uv[2];
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::string texture;
};

using Meshes = std::vector<Mesh>;
Meshes loadMmd(const std::filesystem::path& path, bool pmx);
