#pragma once
#include "MaterialParameters.h"
#include <filesystem>
#include <memory>
#include <d3d12.h>
#include <algorithm>
#include <array>
#include "Skeleton.h"
#include <vector>
#include <span>
#include <DirectXMath.h>

namespace Prizm
{
	namespace Graphics
	{
		bool ConvertToPzm(const std::filesystem::path& input, const std::filesystem::path& output, std::string& error);

		namespace ModelImport
		{
			namespace fs = std::filesystem;
			using Bytes = std::vector<std::uint8_t>;
			constexpr size_t kMaxBytes = 512u * 1024 * 1024;
			struct Vertex
			{
				DirectX::XMFLOAT3 position{}, normal{};
				DirectX::XMFLOAT2 uv{};
				DirectX::XMFLOAT4 color{1, 1, 1, 1};
			};
			static_assert(sizeof(Vertex) == 48);
			struct Surface
			{
				MaterialParameters parameters;
				D3D12_CULL_MODE cull = D3D12_CULL_MODE_BACK;
				std::shared_ptr<Bytes> texture;
			};
			struct Mesh
			{
				std::vector<Vertex> vertices;
				std::vector<UINT> indices;
				std::shared_ptr<Surface> material;
				std::vector<Influence> influences;
			};
			struct Node
			{
				std::string name;
				std::shared_ptr<Mesh> mesh;
				std::shared_ptr<DirectX::XMFLOAT4X4> local;
				UINT skin = Skeleton::kNone;
				std::shared_ptr<Skeleton> rig;
			};
			using Nodes = std::vector<Node>;
			void Require(bool valid, const char* message);
			Bytes Resolve(const fs::path& directory, std::string uri);
			Nodes LoadMmd(const fs::path& path, bool pmx);
			Nodes LoadGltf(const fs::path& path, const Bytes& bytes);
			Nodes LoadScene(const fs::path& path, const Bytes& bytes, bool obj);
			Nodes LoadPzm(const Bytes& bytes);
			Nodes ReadModel(const fs::path& file);
			Bytes EncodePzm(const Nodes& nodes);
		}
	}
}
