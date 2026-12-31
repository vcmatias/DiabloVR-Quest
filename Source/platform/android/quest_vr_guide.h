#pragma once
// Builds the controller guide panels (one per hand and layer) into an RGBA
// atlas. Portable code: no GL/OpenXR, so it can be previewed on a desktop.

#include <cstdint>
#include <vector>

#include "platform/android/quest_vr_bindings.h"

namespace devilution {
namespace questvr {

struct GuideRect {
	int x, y, w, h;
};

struct GuideAtlas {
	int width = 0;
	int height = 0;
	std::vector<uint32_t> pixels; // premultiplied RGBA (sRGB), row 0 = top
	GuideRect rects[2][LayerCount] {}; // [hand 0=left,1=right][layer]
};

constexpr int GuidePanelW = 560;
constexpr int GuidePanelH = 470;

/** Returns false when the font data could not be parsed. */
bool BuildGuideAtlas(const std::vector<unsigned char> &regularFont, const std::vector<unsigned char> &boldFont, GuideAtlas &out);

} // namespace questvr
} // namespace devilution
