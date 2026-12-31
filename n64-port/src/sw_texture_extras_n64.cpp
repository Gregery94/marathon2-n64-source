/*
 * RenderMain/SW_Texture_Extras.cpp on the N64: per-texture opacity settings
 * (MML "software" section) for Aleph One's software renderer, which the RDP
 * renderer (Rasterizer_N64.cpp) replaces. The same interface, doing nothing:
 * no texture has extras. Saves ~22 KB of code (RAM on the N64).
 *
 * Licensed like Aleph One: GPL v3 or later.
 */
#include "SW_Texture_Extras.h"

void SW_Texture::build_opac_table() {}
SW_Texture *SW_Texture_Extras::AddTexture(shape_descriptor) { return nullptr; }
SW_Texture *SW_Texture_Extras::GetTexture(shape_descriptor) { return nullptr; }
void SW_Texture_Extras::Load(short) {}
void SW_Texture_Extras::Unload(short) {}
void SW_Texture_Extras::Reset() {}
void reset_mml_software() {}
class InfoTree;
void parse_mml_software(const InfoTree &) {}
