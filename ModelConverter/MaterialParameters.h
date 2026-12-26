#pragma once
#include <DirectXMath.h>

namespace Prizm
{
	struct MaterialParameters
	{
		DirectX::XMFLOAT4 baseColor{1, 1, 1, 1};
		DirectX::XMFLOAT2 uvScale{1, 1};
		DirectX::XMFLOAT2 uvOffset{};
		DirectX::XMFLOAT4 custom[4]{};
	};

}
