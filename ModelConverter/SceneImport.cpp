#include "ModelImport.h"
#include <ufbx/ufbx.h>
#include <algorithm>
#include <map>
#include <cmath>
#include <stdexcept>

namespace Prizm
{
	namespace Graphics
	{
		namespace ModelImport
		{
			namespace
			{
				using namespace DirectX;

				bool OpenMtl(void* user, ufbx_stream* stream, const char* path, size_t size, const ufbx_open_file_info* info)
				{
					if (info->type != UFBX_OPEN_FILE_OBJ_MTL)
					{
						return false;
					}
					try
					{
						std::string uri(path, size);
						std::replace(uri.begin(), uri.end(), '\\', '/');
						auto bytes = Resolve(*static_cast<fs::path*>(user), uri);
						return ufbx_open_memory_ctx(stream, info->context, bytes.data(), bytes.size(), nullptr, nullptr);
					}
					catch (const std::exception&)
					{
						return false;
					}
				}

				std::shared_ptr<Surface> MakeSurface(const fs::path& dir, const ufbx_material* mat)
				{
					auto result = std::make_shared<Surface>();
					auto& p = result->parameters;
					p.custom[0] = {0, 0.8f, -1, 0};
					if (!mat)
					{
						return result;
					}
					const auto& maps = mat->pbr;
					const auto& color = maps.base_color;
					if (color.has_value)
					{
						const auto c = color.value_vec3;
						const float k = maps.base_factor.has_value ? float(maps.base_factor.value_real) : 1;
						p.baseColor = {float(c.x) * k, float(c.y) * k, float(c.z) * k, 1};
					}
					if (maps.metalness.has_value)
					{
						p.custom[0].x = float(maps.metalness.value_real);
					}
					if (maps.roughness.has_value)
					{
						p.custom[0].y = float(maps.roughness.value_real);
					}
					if (auto tex = color.texture)
					{
						if (tex->content.size)
						{
							const auto* data = static_cast<const uint8_t*>(tex->content.data);
							result->texture = std::make_shared<Bytes>(data, data + tex->content.size);
						}
						else
						{
							std::string uri(tex->relative_filename.data, tex->relative_filename.length);
							if (uri.empty())
							{
								uri = fs::path(tex->filename.data).filename().string();
							}
							std::replace(uri.begin(), uri.end(), '\\', '/');
							result->texture = std::make_shared<Bytes>(Resolve(dir, uri));
						}
					}
					return result;
				}

				XMFLOAT4X4 ConvertMatrix(const ufbx_matrix& m)
				{
					return {float(m.m00), float(m.m10), float(-m.m20), 0.f,
					        float(m.m01), float(m.m11), float(-m.m21), 0.f,
					        float(-m.m02), float(-m.m12), float(m.m22), 0.f,
					        float(m.m03), float(m.m13), float(-m.m23), 1.f};
				}

				std::shared_ptr<Skeleton> ImportRig(const ufbx_scene& scene)
				{
					if (!scene.skin_deformers.count)
					{
						return {};
					}
					auto rig = std::make_shared<Skeleton>();
					for (auto node : scene.nodes)
					{
						auto& b = rig->bones.emplace_back();
						b.name.assign(node->name.data, node->name.length);
						b.parent = node->parent ? node->parent->typed_id : Skeleton::kNone;
						const auto& t = node->local_transform;
						b.position = {float(t.translation.x), float(t.translation.y), float(-t.translation.z)};
						b.scale = {float(t.scale.x), float(t.scale.y), float(t.scale.z)};
						b.rotation = {float(-t.rotation.x), float(-t.rotation.y), float(t.rotation.z), float(t.rotation.w)};
					}
					for (auto skin : scene.skin_deformers)
					{
						Require(skin->skinning_method == UFBX_SKINNING_METHOD_LINEAR ||
						        skin->skinning_method == UFBX_SKINNING_METHOD_RIGID, "Expected linear FBX skinning");
						auto& joints = rig->skins.emplace_back();
						for (auto cluster : skin->clusters)
						{
							Require(cluster->bone_node, "Missing FBX joint");
							joints.push_back({cluster->bone_node->typed_id, ConvertMatrix(cluster->geometry_to_bone)});
						}
					}
					for (auto stack : scene.anim_stacks)
					{
						ufbx_bake_opts options{};
						options.trim_start_time = true;
						options.resample_rate = 60;
						options.temp_allocator.memory_limit = kMaxBytes;
						options.result_allocator.memory_limit = kMaxBytes;
						std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)> baked(
						    ufbx_bake_anim(&scene, stack->anim, &options, nullptr), ufbx_free_baked_anim);
						Require(bool(baked), "FBX animation bake failed");
						auto& clip = rig->clips.emplace_back();
						clip.name.assign(stack->name.data, stack->name.length);
						for (const auto& node : baked->nodes)
						{
							auto add = [&](Skeleton::Path path, const auto& keys)
							{
								if (!keys.count)
								{
									return;
								}
								auto& track = clip.tracks.emplace_back();
								track.bone = node.typed_id;
								track.path = path;
								track.step = 0;
								for (const auto& key : keys)
								{
									const auto& v = key.value;
									XMFLOAT4 value{float(v.x), float(v.y), float(v.z), 0};
									if constexpr (requires { v.w; })
									{
										value = {-value.x, -value.y, value.z, float(v.w)};
									}
									else if (path == Skeleton::Path::Translation)
									{
										value.z = -value.z;
									}
									const float time = (std::max)(0.f, float(key.time));
									if (!track.keys.empty() && time == track.keys.back().seconds)
									{
										track.keys.back().value = value;
									}
									else
									{
										track.keys.push_back({time, value});
									}
								}
							};
							add(Skeleton::Path::Translation, node.translation_keys);
							add(Skeleton::Path::Rotation, node.rotation_keys);
							add(Skeleton::Path::Scale, node.scale_keys);
						}
					}
					return rig;
				}

				std::shared_ptr<Mesh> Triangles(const ufbx_mesh& src, const ufbx_mesh_part& part, bool flip)
				{
					auto mesh = std::make_shared<Mesh>();
					Require(part.num_triangles <= kMaxBytes / (3 * sizeof(Vertex)), "Mesh too large");
					std::vector<UINT> corners(src.max_face_triangles * 3);
					for (auto face : part.face_indices)
					{
						const auto polygon = src.faces[face];
						if (polygon.num_indices < 3)
						{
							continue;
						}
						const size_t count = ufbx_triangulate_face(corners.data(), corners.size(), &src, polygon);
						Require(count > 0, "Polygon triangulation failed");
						for (size_t i = 0; i < count * 3; ++i)
						{
							const auto k = corners[i];
							auto p = ufbx_get_vertex_vec3(&src.vertex_position, k);
							auto n = ufbx_get_vertex_vec3(&src.vertex_normal, k);
							Vertex v;
							v.position = {float(p.x), float(p.y), float(-p.z)};
							v.normal = {float(n.x), float(n.y), float(-n.z)};
							if (src.vertex_uv.exists)
							{
								auto uv = ufbx_get_vertex_vec2(&src.vertex_uv, k);
								v.uv = {float(uv.x), 1 - float(uv.y)};
							}
							if (src.vertex_color.exists)
							{
								auto c = ufbx_get_vertex_vec4(&src.vertex_color, k);
								v.color = {float(c.x), float(c.y), float(c.z), float(c.w)};
							}
							if (src.skin_deformers.count)
							{
								const auto& skin = *src.skin_deformers[0];
								const auto vertex = src.vertex_indices[k];
								Require(vertex < skin.vertices.count, "Missing FBX skin vertex");
								const auto& binding = skin.vertices[vertex];
								UINT ids[4]{};
								float weights[4]{};
								float total = 0;
								for (UINT j = 0; j < (std::min)(binding.num_weights, 4u); ++j)
								{
									const auto& w = skin.weights[binding.weight_begin + j];
									ids[j] = w.cluster_index;
									weights[j] = float(w.weight);
									total += weights[j];
								}
								Require(total > 0, "Unweighted FBX vertex");
								for (auto& w : weights)
								{
									w /= total;
								}
								mesh->influences.push_back({XMUINT4(ids), XMFLOAT4(weights)});
							}
							mesh->indices.push_back(UINT(mesh->vertices.size()));
							mesh->vertices.push_back(v);
						}
					}
					if (flip)
					{
						for (size_t i = 0; i < mesh->indices.size(); i += 3)
						{
							std::swap(mesh->indices[i + 1], mesh->indices[i + 2]);
						}
					}
					return mesh;
				}
			}

			Nodes LoadScene(const fs::path& path, const Bytes& bytes, bool obj)
			{
				auto directory = path.parent_path();
				ufbx_load_opts opts{};
				opts.file_format = obj ? UFBX_FILE_FORMAT_OBJ : UFBX_FILE_FORMAT_FBX;
				opts.target_axes = ufbx_axes_right_handed_y_up;
				opts.obj_axes = ufbx_axes_right_handed_y_up;
				opts.target_unit_meters = 1;
				opts.obj_unit_meters = 1;
				opts.generate_missing_normals = true;
				opts.use_blender_pbr_material = true;
				opts.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
				opts.load_external_files = obj;
				opts.open_file_cb.fn = OpenMtl;
				opts.open_file_cb.user = &directory;
				opts.temp_allocator.memory_limit = kMaxBytes;
				opts.result_allocator.memory_limit = kMaxBytes;
				ufbx_error error{};
				std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(
				    ufbx_load_memory(bytes.data(), bytes.size(), &opts, &error), ufbx_free_scene);
				if (!scene)
				{
					char message[512]{};
					ufbx_format_error(message, sizeof(message), &error);
					throw std::runtime_error(message);
				}
				auto rig = ImportRig(*scene);
				Nodes nodes;
				std::map<const ufbx_material*, std::shared_ptr<Surface>> materials;
				std::map<std::tuple<uint32_t, UINT, uint32_t, bool>, std::shared_ptr<Mesh>> meshes;
				for (auto node : scene->nodes)
				{
					auto src = node->mesh;
					if (!src)
					{
						continue;
					}
					Require(src->skin_deformers.count <= 1, "Multiple FBX skin deformers");
					auto local = std::make_shared<XMFLOAT4X4>(ConvertMatrix(node->geometry_to_world));
					UINT skin = Skeleton::kNone;
					if (src->skin_deformers.count)
					{
						skin = src->skin_deformers[0]->typed_id;
						XMStoreFloat4x4(local.get(), XMMatrixIdentity());
					}
					const bool flip = XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(local.get()))) > 0;
					for (const auto& part : src->material_parts)
					{
						if (!part.num_triangles)
						{
							continue;
						}
						auto mat = part.index < node->materials.count ? node->materials[part.index] : nullptr;
						auto& surface = materials[mat];
						if (!surface)
						{
							surface = MakeSurface(directory, mat);
						}
						auto& mesh = meshes[{src->element_id, part.index, mat ? mat->element_id : UINT_MAX, flip}];
						if (!mesh)
						{
							mesh = Triangles(*src, part, flip);
							mesh->material = surface;
						}
						nodes.push_back({std::string(node->name.data, node->name.length), mesh, local, skin, rig});
					}
				}
				return nodes;
			}
		}
	}
}
