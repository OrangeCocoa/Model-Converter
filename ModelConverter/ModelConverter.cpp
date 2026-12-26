#include "ModelImport.h"
#include <cstdio>
#include <string_view>

namespace
{
	bool Convert(const std::filesystem::path& source, const std::filesystem::path& destination)
	{
		std::string error;
		if (!Prizm::Graphics::ConvertToPzm(source, destination, error))
		{
			std::fprintf(stderr, "Conversion failed (%ls): %s\n", source.c_str(), error.c_str());
			return false;
		}
		std::wprintf(L"PZM: %ls\n", destination.c_str());
		return true;
	}
}

int wmain(int argc, wchar_t** argv)
{
	if (argc == 4 && std::wstring_view(argv[1]) == L"-o")
	{
		return Convert(argv[3], argv[2]) ? 0 : 1;
	}
	if (argc < 2 || std::wstring_view(argv[1]) == L"-o")
	{
		std::fprintf(stderr, "ModelConverter input...  |  ModelConverter -o output.pzm input\n");
		return 2;
	}
	bool ok = true;
	for (int i = 1; i < argc; ++i)
	{
		std::filesystem::path input(argv[i]);
		auto output = input;
		const bool isPzm = _wcsicmp(input.extension().c_str(), L".pzm") == 0;
		output.replace_extension(isPzm ? L".converted.pzm" : L".pzm");
		ok = Convert(input, output) && ok;
	}
	return ok ? 0 : 1;
}
