#pragma once
/**
 * @file town_bake.hpp
 *
 * Texture baking for the diorama's 3D town (Quest VR). Each building model is
 * coloured from the game's own painting of that building: a surface point the
 * game's camera sees takes the painting's pixel; points the camera cannot see
 * (backs, sides hidden by other parts, holes in the painting) take the colour of
 * the mirrored point on the other side of the part, or else a patch of the same
 * material (roof, wall, frame, opening) tiled in the surface's own plane.
 *
 * Plain C++ with no game dependencies, so tools can run it on a PC too.
 */

#include <cstdint>
#include <vector>

namespace devilution {

enum TownBakeClass : uint8_t {
	TownBakeWall = 0,
	TownBakeRoof = 1,
	TownBakeFrame = 2,
	TownBakeOpening = 3,
	TownBakeOther = 4,
	TownBakeClassCount = 5,
};

struct TownBakeInput {
	int triCount;
	const float *pos;     ///< triCount * 9: map X, map Y, height in view px (as the game's camera sees it)
	const float *normal;  ///< triCount * 3: outward normal in map X, map Y, up (tiles)
	const uint16_t *part; ///< triCount: model part (for mirroring)
	const uint8_t *cls;   ///< triCount: TownBakeClass
	/** The painting: palette index and art mask (255 = art), w * h, pixel (0, 0) = view (x0, y0). */
	const uint8_t *paintIndex;
	const uint8_t *paintMask;
	int paintW, paintH, paintX0, paintY0;
	const uint8_t *darken; ///< 256-entry palette map for faces turned to the ground, or nullptr
	float texelsPerTile;
	// Dungeon pieces (all optional).
	/** Per triangle: TownBakeFlag bits. */
	const uint8_t *flags = nullptr;
	/** Another piece's picture showing the parts marked TownBakeDonor whole (same frame as `paint`). */
	const uint8_t *donorIndex = nullptr;
	const uint8_t *donorMask = nullptr;
	/** A picture showing plain walls on both back sides, for walls this picture lacks. */
	const uint8_t *wallIndex = nullptr;
	const uint8_t *wallMask = nullptr;
	/** Middle of the round steps (TownBakeSlide). */
	float turnX = 1.5F, turnY = 0.7F;
};

enum TownBakeFlag : uint8_t {
	TownBakePeriodY = 1, ///< wall running along Y: the next piece's wall repeats this one 2 tiles on
	TownBakePeriodX = 2, ///< the same along X
	TownBakeDonor = 4,   ///< column: take what this picture lacks from the donor picture
	TownBakeWallFirst = 8, ///< prefer the wall picture over the piece's own
	TownBakeNear = 16,     ///< thin part (beam, horn): nearest art pixel where it stands in the picture
	TownBakeCentre = 32,   ///< mirror about the piece's centre instead of the part's own
	TownBakeGhost = 64,    ///< not a face of its own: only hides what lies behind it (dropped by the caller)
	TownBakeSlide = 128,   ///< stairs: a hidden point takes the same step further round (with TownBakePeriodX: along X)
};

/**
 * Bakes one building into `atlas` (2 bytes per texel: palette index, mask),
 * `atlasW` wide, starting at row `startY` (the atlas grows as needed).
 * Writes triCount * 6 atlas coordinates (texels) to `uvOut`.
 * @return the first free row after the baked charts.
 */
int TownBake(const TownBakeInput &in, int atlasW, int startY, std::vector<uint8_t> &atlas, float *uvOut);

} // namespace devilution
