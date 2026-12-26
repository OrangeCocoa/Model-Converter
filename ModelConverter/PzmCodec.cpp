#include "ModelImport.h"
#include "MmdMesh.h"
#include <bit>
#include <cstring>
#include <map>
#include <stdexcept>
#include <type_traits>

namespace Prizm
{
	namespace Graphics
	{
		namespace ModelImport
		{
			namespace
			{
				using namespace DirectX;
				using Input = std::span<const uint8_t>;
				constexpr UINT kMagic = 0x004D5A50; // "PZM\0"
				static_assert(sizeof(Influence) == 32 && sizeof(Skeleton::Joint) == 68 && sizeof(Skeleton::Key) == 20);
				static_assert(std::endian::native == std::endian::little);
				static_assert(sizeof(UINT) == 4 && sizeof(XMFLOAT4X4) == 64 && sizeof(MaterialParameters) == 96);

				Input Take(Input& src, size_t size)
				{
					Require(size <= src.size(), "Truncated PZM");
					auto bytes = src.first(size);
					src = src.subspan(size);
					return bytes;
				}

				template <typename T = UINT>
				T Get(Input& src)
				{
					static_assert(std::is_trivially_copyable_v<T>);
					T value;
					std::memcpy(&value, Take(src, sizeof(T)).data(), sizeof(T));
					return value;
				}

				std::string Text(Input& src)
				{
					const auto bytes = Take(src, Get(src));
					return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
				}

				template <typename T>
				std::vector<T> Array(Input& src)
				{
					const UINT n = Get(src);
					Require(n && n <= src.size() / sizeof(T), "Invalid PZM array length");
					auto bytes = Take(src, n * sizeof(T));
					std::vector<T> values(n);
					std::memcpy(values.data(), bytes.data(), bytes.size());
					return values;
				}

				void Append(Bytes& out, const void* ptr, size_t size)
				{
					Require(size <= kMaxBytes - out.size(), "PZM size limit exceeded");
					const auto bytes = static_cast<const uint8_t*>(ptr);
					out.insert(out.end(), bytes, bytes + size);
				}

				template <typename T>
				void Put(Bytes& out, const T& value)
				{
					static_assert(std::is_trivially_copyable_v<T>);
					Append(out, &value, sizeof(value));
				}

				template <typename T>
				void PutArray(Bytes& out, const T& values)
				{
					Require(values.size() <= kMaxBytes / sizeof(typename T::value_type), "PZM array too large");
					Put(out, UINT(values.size()));
					Append(out, values.data(), values.size() * sizeof(typename T::value_type));
				}

				Nodes Decode(Input src)
				{
					Require(Get(src) == kMagic, "Invalid PZM magic");
					const auto imageCount = Get(src), materialCount = Get(src), meshCount = Get(src), nodeCount = Get(src);
					const uint64_t minimum = 5ull * imageCount + 104ull * materialCount + 72ull * meshCount + 72ull * nodeCount;
					Require(minimum <= src.size() && nodeCount && meshCount && materialCount, "Invalid PZM table sizes");
					std::vector<std::shared_ptr<Bytes>> images;
					std::vector<std::shared_ptr<Surface>> surfaces;
					std::vector<std::shared_ptr<Mesh>> meshes;
					Nodes nodes;
					for (UINT i = 0; i < imageCount; ++i)
					{
						images.push_back(std::make_shared<Bytes>(Array<uint8_t>(src)));
					}
					for (UINT i = 0; i < materialCount; ++i)
					{
						auto material = std::make_shared<Surface>();
						material->parameters = Get<MaterialParameters>(src);
						const auto flags = Get(src), texture = Get(src);
						Require(flags <= 1 && (texture == UINT_MAX || texture < images.size()), "Invalid PZM material");
						material->cull = flags ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
						if (texture != UINT_MAX)
						{
							material->texture = images[texture];
						}
						surfaces.push_back(material);
					}
					for (UINT i = 0; i < meshCount; ++i)
					{
						auto mesh = std::make_shared<Mesh>();
						mesh->material = surfaces.at(Get(src));
						mesh->vertices = Array<Vertex>(src);
						mesh->indices = Array<UINT>(src);
						meshes.push_back(mesh);
					}
					for (UINT i = 0; i < nodeCount; ++i)
					{
						const auto& mesh = meshes.at(Get(src));
						auto local = std::make_shared<XMFLOAT4X4>(Get<XMFLOAT4X4>(src));
						nodes.push_back({Text(src), mesh, local});
					}
					const auto boneCount = Get(src);
					if (boneCount)
					{
						auto rig = std::make_shared<Skeleton>();
						Require(boneCount <= src.size() / 48, "Invalid PZM bone count");
						for (UINT i = 0; i < boneCount; ++i)
						{
							auto& bone = rig->bones.emplace_back();
							bone.name = Text(src);
							bone.parent = Get(src);
							bone.position = Get<XMFLOAT3>(src);
							bone.rotation = Get<XMFLOAT4>(src);
							bone.scale = Get<XMFLOAT3>(src);
						}
						const auto skinCount = Get(src);
						for (UINT i = 0; i < skinCount; ++i)
						{
							rig->skins.push_back(Array<Skeleton::Joint>(src));
						}
						for (auto& mesh : meshes)
						{
							const auto flag = Get(src);
							Require(flag <= 1, "Invalid skin flag");
							if (flag)
							{
								mesh->influences = Array<Influence>(src);
							}
						}
						for (auto& node : nodes)
						{
							node.skin = Get(src);
							node.rig = rig;
						}
						const auto clipCount = Get(src);
						for (UINT i = 0; i < clipCount; ++i)
						{
							auto& clip = rig->clips.emplace_back();
							clip.name = Text(src);
							const auto trackCount = Get(src);
							for (UINT j = 0; j < trackCount; ++j)
							{
								auto& track = clip.tracks.emplace_back();
								track.bone = Get(src);
								track.path = Get<Skeleton::Path>(src);
								track.step = Get(src);
								track.keys = Array<Skeleton::Key>(src);
							}
						}
					}
					Require(src.empty(), "Trailing PZM data");
					return nodes;
				}

				void LoadMmdTexture(Surface& surface, const fs::path& path, std::string uri)
				{
					if (!uri.empty())
					{
						std::replace(uri.begin(), uri.end(), '\\', '/');
						try
						{
							surface.texture = std::make_shared<Bytes>(Resolve(path.parent_path(), uri));
						}
						catch (const std::runtime_error&)
						{
							std::fprintf(stderr, "PZM: missing texture %s, using diffuse color\n", uri.c_str());
						}
					}
				}

				std::shared_ptr<XMFLOAT4X4> Identity()
				{
					auto local = std::make_shared<XMFLOAT4X4>();
					XMStoreFloat4x4(local.get(), XMMatrixIdentity());
					return local;
				}

			}

			Nodes LoadMmd(const fs::path& path, bool pmx)
			{
				Nodes nodes;
				for (auto& source : loadMmd(path, pmx))
				{
					auto mesh = std::make_shared<Mesh>();
					mesh->vertices.reserve(source.vertices.size());
					for (const auto& v : source.vertices)
					{
						mesh->vertices.push_back({DirectX::XMFLOAT3(v.position), DirectX::XMFLOAT3(v.normal),
						                          DirectX::XMFLOAT2(v.uv)});
					}
					mesh->indices = std::move(source.indices);
					mesh->material = std::make_shared<Surface>();
					LoadMmdTexture(*mesh->material, path, source.texture);
					nodes.push_back({"", mesh, Identity()});
				}
				return nodes;
			}

			Nodes LoadPzm(const Bytes& bytes)
			{
				return Decode(bytes);
			}

			Bytes EncodePzm(const Nodes& nodes)
			{
				std::map<const Mesh*, UINT> meshIds;
				std::map<const Surface*, UINT> materialIds;
				std::map<const Bytes*, UINT> textureIds;
				Bytes images, materials, meshes, instances;
				std::vector<const Mesh*> ordered;
				for (auto& node : nodes)
				{
					auto mesh = node.mesh.get();
					auto surface = mesh->material.get();
					auto image = surface->texture.get();
					if (image && textureIds.emplace(image, UINT(textureIds.size())).second)
					{
						PutArray(images, *image);
					}
					if (materialIds.emplace(surface, UINT(materialIds.size())).second)
					{
						Put(materials, surface->parameters);
						Put(materials, UINT(surface->cull == D3D12_CULL_MODE_NONE));
						Put(materials, image ? textureIds.at(image) : UINT_MAX);
					}
					if (meshIds.emplace(mesh, UINT(meshIds.size())).second)
					{
						ordered.push_back(mesh);
						Put(meshes, materialIds.at(surface));
						PutArray(meshes, mesh->vertices);
						PutArray(meshes, mesh->indices);
					}
					Put(instances, meshIds.at(mesh));
					Put(instances, *node.local);
					PutArray(instances, node.name);
				}
				Bytes out;
				Put(out, kMagic);
				Put(out, UINT(textureIds.size()));
				Put(out, UINT(materialIds.size()));
				Put(out, UINT(meshIds.size()));
				Put(out, UINT(nodes.size()));
				for (auto table : {&images, &materials, &meshes, &instances})
				{
					if (!table->empty())
					{
						Append(out, table->data(), table->size());
					}
				}
				const auto& rig = nodes.front().rig;
				Put(out, rig ? UINT(rig->bones.size()) : 0u);
				if (rig)
				{
					for (auto& bone : rig->bones)
					{
						PutArray(out, bone.name);
						Put(out, bone.parent);
						Put(out, bone.position);
						Put(out, bone.rotation);
						Put(out, bone.scale);
					}
					Put(out, UINT(rig->skins.size()));
					for (auto& skin : rig->skins)
					{
						PutArray(out, skin);
					}
					for (auto mesh : ordered)
					{
						Put(out, UINT(!mesh->influences.empty()));
						if (!mesh->influences.empty())
						{
							PutArray(out, mesh->influences);
						}
					}
					for (auto& node : nodes)
					{
						Put(out, node.skin);
					}
					Put(out, UINT(rig->clips.size()));
					for (auto& clip : rig->clips)
					{
						PutArray(out, clip.name);
						Put(out, UINT(clip.tracks.size()));
						for (auto& track : clip.tracks)
						{
							Put(out, track.bone);
							Put(out, track.path);
							Put(out, track.step);
							PutArray(out, track.keys);
						}
					}
				}
				return out;
			}
		}

		bool ConvertToPzm(const std::filesystem::path& input, const std::filesystem::path& output,
		                               std::string& error)
		{
			using namespace ModelImport;
			error.clear();
			try
			{
				Require(!_wcsicmp(output.extension().c_str(), L".pzm"), "Output must end in .pzm");
				const auto bytes = EncodePzm(ReadModel(input));
				Require(EncodePzm(LoadPzm(bytes)) == bytes, "PZM round-trip failed");
				const auto temporary = output.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId());
				const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				Require(file != INVALID_HANDLE_VALUE, "Cannot create temporary output");
				DWORD written = 0;
				const bool ok = WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size();
				const bool closed = CloseHandle(file) != 0;
				// Publish only a complete file. MoveFile never replaces an existing destination.
				if (!ok || !closed || !MoveFileW(temporary.c_str(), output.c_str()))
				{
					DeleteFileW(temporary.c_str());
					throw std::runtime_error("Cannot publish PZM, check free space and choose a new filename");
				}
				return true;
			}
			catch (const std::exception& e)
			{
				error = e.what();
				return false;
			}
		}
	}
}
