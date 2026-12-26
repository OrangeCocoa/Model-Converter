#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Prizm
{
	namespace Graphics
	{
		struct Skeleton
		{
			static constexpr uint32_t kNone = UINT32_MAX;
			static constexpr uint32_t kMaxJoints = 256;
			struct Bone
			{
				std::string name;
				uint32_t parent = kNone;
				DirectX::XMFLOAT3 position{};
				DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
				DirectX::XMFLOAT3 scale{1, 1, 1};
			};
			struct Joint
			{
				uint32_t bone;
				DirectX::XMFLOAT4X4 inverseBind;
			};
			enum class Path : uint32_t
			{
				Translation,
				Rotation,
				Scale
			};
			struct Key
			{
				float seconds;
				DirectX::XMFLOAT4 value;
			};
			struct Track
			{
				uint32_t bone;
				Path path;
				uint32_t step;
				std::vector<Key> keys;
			};
			struct Clip
			{
				std::string name;
				std::vector<Track> tracks;
				float duration = 0;
			};
			std::vector<Bone> bones;
			std::vector<std::vector<Joint>> skins;
			std::vector<Clip> clips;
			// Derived on import, parents first.
			std::vector<uint32_t> order;
		};

		struct Influence
		{
			DirectX::XMUINT4 joints{};
			DirectX::XMFLOAT4 weights{};
		};
	}
}
