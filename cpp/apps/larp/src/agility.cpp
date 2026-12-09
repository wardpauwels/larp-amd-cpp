// Exports read by the Windows D3D12 loader, using Agility SDK 1.620.2.
#include <cstdint>

extern "C" {
__declspec(dllexport) extern const std::uint32_t D3D12SDKVersion = 620;
__declspec(dllexport) extern const char* const D3D12SDKPath = ".\\D3D12\\";
}
