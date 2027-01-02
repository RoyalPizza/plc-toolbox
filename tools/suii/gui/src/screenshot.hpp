#pragma once

#include <d3d11.h>

// Saves what is in the swap chain's back buffer as a BMP. Call between drawing and Present.
// Returns false, with the reason in the log, if it can't.
bool screenshot_save(ID3D11Device* device, ID3D11DeviceContext* context,
                     IDXGISwapChain* swap_chain, const char* path);
