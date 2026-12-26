#include "ModelImport.h"
#include <fstream>
#include <set>
#include <cmath>
#include <bit>
#include <array>
#include <wincrypt.h>
#include <cgltf.h>
#pragma comment(lib, "crypt32.lib")

namespace Prizm
{
	namespace Graphics
	{
		namespace ModelImport
		{
			void Require(bool valid, const char* message)
			{
				if (!valid)
				{
					throw std::runtime_error(message);
				}
			}

			Bytes Read(const fs::path& path)
			{
				std::ifstream input(path, std::ios::binary | std::ios::ate);
				const auto length = input.tellg();
				Require(length > 0 && length <= std::streamoff(kMaxBytes), "Cannot open asset or invalid file size");
				Bytes bytes(static_cast<size_t>(length));
				input.seekg(0);
				Require(bool(input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())), "Incomplete file");
				return bytes;
			}

			Bytes Resolve(const fs::path& directory, std::string uri)
			{
				if (uri.starts_with("data:"))
				{
					const size_t comma = uri.find(',');
					Require(comma != std::string::npos && uri.substr(0, comma).ends_with(";base64"), "Expected base64 data URI");
					const char* data = uri.c_str() + comma + 1;
					DWORD size = 0;
					Require(CryptStringToBinaryA(data, 0, CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr) && size,
					        "Invalid base64 data");
					Bytes bytes(size);
					Require(CryptStringToBinaryA(data, 0, CRYPT_STRING_BASE64, bytes.data(), &size, nullptr, nullptr),
					        "Base64 decode failed");
					return bytes;
				}
				uri.resize(cgltf_decode_uri(uri.data()));
				Require(!uri.empty() && uri.find_first_of(":\\") == std::string::npos &&
				        uri.find('\0') == std::string::npos && uri.front() != '/', "Expected a relative asset URI");
				const fs::path path = fs::canonical(directory / fs::path(std::u8string(uri.begin(), uri.end())));
				const auto relative = path.lexically_relative(directory);
				Require(!relative.empty() && *relative.begin() != ".." && fs::is_regular_file(path), "Asset outside model folder");
				return Read(path);
			}

			void ValidateRig(Skeleton& rig)
			{
				using namespace DirectX;
				using Path = Skeleton::Path;
				std::vector<std::vector<UINT>> children(rig.bones.size());
				rig.order.clear();
				for (UINT i = 0; i < rig.bones.size(); ++i)
				{
					auto& b = rig.bones[i];
					const auto q = XMLoadFloat4(&b.rotation);
					Require(!XMVector3IsNaN(XMLoadFloat3(&b.position)) && !XMVector3IsInfinite(XMLoadFloat3(&b.position)) &&
					        !XMVector3IsNaN(XMLoadFloat3(&b.scale)) && !XMVector3IsInfinite(XMLoadFloat3(&b.scale)) &&
					        std::abs(XMVectorGetX(XMQuaternionLengthSq(q)) - 1) < 0.01f, "Invalid rest transform");
					if (b.parent == Skeleton::kNone)
					{
						rig.order.push_back(i);
					}
					else
					{
						Require(b.parent < children.size(), "Invalid joint parent");
						children[b.parent].push_back(i);
					}
				}
				for (size_t i = 0; i < rig.order.size(); ++i)
				{
					const auto& list = children[rig.order[i]];
					rig.order.insert(rig.order.end(), list.begin(), list.end());
				}
				Require(rig.order.size() == rig.bones.size(), "Cyclic skeleton");
				for (const auto& skin : rig.skins)
				{
					Require(!skin.empty() && skin.size() <= Skeleton::kMaxJoints, "Invalid joint count (1..256)");
					for (const auto& j : skin)
					{
						auto matrix = XMLoadFloat4x4(&j.inverseBind);
						Require(j.bone < rig.bones.size() && !XMMatrixIsInfinite(matrix) && !XMMatrixIsNaN(matrix),
						        "Invalid inverse bind matrix");
					}
				}
				for (auto& clip : rig.clips)
				{
					clip.duration = 0;
					std::set<std::pair<UINT, Path>> channels;
					for (auto& track : clip.tracks)
					{
						Require(track.bone < rig.bones.size() && track.path <= Path::Scale && track.step <= 1 &&
						        !track.keys.empty() && channels.emplace(track.bone, track.path).second, "Invalid animation track");
						float last = -1;
						for (const auto& key : track.keys)
						{
							auto v = XMLoadFloat4(&key.value);
							Require(key.seconds > last && key.seconds >= 0 && std::isfinite(key.seconds) &&
							        !XMVector4IsNaN(v) && !XMVector4IsInfinite(v), "Invalid animation key");
							if (track.path == Path::Rotation)
							{
								Require(std::abs(XMVectorGetX(XMQuaternionLengthSq(v)) - 1) < 0.01f, "Invalid rotation key");
							}
							last = key.seconds;
						}
						clip.duration = (std::max)(clip.duration, last);
					}
				}
			}

			Nodes ReadModel(const fs::path& file)
			{
				const auto path = fs::canonical(file);
				const auto ext = path.extension();
				Nodes nodes;
				if (!_wcsicmp(ext.c_str(), L".pmx") || !_wcsicmp(ext.c_str(), L".pmd"))
				{
					Require(fs::file_size(path) <= kMaxBytes, "MMD file too large");
					nodes = LoadMmd(path, !_wcsicmp(ext.c_str(), L".pmx"));
				}
				else if (!_wcsicmp(ext.c_str(), L".pzm"))
				{
					nodes = LoadPzm(Read(path));
				}
				else if (!_wcsicmp(ext.c_str(), L".fbx") || !_wcsicmp(ext.c_str(), L".obj"))
				{
					nodes = LoadScene(path, Read(path), !_wcsicmp(ext.c_str(), L".obj"));
				}
				else
				{
					Require(!_wcsicmp(ext.c_str(), L".gltf") || !_wcsicmp(ext.c_str(), L".glb"), "Unsupported model extension");
					nodes = LoadGltf(path, Read(path));
				}
				Require(!nodes.empty(), "Scene contains no drawable primitives");
				const auto& rig = nodes.front().rig;
				if (rig)
				{
					ValidateRig(*rig);
				}
				std::set<const Mesh*> seen;
				for (const auto& node : nodes)
				{
					const auto& m = *node.local;
					const auto transform = DirectX::XMLoadFloat4x4(&m);
					Require(!DirectX::XMMatrixIsNaN(transform) && !DirectX::XMMatrixIsInfinite(transform) &&
					        m._14 == 0 && m._24 == 0 && m._34 == 0 && m._44 == 1, "Invalid transform");
					auto& mesh = *node.mesh;
					if (node.skin != Skeleton::kNone)
					{
						Require(rig && node.skin < rig->skins.size() && mesh.influences.size() == mesh.vertices.size(),
						        "Invalid mesh skin");
						for (const auto& influence : mesh.influences)
						{
							float total = 0;
							const auto joints = std::bit_cast<std::array<UINT, 4>>(influence.joints);
							const auto weights = std::bit_cast<std::array<float, 4>>(influence.weights);
							for (size_t j = 0; j < 4; ++j)
							{
								Require(joints[j] < rig->skins[node.skin].size() && weights[j] >= 0, "Invalid joint influence");
								total += weights[j];
							}
							Require(std::isfinite(total) && std::abs(total - 1) < 0.001f, "Invalid skin weights");
						}
					}
					else
					{
						Require(mesh.influences.empty(), "Missing skin");
					}
					if (!seen.insert(&mesh).second)
					{
						continue;
					}
					Require(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0,
					        "Expected triangle mesh");
					for (auto index : mesh.indices)
					{
						Require(index < mesh.vertices.size(), "Invalid vertex index");
					}
					for (const auto& v : mesh.vertices)
					{
						for (float value : std::bit_cast<std::array<float, 12>>(v))
						{
							Require(std::isfinite(value), "Invalid vertex");
						}
					}
					for (float value : std::bit_cast<std::array<float, 24>>(mesh.material->parameters))
					{
						Require(std::isfinite(value), "Invalid material");
					}
				}
				return nodes;
			}
		}
	}
}
