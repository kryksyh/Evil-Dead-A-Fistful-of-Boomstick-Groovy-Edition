#pragma once
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

#include "art_catalog.h"

// Identifies original UI and particle artwork even when it uses its native texture.
// Returns the number of added mip levels, or zero when using the original view.
unsigned upscale_game_texture(ID3D11Device *device, ID3D11DeviceContext *context,
                        unsigned width, unsigned height, unsigned color, unsigned mipLevels,
                        const uint8_t *pixels, unsigned bytes, const uint8_t *palette, bool enhanced, bool &switchable, UiSprite &sprite,
                        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> &view,
                        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> &remapIcons,
                        bool ps, bool &controllerArt);
