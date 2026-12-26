#include "ModelImport.h"
#include <cmath>
#include <map>
#define CGLTF_IMPLEMENTATION
#pragma warning(push)
#pragma warning(disable : 4996)
#include <cgltf.h>
#pragma warning(pop)

namespace Prizm
{
	namespace Graphics
	{
		namespace ModelImport
		{
			using namespace DirectX;
			void LoadBuffers(cgltf_data& data, const fs::path& directory, std::vector<Bytes>& storage)
			{
				storage.resize(data.buffers_count);
				size_t remaining = kMaxBytes;
				for (size_t i = 0; i < data.buffers_count; ++i)
				{
					auto& buffer = data.buffers[i];
					Require(buffer.size && buffer.size <= remaining, "Invalid buffer size");
					remaining -= buffer.size;
					if (buffer.uri)
					{
						storage[i] = Resolve(directory, buffer.uri);
						Require(storage[i].size() >= buffer.size, "Truncated buffer");
						buffer.data = storage[i].data();
					}
					else
					{
						Require(!i && data.bin && data.bin_size >= buffer.size, "Missing GLB chunk");
						buffer.data = const_cast<void*>(data.bin);
					}
				}
				for (size_t i = 0; i < data.buffer_views_count; ++i)
				{
					const auto& v = data.buffer_views[i];
					Require(v.buffer && v.offset <= v.buffer->size && v.size <= v.buffer->size - v.offset &&
					        !v.has_meshopt_compression, "Invalid or compressed buffer view");
				}
				for (size_t i = 0; i < data.accessors_count; ++i)
				{
					const auto& a = data.accessors[i];
					const size_t size = cgltf_calc_size(a.type, a.component_type);
					Require(!a.is_sparse && a.buffer_view && a.count && size && a.stride >= size &&
					        a.offset <= a.buffer_view->size && size <= a.buffer_view->size - a.offset &&
					        a.count - 1 <= (a.buffer_view->size - a.offset - size) / a.stride, "Invalid or sparse accessor");
				}
				Require(cgltf_validate(&data) == cgltf_result_success, "glTF validation failed");
			}

			struct Assets
			{
				fs::path directory;
				std::map<const cgltf_image*, std::shared_ptr<Bytes>> textures;
				std::map<const cgltf_material*, std::shared_ptr<Surface>> materials;
				std::map<const cgltf_primitive*, std::shared_ptr<Mesh>> groups[4];
			};

			std::shared_ptr<Bytes> LoadImage(Assets& assets, const cgltf_image* image)
			{
				Require(image != nullptr, "Missing base color image");
				auto& result = assets.textures[image];
				if (!result)
				{
					result = std::make_shared<Bytes>();
					if (image->buffer_view)
					{
						auto view = image->buffer_view;
						const auto* p = cgltf_buffer_view_data(view);
						result->assign(p, p + view->size);
					}
					else
					{
						Require(image->uri, "Missing image URI");
						*result = Resolve(assets.directory, image->uri);
					}
				}
				return result;
			}

			float Wrap(cgltf_wrap_mode mode)
			{
				return mode == cgltf_wrap_mode_clamp_to_edge ? 1.f : mode == cgltf_wrap_mode_mirrored_repeat ? 2.f : 0.f;
			}

			std::shared_ptr<Surface> MakeMaterial(Assets& assets, const cgltf_material* source)
			{
				auto& material = assets.materials[source];
				if (material)
				{
					return material;
				}
				material = std::make_shared<Surface>();
				auto& p = material->parameters;
				p.custom[0] = {1, 1, -1, 0};
				if (source)
				{
					Require(source->alpha_mode != cgltf_alpha_mode_blend, "BLEND requires transparent sorting");
					const auto& mr = source->pbr_metallic_roughness;
					const auto& color = mr.base_color_factor;
					p.baseColor = {color[0], color[1], color[2], color[3]};
					p.custom[0] = {mr.metallic_factor, mr.roughness_factor,
					               source->alpha_mode == cgltf_alpha_mode_mask ? source->alpha_cutoff : -1.f,
					               source->unlit ? 1.f : 0.f};
					const auto& e = source->emissive_factor;
					p.custom[1] = {e[0], e[1], e[2], 0};
					material->cull = source->double_sided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
					const auto& base = mr.base_color_texture;
					if (base.texture)
					{
						Require(!base.has_transform, "Texture transforms are not supported");
						material->texture = LoadImage(assets, base.texture->image);
						if (auto sampler = base.texture->sampler)
						{
							p.custom[2] = {Wrap(sampler->wrap_s), Wrap(sampler->wrap_t), 0, 0};
						}
					}
				}
				return material;
			}

			void Attribute(const cgltf_accessor* a, size_t index, float* out, size_t components)
			{
				Require(cgltf_num_components(a->type) == components &&
				        cgltf_accessor_read_float(a, index, out, components), "Invalid vertex attribute");
				for (size_t i = 0; i < components; ++i)
				{
					Require(std::isfinite(out[i]), "Non-finite vertex attribute");
				}
			}

			std::shared_ptr<Skeleton> ReadRig(const cgltf_data& data)
			{
				if (!data.skins_count)
				{
					return {};
				}
				auto rig = std::make_shared<Skeleton>();
				const auto flip = XMMatrixScaling(1, 1, -1);
				for (size_t i = 0; i < data.nodes_count; ++i)
				{
					const auto& n = data.nodes[i];
					auto& b = rig->bones.emplace_back();
					b.name = n.name ? n.name : "";
					b.parent = n.parent ? UINT(n.parent - data.nodes) : Skeleton::kNone;
					if (n.has_matrix)
					{
						XMFLOAT4X4 local(n.matrix);
						XMVECTOR scale, rotation, translation;
						Require(XMMatrixDecompose(&scale, &rotation, &translation, flip * XMLoadFloat4x4(&local) * flip),
						        "Unsupported shear in skeleton");
						XMStoreFloat3(&b.scale, scale);
						XMStoreFloat4(&b.rotation, rotation);
						XMStoreFloat3(&b.position, translation);
					}
					else
					{
						b.position = {n.translation[0], n.translation[1], -n.translation[2]};
						b.rotation = {-n.rotation[0], -n.rotation[1], n.rotation[2], n.rotation[3]};
						b.scale = {n.scale[0], n.scale[1], n.scale[2]};
					}
				}
				for (size_t i = 0; i < data.skins_count; ++i)
				{
					const auto& skin = data.skins[i];
					auto& joints = rig->skins.emplace_back();
					const auto inverse = skin.inverse_bind_matrices;
					Require(!inverse || (inverse->type == cgltf_type_mat4 && inverse->count == skin.joints_count),
					        "Invalid inverse bind count");
					for (size_t j = 0; j < skin.joints_count; ++j)
					{
						auto& joint = joints.emplace_back();
						joint.bone = UINT(skin.joints[j] - data.nodes);
						XMStoreFloat4x4(&joint.inverseBind, XMMatrixIdentity());
						if (inverse)
						{
							float matrix[16]{};
							Attribute(inverse, j, matrix, 16);
							XMFLOAT4X4 bind(matrix);
							XMStoreFloat4x4(&joint.inverseBind, flip * XMLoadFloat4x4(&bind) * flip);
						}
					}
				}
				for (size_t i = 0; i < data.animations_count; ++i)
				{
					const auto& anim = data.animations[i];
					auto& clip = rig->clips.emplace_back();
					clip.name = anim.name ? anim.name : "Clip " + std::to_string(i);
					for (size_t j = 0; j < anim.channels_count; ++j)
					{
						const auto& channel = anim.channels[j];
						auto sampler = channel.sampler;
						Require(channel.target_node && sampler && sampler->input && sampler->output &&
						        sampler->input->count == sampler->output->count &&
						        (sampler->interpolation == cgltf_interpolation_type_linear ||
						         sampler->interpolation == cgltf_interpolation_type_step), "Expected LINEAR or STEP track");
						auto& track = clip.tracks.emplace_back();
						track.bone = UINT(channel.target_node - data.nodes);
						track.step = sampler->interpolation == cgltf_interpolation_type_step;
						switch (channel.target_path)
						{
						case cgltf_animation_path_type_translation:
							track.path = Skeleton::Path::Translation;
							break;
						case cgltf_animation_path_type_rotation:
							track.path = Skeleton::Path::Rotation;
							break;
						case cgltf_animation_path_type_scale:
							track.path = Skeleton::Path::Scale;
							break;
						default:
							throw std::runtime_error("Unsupported animation channel");
						}
						for (size_t k = 0; k < sampler->input->count; ++k)
						{
							auto& key = track.keys.emplace_back();
							Attribute(sampler->input, k, &key.seconds, 1);
							float v[4]{};
							bool rotation = track.path == Skeleton::Path::Rotation;
							Attribute(sampler->output, k, v, rotation ? 4 : 3);
							key.value = {rotation ? -v[0] : v[0], rotation ? -v[1] : v[1],
							             track.path == Skeleton::Path::Translation ? -v[2] : v[2], v[3]};
						}
					}
				}
				return rig;
			}

			std::shared_ptr<Mesh> MakeGroup(Assets& assets, const cgltf_primitive& primitive, bool mirror, bool skinned)
			{
				auto& group = assets.groups[mirror + 2 * skinned][&primitive];
				if (group)
				{
					return group;
				}
				Require(primitive.type == cgltf_primitive_type_triangles && !primitive.targets_count &&
				        !primitive.has_draco_mesh_compression, "Expected uncompressed static triangles");
				auto material = MakeMaterial(assets, primitive.material);
				auto pos = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
				auto normal = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
				auto color = cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0);
				int channel = material->texture ? primitive.material->pbr_metallic_roughness.base_color_texture.texcoord : 0;
				auto uv = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, channel);
				Require(pos && pos->count <= kMaxBytes / sizeof(Vertex) && (uv || !material->texture), "Missing position or UV");
				std::vector<Vertex> vertices(pos->count);
				for (size_t i = 0; i < vertices.size(); ++i)
				{
					auto& v = vertices[i];
					float values[4]{};
					Attribute(pos, i, values, 3);
					v.position = {values[0], values[1], -values[2]};
					if (normal)
					{
						Attribute(normal, i, values, 3);
						v.normal = {values[0], values[1], -values[2]};
					}
					if (uv)
					{
						Attribute(uv, i, values, 2);
						v.uv = {values[0], values[1]};
					}
					v.color = {1, 1, 1, 1};
					if (color)
					{
						values[3] = 1;
						Attribute(color, i, values, color->type == cgltf_type_vec3 ? 3 : 4);
						v.color = {values[0], values[1], values[2], values[3]};
					}
				}
				auto accessor = primitive.indices;
				size_t count = accessor ? accessor->count : vertices.size();
				Require(count && count % 3 == 0 && count <= kMaxBytes / sizeof(UINT), "Invalid triangle count");
				std::vector<UINT> indices(count);
				for (size_t i = 0; i < count; ++i)
				{
					const size_t index = accessor ? cgltf_accessor_read_index(accessor, i) : i;
					Require(index < vertices.size(), "Index outside vertex array");
					indices[i] = UINT(index);
				}
				// Convert right-handed CCW triangles to the engine's left-handed clockwise front face.
				if (!mirror)
				{
					for (size_t i = 0; i < count; i += 3)
					{
						std::swap(indices[i + 1], indices[i + 2]);
					}
				}
				group = std::make_shared<Mesh>(std::move(vertices), std::move(indices), material);
				if (skinned)
				{
					auto joints = cgltf_find_accessor(&primitive, cgltf_attribute_type_joints, 0);
					auto weights = cgltf_find_accessor(&primitive, cgltf_attribute_type_weights, 0);
					Require(joints && weights && !cgltf_find_accessor(&primitive, cgltf_attribute_type_joints, 1) &&
					        (joints->component_type == cgltf_component_type_r_8u || joints->component_type == cgltf_component_type_r_16u) &&
					        !joints->normalized, "Expected four JOINTS_0 and WEIGHTS_0 components");
					for (size_t i = 0; i < pos->count; ++i)
					{
						float ids[4], w[4];
						Attribute(joints, i, ids, 4);
						Attribute(weights, i, w, 4);
						float sum = w[0] + w[1] + w[2] + w[3];
						Require(sum > 0 && w[0] >= 0 && w[1] >= 0 && w[2] >= 0 && w[3] >= 0, "Invalid skin weights");
						group->influences.push_back({{UINT(ids[0]), UINT(ids[1]), UINT(ids[2]), UINT(ids[3])},
						                             {w[0] / sum, w[1] / sum, w[2] / sum, w[3] / sum}});
					}
				}
				return group;
			}

			Nodes LoadGltf(const fs::path& path, const Bytes& bytes)
			{
				std::vector<Bytes> storage;
				cgltf_options options{};
				cgltf_data* raw = nullptr;
				Require(cgltf_parse(&options, bytes.data(), bytes.size(), &raw) == cgltf_result_success, "Invalid glTF or GLB");
				std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
				for (size_t i = 0; i < data->extensions_required_count; ++i)
				{
					Require(std::string_view(data->extensions_required[i]) == "KHR_materials_unlit", "Unsupported required extension");
				}
				Assets assets;
				assets.directory = path.parent_path();
				LoadBuffers(*data, assets.directory, storage);
				std::vector<const cgltf_node*> pending;
				const auto scene = data->scene ? data->scene : data->scenes_count ? data->scenes : nullptr;
				if (scene)
				{
					for (size_t i = 0; i < scene->nodes_count; ++i)
					{
						pending.push_back(scene->nodes[i]);
					}
				}
				else
				{
					for (size_t i = 0; i < data->nodes_count; ++i)
					{
						if (!data->nodes[i].parent)
						{
							pending.push_back(data->nodes + i);
						}
					}
				}
				auto rig = ReadRig(*data);
				Nodes next;
				const auto flip = XMMatrixScaling(1, 1, -1);
				for (size_t i = 0; i < pending.size(); ++i)
				{
					Require(pending.size() <= data->nodes_count, "Invalid scene tree");
					auto node = pending[i];
					for (size_t j = 0; j < node->children_count; ++j)
					{
						pending.push_back(node->children[j]);
					}
					if (!node->mesh)
					{
						continue;
					}
					Require(!node->has_mesh_gpu_instancing, "GPU instancing extension unsupported");
					float matrix[16]{};
					cgltf_node_transform_world(node, matrix);
					auto local = std::make_shared<XMFLOAT4X4>(matrix);
					// Joint palettes already map skinned vertices to model space.
					auto transform = node->skin ? XMMatrixIdentity() : flip * XMLoadFloat4x4(local.get()) * flip;
					const float determinant = XMVectorGetX(XMMatrixDeterminant(transform));
					Require(std::isfinite(determinant) && !XMMatrixIsInfinite(transform) && !XMMatrixIsNaN(transform) &&
					        matrix[3] == 0 && matrix[7] == 0 && matrix[11] == 0 && matrix[15] == 1, "Invalid node transform");
					if (determinant == 0)
					{
						continue;
					}
					XMStoreFloat4x4(local.get(), transform);
					for (size_t j = 0; j < node->mesh->primitives_count; ++j)
					{
						auto group = MakeGroup(assets, node->mesh->primitives[j], determinant < 0, node->skin != nullptr);
						next.push_back({node->name ? node->name : "", group, local,
						                node->skin ? UINT(node->skin - data->skins) : Skeleton::kNone, rig});
					}
				}
				return next;
			}
		}
	}
}
