#include "engine/render/dungeon_kit.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include <SDL.h>

#include "engine/clx_sprite.hpp"
#include "engine/load_cel.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/dun_render.hpp"
#include "engine/render/town_bake.hpp"
#include "engine/surface.hpp"
#include "levels/gendung.h"
#include "lighting.h"
#include "objects.h"
#include "platform/android/quest_vr_diorama.h"
#include "utils/log.hpp"

namespace devilution {

namespace {

#include "engine/render/dungeon_models.inc"

constexpr float HeightPxPerTile = 39.19F;
constexpr int AtlasW = 4096;
constexpr float TexelsPerTile = 32.0F;
constexpr int TopRes = questvr::DungeonMesh::topRes;
constexpr int TopMargin = 2 * TopRes;              // samples kept around a piece (its parts may reach past it)
constexpr int TopSpan = 2 * TopRes + 2 * TopMargin; // samples per side of a piece's own height map

struct Picture {
	int w = 0, h = 0;
	int x0 = -64, y0 = 0; // map pixel (from the piece's corner) of pixel 0, 0
	std::vector<uint8_t> index, mask;
};

/** What a piece contributes to the level's height map: lowest and highest surface per sample. */
struct TopMap {
	std::vector<uint16_t> low, high;
};

std::shared_ptr<questvr::DungeonMesh> Mesh;
std::vector<uint8_t> PieceUsed;  // megatiles painted so far
std::vector<TopMap> PieceTops;
int KitLevelType = -1;
int KitPalette = -1;
std::vector<uint8_t> LastMap;

/** A group of megatiles shown as one standing picture (map pixels: column 32 (X - Y), row 16 (X + Y)). */
struct Scenery {
	int x0 = 0, y0 = 0, w = 0, h = 0;
	std::vector<uint8_t> index, tile; // palette index and owner (1 + position in tiles; 0 = nothing)
	std::vector<Point> tiles;
	std::vector<std::vector<uint8_t>> ground; // hell, per tile: plain ground over painted bones (64 x 32, 0 = leave)
	int centreX = 0, centreY = 0; // middle of the tiles that carry it
	uint32_t frame = 0;
};
std::vector<Scenery> Sceneries;
std::vector<int16_t> SceneryOf; // per map tile: 1 + index
uint32_t Frame = 0;

/** Megatiles (numbers as in dungeon[][]) of one kind of scenery: 0 = none. */
int SceneryKind(int k)
{
	switch (leveltype) {
	case DTYPE_CATHEDRAL:
		return k == 71 || k == 72 ? 1 : 0;
	case DTYPE_CAVES:
		return (k >= 70 && k <= 75) || k == 79 || k == 80 ? 1 : 0;
	case DTYPE_HELL:
		if (k >= 31 && k <= 38) // stairs up
			return 1;
		if (k >= 39 && k <= 46) // stairs down
			return 2;
		if (k >= 129 && k <= 136) // stairs to town
			return 3;
		return k == 53 || k == 57 || (k >= 95 && k <= 97) ? 100 + k : 0;
	default:
		return 0;
	}
}

/** Hell: what is ground in the scenery's picture (or the fill the game never shows). */
bool IsHellGround(uint8_t index)
{
	return (index >= 32 && index < 64) || index == 80;
}

void PaintTile(Point tile, int firstBlock, std::vector<uint8_t> &index, std::vector<uint8_t> &mask)
{
	const int h = MicroTileLen / 2 * TILE_HEIGHT;
	index.assign(static_cast<size_t>(TILE_WIDTH) * h, 0);
	mask.assign(index.size(), 255);
	const MICROS &m = DPieceMicros[dPiece[tile.x][tile.y]];
	for (std::vector<uint8_t> *buffer : { &index, &mask }) {
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(buffer->data(), TILE_WIDTH, h, 8, TILE_WIDTH, SDL_PIXELFORMAT_INDEX8);
		if (s == nullptr)
			return;
		for (int i = firstBlock; i < MicroTileLen; i++) {
			const LevelCelBlock block { m.mt[i] };
			if (block.hasValue())
				RenderTile(Surface { s }, { (i & 1) * TILE_WIDTH / 2, h - 1 - i / 2 * TILE_HEIGHT }, block, MaskType::Solid, LightTables[0].data());
		}
		SDL_FreeSurface(s);
	}
	for (size_t i = 0; i < index.size(); i++)
		mask[i] = index[i] == mask[i] ? 1 : 0;
}

void BuildScenery()
{
	Sceneries.clear();
	SceneryOf.assign(MAXDUNX * MAXDUNY, 0);
	std::vector<uint8_t> done(DMAXX * DMAXY, 0);
	for (int sy = 0; sy < DMAXY; sy++) {
		for (int sx = 0; sx < DMAXX; sx++) {
			const int kind = SceneryKind(dungeon[sx][sy]);
			if (kind == 0 || done[sy * DMAXX + sx] != 0)
				continue;
			std::vector<Point> megas { { sx, sy } };
			done[sy * DMAXX + sx] = 1;
			for (size_t i = 0; i < megas.size() && kind < 100; i++) {
				for (int dy = -1; dy <= 1; dy++) {
					for (int dx = -1; dx <= 1; dx++) {
						const int x = megas[i].x + dx, y = megas[i].y + dy;
						if (x < 0 || y < 0 || x >= DMAXX || y >= DMAXY || done[y * DMAXX + x] != 0 || SceneryKind(dungeon[x][y]) != kind)
							continue;
						done[y * DMAXX + x] = 1;
						megas.push_back({ x, y });
					}
				}
			}
			if (megas.size() > 16)
				continue;
			Scenery g;
			for (const Point mega : megas)
				for (int j = 0; j < 4; j++)
					g.tiles.push_back({ 16 + mega.x * 2 + (j & 1), 16 + mega.y * 2 + (j >> 1) });
			std::sort(g.tiles.begin(), g.tiles.end(), [](Point a, Point b) { return a.x + a.y != b.x + b.y ? a.x + a.y < b.x + b.y : a.x < b.x; });
			const int tall = MicroTileLen / 2 * TILE_HEIGHT;
			int x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
			for (const Point t : g.tiles) {
				const int left = 32 * (t.x - t.y) - 32, bottom = 16 * (t.x + t.y) + 32;
				x0 = std::min(x0, left);
				x1 = std::max(x1, left + TILE_WIDTH);
				y0 = std::min(y0, bottom - tall);
				y1 = std::max(y1, bottom);
			}
			const int w = x1 - x0, h = y1 - y0;
			std::vector<uint8_t> index(static_cast<size_t>(w) * h, 0), owner(index.size(), 0);
			std::vector<uint8_t> ti, tm;
			const bool hell = leveltype == DTYPE_HELL;
			for (const Point t : g.tiles) {
				if (!hell)
					break;
				PaintTile(t, 0, ti, tm);
				const std::vector<uint8_t> own = ti, ownMask = tm;
				const uint16_t piece = dPiece[t.x][t.y];
				const MegaTile &plain = pMegaTiles[6 - 1];
				const uint16_t micros[4] = { plain.micro1, plain.micro2, plain.micro3, plain.micro4 };
				dPiece[t.x][t.y] = SDL_SwapLE16(micros[(t.x & 1) + (t.y & 1) * 2]);
				PaintTile(t, 0, ti, tm);
				dPiece[t.x][t.y] = piece;
				std::vector<uint8_t> ground(TILE_WIDTH * TILE_HEIGHT, 0);
				for (size_t i = 0; i < ground.size(); i++) {
					const size_t at = static_cast<size_t>(tall - TILE_HEIGHT) * TILE_WIDTH + i;
					if (tm[at] != 0 && !(ownMask[at] != 0 && own[at] >= 32 && own[at] < 64))
						ground[i] = ti[at];
				}
				g.ground.push_back(std::move(ground));
			}
			for (size_t n = 0; n < g.tiles.size(); n++) {
				const Point t = g.tiles[n];
				PaintTile(t, hell ? 0 : 2, ti, tm);
				const int left = 32 * (t.x - t.y) - 32 - x0, topRow = 16 * (t.x + t.y) + 32 - tall - y0;
				for (int y = 0; y < tall; y++) {
					for (int x = 0; x < TILE_WIDTH; x++) {
						const size_t from = static_cast<size_t>(y) * TILE_WIDTH + x;
						if (tm[from] == 0)
							continue;
						const size_t to = static_cast<size_t>(topRow + y) * w + left + x;
						index[to] = ti[from];
						owner[to] = hell && IsHellGround(ti[from]) ? 0 : static_cast<uint8_t>(n + 1);
					}
				}
			}
			// Loose specks of the ground's own picture are no scenery.
			std::vector<uint8_t> seen(owner.size(), 0);
			std::vector<int> island;
			for (int start = 0; start < w * h; start++) {
				if (owner[start] == 0 || seen[start] != 0)
					continue;
				island.assign(1, start);
				seen[start] = 1;
				for (size_t i = 0; i < island.size(); i++) {
					const int x = island[i] % w, y = island[i] / w;
					const int next[4] = { x > 0 ? island[i] - 1 : -1, x < w - 1 ? island[i] + 1 : -1, y > 0 ? island[i] - w : -1, y < h - 1 ? island[i] + w : -1 };
					for (const int o : next) {
						if (o >= 0 && owner[o] != 0 && seen[o] == 0) {
							seen[o] = 1;
							island.push_back(o);
						}
					}
				}
				if (island.size() < 60)
					for (const int o : island)
						owner[o] = 0;
			}
			int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
			int64_t cx = 0, cy = 0, count = 0;
			for (int y = 0; y < h; y++) {
				for (int x = 0; x < w; x++) {
					const uint8_t o = owner[static_cast<size_t>(y) * w + x];
					if (o == 0)
						continue;
					bx0 = std::min(bx0, x);
					bx1 = std::max(bx1, x);
					by0 = std::min(by0, y);
					by1 = std::max(by1, y);
					const Point t = g.tiles[o - 1];
					cx += 32 * (t.x - t.y);
					cy += 16 * (t.x + t.y) + 16;
					count++;
				}
			}
			if (count == 0)
				continue;
			g.x0 = x0 + bx0;
			g.y0 = y0 + by0;
			g.w = bx1 - bx0 + 1;
			g.h = by1 - by0 + 1;
			g.centreX = static_cast<int>(cx / count);
			g.centreY = static_cast<int>(cy / count);
			for (int y = by0; y <= by1; y++) {
				const size_t row = static_cast<size_t>(y) * w;
				g.index.insert(g.index.end(), index.begin() + row + bx0, index.begin() + row + bx1 + 1);
				g.tile.insert(g.tile.end(), owner.begin() + row + bx0, owner.begin() + row + bx1 + 1);
			}
			Sceneries.push_back(std::move(g));
			for (const Point t : Sceneries.back().tiles)
				SceneryOf[t.x * MAXDUNY + t.y] = static_cast<int16_t>(Sceneries.size());
		}
	}
}

const DungeonKit *CurrentKit()
{
	switch (leveltype) {
	case DTYPE_CATHEDRAL: return &kDungeonKits[0];
	case DTYPE_CATACOMBS: return &kDungeonKits[1];
	case DTYPE_CAVES: return &kDungeonKits[2];
	case DTYPE_HELL: return &kDungeonKits[3];
	default: return nullptr;
	}
}

const char *DoorCel()
{
	switch (leveltype) {
	case DTYPE_CATHEDRAL: return "objects\\l1doors";
	case DTYPE_CATACOMBS: return "objects\\l2doors";
	case DTYPE_CAVES: return "objects\\l3doors";
	default: return nullptr;
	}
}

/** Pixel (0, 0) of a picture lies at column -64, row -(h - 64) of the piece's map position. */
template <typename DrawFn>
Picture Paint(int h, DrawFn &&draw, int w = 128)
{
	Picture pic;
	pic.w = w;
	pic.h = h;
	pic.y0 = -(h - 64);
	pic.index.assign(static_cast<size_t>(pic.w) * h, 0);
	std::vector<uint8_t> other(pic.index.size(), 255);
	SDL_Surface *a = SDL_CreateRGBSurfaceWithFormatFrom(pic.index.data(), pic.w, h, 8, pic.w, SDL_PIXELFORMAT_INDEX8);
	SDL_Surface *b = SDL_CreateRGBSurfaceWithFormatFrom(other.data(), pic.w, h, 8, pic.w, SDL_PIXELFORMAT_INDEX8);
	if (a != nullptr && b != nullptr) {
		draw(Surface { a });
		draw(Surface { b });
	}
	SDL_FreeSurface(a);
	SDL_FreeSurface(b);
	pic.mask.resize(pic.index.size());
	for (size_t i = 0; i < pic.index.size(); i++)
		pic.mask[i] = pic.index[i] == other[i] ? 255 : 0;
	return pic;
}

int PictureHeight()
{
	return MicroTileLen / 2 * TILE_HEIGHT + 32;
}

Picture PaintPiece(int piece)
{
	const int h = PictureHeight();
	const MegaTile &mega = pMegaTiles[piece];
	const uint16_t tiles[4] = { SDL_SwapLE16(mega.micro1), SDL_SwapLE16(mega.micro2), SDL_SwapLE16(mega.micro3), SDL_SwapLE16(mega.micro4) };
	const uint8_t *tbl = LightTables[0].data();
	return Paint(h, [&](const Surface &out) {
		for (int j = 0; j < 4; j++) {
			const int x = j & 1, y = j >> 1;
			const MICROS &m = DPieceMicros[tiles[j]];
			for (int i = 0; i < MicroTileLen; i++) {
				const LevelCelBlock block { m.mt[i] };
				if (!block.hasValue())
					continue;
				const Point pos { 32 + 32 * (x - y) + (i & 1) * 32, h - 32 + 16 * (x + y) - 1 - (i / 2) * TILE_HEIGHT };
				RenderTile(out, pos, block, MaskType::Solid, tbl);
			}
		}
	});
}

/**
 * Stairs: one shape spans several megatiles, so its pieces are painted with the
 * picture of the whole set. Cells hold piece numbers as in dungeon[][] (0 = plain ground).
 */
struct StairSet {
	dungeon_type level;
	uint8_t ground;
	uint8_t w, h;
	uint8_t cells[9];
	uint8_t painted[4]; // pieces that carry the shape
};
constexpr StairSet StairSets[] = {
	{ DTYPE_CATHEDRAL, 13, 3, 3, { 13, 66, 6, 63, 64, 65, 13, 67, 68 }, { 64 } },
	{ DTYPE_CATACOMBS, 3, 2, 2, { 72, 77, 76, 3 }, { 77 } },
	{ DTYPE_CATACOMBS, 3, 2, 2, { 158, 160, 159, 3 }, { 160 } },
	{ DTYPE_CAVES, 7, 2, 2, { 51, 50, 48, 49 }, { 48, 49, 50, 51 } },
	{ DTYPE_CAVES, 7, 2, 2, { 156, 155, 153, 154 }, { 153, 154, 155, 156 } },
};
constexpr int SetPictureW = 640, SetPictureBelow = 192, SetPictureAbove = 128;

const StairSet *FindStairSet(int k)
{
	for (const StairSet &set : StairSets)
		if (set.level == leveltype && std::find(std::begin(set.painted), std::end(set.painted), k) != std::end(set.painted))
			return &set;
	return nullptr;
}

/** The set around piece k; with `only`, that piece's picture alone where k stands, in the same frame. */
Picture PaintSet(const StairSet &set, int k, int only)
{
	const int at = static_cast<int>(std::find(std::begin(set.cells), std::end(set.cells), k) - std::begin(set.cells));
	const int cx = at % set.w, cy = at / set.w;
	const int corner = PictureHeight() - 64 + SetPictureAbove; // row of the piece's corner
	struct Item {
		int x, y;
		uint16_t micros;
	};
	std::vector<Item> items;
	// One row and column of plain ground around the front.
	for (int y = 0; y <= set.h; y++) {
		for (int x = 0; x <= set.w; x++) {
			if (only != 0 && (x != cx || y != cy))
				continue;
			const int piece = only != 0 ? only : x < set.w && y < set.h ? set.cells[y * set.w + x] : set.ground;
			const MegaTile &mega = pMegaTiles[piece - 1];
			const uint16_t micros[4] = { mega.micro1, mega.micro2, mega.micro3, mega.micro4 };
			for (int j = 0; j < 4; j++)
				items.push_back({ (x - cx) * 2 + (j & 1), (y - cy) * 2 + (j >> 1), SDL_SwapLE16(micros[j]) });
		}
	}
	std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.x + a.y != b.x + b.y ? a.x + a.y < b.x + b.y : a.x < b.x; });
	Picture pic = Paint(PictureHeight() + SetPictureAbove + SetPictureBelow, [&](const Surface &out) {
		for (const Item &item : items) {
			const MICROS &m = DPieceMicros[item.micros];
			for (int i = 0; i < MicroTileLen; i++) {
				const LevelCelBlock block { m.mt[i] };
				if (!block.hasValue())
					continue;
				const Point pos { SetPictureW / 2 - 32 + 32 * (item.x - item.y) + (i & 1) * 32, corner + 16 * (item.x + item.y) + 31 - (i / 2) * TILE_HEIGHT };
				RenderTile(out, pos, block, MaskType::Solid, LightTables[0].data());
			}
		}
	}, SetPictureW);
	pic.x0 = -SetPictureW / 2;
	pic.y0 = -corner;
	return pic;
}

Picture PaintDoor(ClxSpriteList doors, int group)
{
	const int h = PictureHeight();
	const ClxSprite sprite = doors[group - 1];
	// The door's tile: (0, 1) for a door in the NW wall, (1, 0) in the NE wall.
	const Point pos { (group == 1 ? 0 : 64) + 32 - sprite.width() / 2, h - 16 - 1 };
	return Paint(h, [&](const Surface &out) { ClxDraw(out, pos, sprite); });
}

void SampleTop(TopMap &map, const DungeonShape &shape, bool rock)
{
	map.low.assign(TopSpan * TopSpan, 0xFFFF);
	map.high.assign(TopSpan * TopSpan, 0);
	for (int i = 0; i < shape.count; i++) {
		const DungeonTri &t = shape.tris[i];
		// Doors, beams, bars and horns are thin: the rim cuts them without a face.
		if (t.group != 0 || (t.flags & (TownBakeNear | TownBakeGhost)) != 0 || (t.cls == TownBakeFrame && (t.flags & TownBakeDonor) == 0))
			continue;
		const bool solidBelow = rock || t.cls == TownBakeOther;
		float extent = 0;
		for (int a = 0; a < 3; a++) {
			const int b = (a + 1) % 3;
			extent = std::max(extent, std::max(std::fabs(t.v[a][0] - t.v[b][0]), std::fabs(t.v[a][1] - t.v[b][1])));
		}
		const int steps = std::max(1, static_cast<int>(std::ceil(extent * TopRes * 2.0F)));
		for (int si = 0; si <= steps; si++) {
			for (int sj = 0; sj <= steps - si; sj++) {
				const float a = static_cast<float>(si) / steps, b = static_cast<float>(sj) / steps, c = 1.0F - a - b;
				const int x = static_cast<int>(std::floor((a * t.v[0][0] + b * t.v[1][0] + c * t.v[2][0]) * TopRes)) + TopMargin;
				const int y = static_cast<int>(std::floor((a * t.v[0][1] + b * t.v[1][1] + c * t.v[2][1]) * TopRes)) + TopMargin;
				if (x < 0 || y < 0 || x >= TopSpan || y >= TopSpan)
					continue;
				const float height = a * t.v[0][2] + b * t.v[1][2] + c * t.v[2][2];
				const uint16_t value = static_cast<uint16_t>(std::max(0.0F, height + 0.5F));
				const size_t at = static_cast<size_t>(y) * TopSpan + x;
				map.high[at] = std::max(map.high[at], value);
				map.low[at] = std::min(map.low[at], solidBelow ? static_cast<uint16_t>(0) : value);
			}
		}
	}
	// Walls standing on the ground have no floor face: what a side face reaches
	// down to is only known at the sides, so spread the lowest value inwards.
	for (int y = 0; y < TopSpan; y++) {
		for (int x = 0; x < TopSpan; x++) {
			const size_t at = static_cast<size_t>(y) * TopSpan + x;
			if (map.high[at] == 0 || map.low[at] == 0)
				continue;
			// The space below an arch starts at its underside, which was sampled as
			// a surface of its own; a lone top face means solid down to the ground.
			if (map.high[at] - map.low[at] < 2)
				map.low[at] = 0;
		}
	}
}

/** Map tiles of the stairs: plain ground where the shape's own picture is printed on the floor (64 x 32, 0 = leave). */
std::vector<std::vector<uint8_t>> StairGround;
std::vector<int16_t> StairGroundOf; // per map tile: 1 + index

/** Height of the surface the game's camera sees at map pixel (col, row), looking no higher than maxH; 0 = the ground. */
int SeenHeight(const std::vector<uint16_t> &top, float col, float row, int maxH, int slack)
{
	constexpr int n = questvr::DungeonMesh::topN;
	for (int h = maxH; h >= 3; h--) {
		const float s = (row + h) / 16.0F, d = col / 32.0F;
		const int x = static_cast<int>((s + d) * 0.5F * TopRes), y = static_cast<int>((s - d) * 0.5F * TopRes);
		if (x < 0 || y < 0 || x >= n || y >= n)
			continue;
		const int high = top[(static_cast<size_t>(y) * n + x) * 2];
		if (high >= h && (slack == 0 || high - h <= slack))
			return h;
	}
	return 0;
}

/** Bakes triangles [first, last) of a shape and appends them as one range. */
void AddRange(const DungeonShape &shape, int first, int last, const Picture &pic, const Picture *donor, const Picture *wall, std::vector<uint8_t> &atlas, int &atlasY, questvr::DungeonRange &closed, questvr::DungeonRange *open)
{
	const int n = last - first;
	closed = {};
	if (n <= 0)
		return;
	std::vector<float> pos(static_cast<size_t>(n) * 9), nrm(static_cast<size_t>(n) * 3), uv(static_cast<size_t>(n) * 6);
	std::vector<uint16_t> part(n);
	std::vector<uint8_t> cls(n), flags(n);
	for (int i = 0; i < n; i++) {
		const DungeonTri &t = shape.tris[first + i];
		float e[2][3];
		for (int k = 0; k < 3; k++)
			for (int c = 0; c < 3; c++)
				pos[static_cast<size_t>(i) * 9 + k * 3 + c] = t.v[k][c];
		for (int k = 0; k < 2; k++)
			for (int c = 0; c < 3; c++)
				e[k][c] = (t.v[k + 1][c] - t.v[0][c]) / (c == 2 ? HeightPxPerTile : 1.0F);
		nrm[static_cast<size_t>(i) * 3 + 0] = e[0][1] * e[1][2] - e[0][2] * e[1][1];
		nrm[static_cast<size_t>(i) * 3 + 1] = e[0][2] * e[1][0] - e[0][0] * e[1][2];
		nrm[static_cast<size_t>(i) * 3 + 2] = e[0][0] * e[1][1] - e[0][1] * e[1][0];
		part[i] = t.part;
		cls[i] = t.cls;
		flags[i] = t.flags;
	}
	TownBakeInput in {};
	in.triCount = n;
	in.pos = pos.data();
	in.normal = nrm.data();
	in.part = part.data();
	in.cls = cls.data();
	in.flags = flags.data();
	in.paintIndex = pic.index.data();
	in.paintMask = pic.mask.data();
	in.paintW = pic.w;
	in.paintH = pic.h;
	in.paintX0 = pic.x0;
	in.paintY0 = pic.y0;
	in.texelsPerTile = TexelsPerTile;
	if (donor != nullptr) {
		in.donorIndex = donor->index.data();
		in.donorMask = donor->mask.data();
	}
	if (wall != nullptr) {
		in.wallIndex = wall->index.data();
		in.wallMask = wall->mask.data();
	}
	atlasY = TownBake(in, AtlasW, atlasY, atlas, uv.data());
	auto emit = [&](questvr::DungeonRange &range, auto &&vertex) {
		range.first = static_cast<int>(Mesh->vertices.size() / 5);
		range.count = 0;
		for (int i = 0; i < n; i++) {
			if ((shape.tris[first + i].flags & TownBakeGhost) != 0)
				continue; // only there to hide what lies behind it in the picture
			range.count += 3;
			for (int k = 0; k < 3; k++) {
				const float *v = vertex(i, k);
				const float out[5] = { v[0], v[1], v[2], uv[static_cast<size_t>(i) * 6 + k * 2], uv[static_cast<size_t>(i) * 6 + k * 2 + 1] };
				Mesh->vertices.insert(Mesh->vertices.end(), out, out + 5);
			}
		}
	};
	emit(closed, [&](int i, int k) { return shape.tris[first + i].v[k]; });
	if (open != nullptr)
		emit(*open, [&](int i, int k) { return shape.open[first + i - shape.openFirst][k]; });
}

void BuildKit(const DungeonKit &kit)
{
	const uint32_t start = SDL_GetTicks();
	Mesh = std::make_shared<questvr::DungeonMesh>();
	Mesh->pieces.resize(kit.pieceCount);
	PieceTops.assign(kit.pieceCount, {});
	std::vector<uint8_t> atlas;
	int atlasY = 0, painted = 0;
	Picture donor, wall;
	if (kit.donor > 0)
		donor = PaintPiece(kit.donor - 1);
	if (kit.wall > 0)
		wall = PaintPiece(kit.wall - 1);
	Picture doorPics[2];
	if (const char *cel = DoorCel(); cel != nullptr) {
		const OwnedClxSpriteList doors = LoadCel(cel, 64);
		for (int g = 0; g < 2; g++)
			doorPics[g] = PaintDoor(ClxSpriteList { doors }, g + 1);
	}
	for (int k = 0; k < kit.pieceCount; k++) {
		if (PieceUsed[k] == 0 || kit.pieces[k] < 0)
			continue;
		const DungeonShape &shape = kit.shapes[kit.pieces[k]];
		const StairSet *set = FindStairSet(k + 1);
		const Picture pic = set != nullptr ? PaintSet(*set, k + 1, 0) : PaintPiece(k);
		Picture setDonor, setWall;
		if (set != nullptr && kit.donor > 0)
			setDonor = PaintSet(*set, k + 1, kit.donor);
		if (set != nullptr && kit.wall > 0)
			setWall = PaintSet(*set, k + 1, kit.wall);
		questvr::DungeonPiece &piece = Mesh->pieces[k];
		piece.used = true;
		AddRange(shape, 0, shape.openFirst, pic, kit.donor > 0 ? (set != nullptr ? &setDonor : &donor) : nullptr, kit.wall > 0 ? (set != nullptr ? &setWall : &wall) : nullptr, atlas, atlasY, piece.fixed, nullptr);
		for (int first = shape.openFirst; first < shape.count;) {
			int last = first;
			const int group = shape.tris[first].group;
			while (last < shape.count && shape.tris[last].group == group)
				last++;
			AddRange(shape, first, last, doorPics[group - 1], nullptr, nullptr, atlas, atlasY, piece.leaf[group - 1][0], &piece.leaf[group - 1][1]);
			first = last;
		}
		SampleTop(PieceTops[k], shape, leveltype == DTYPE_CAVES);
		painted++;
	}
	Mesh->atlasW = AtlasW;
	Mesh->atlasH = std::max(1, atlasY);
	Mesh->atlas.assign(static_cast<size_t>(AtlasW) * Mesh->atlasH, 0);
	for (size_t i = 0; i < Mesh->atlas.size() && i * 2 < atlas.size(); i++)
		Mesh->atlas[i] = atlas[i * 2];
	Log("Quest VR: dungeon kit, {} pieces, {} triangles, atlas {}x{}, {} ms", painted, Mesh->vertices.size() / 15, Mesh->atlasW, Mesh->atlasH, SDL_GetTicks() - start);
}

void BuildTops(const DungeonKit &kit)
{
	const int n = questvr::DungeonMesh::topN;
	std::vector<uint16_t> &top = Mesh->top;
	top.assign(static_cast<size_t>(n) * n * 2, 0);
	for (int my = 0; my < DMAXY; my++) {
		for (int mx = 0; mx < DMAXX; mx++) {
			const int k = dungeon[mx][my] - 1;
			if (k < 0 || k >= kit.pieceCount || PieceTops[k].high.empty())
				continue;
			const TopMap &map = PieceTops[k];
			const int x0 = (16 + mx * 2) * TopRes - TopMargin, y0 = (16 + my * 2) * TopRes - TopMargin;
			for (int y = 0; y < TopSpan; y++) {
				for (int x = 0; x < TopSpan; x++) {
					const uint16_t high = map.high[static_cast<size_t>(y) * TopSpan + x];
					if (high == 0 || x0 + x >= n || y0 + y >= n)
						continue;
					const uint16_t low = map.low[static_cast<size_t>(y) * TopSpan + x];
					uint16_t *dst = &top[(static_cast<size_t>(y0 + y) * n + x0 + x) * 2];
					dst[1] = dst[0] == 0 ? low : std::min(dst[1], low);
					dst[0] = std::max(dst[0], high);
				}
			}
		}
	}
}

/** Finds the stairs on the map: which tiles lift the units standing there, and their plain ground. */
void BuildStairGround()
{
	StairGround.clear();
	StairGroundOf.assign(MAXDUNX * MAXDUNY, 0);
	Mesh->stairs.assign(MAXDUNX * MAXDUNY, 0);
	std::vector<uint8_t> index, mask;
	for (int my = 0; my < DMAXY; my++) {
		for (int mx = 0; mx < DMAXX; mx++) {
			for (const StairSet &set : StairSets) {
				if (set.level != leveltype || mx + set.w > DMAXX || my + set.h > DMAXY)
					continue;
				bool here = true;
				for (int i = 0; i < set.w * set.h && here; i++)
					here = set.cells[i] == set.ground || set.cells[i] == 6 || dungeon[mx + i % set.w][my + i / set.w] == set.cells[i];
				if (!here)
					continue;
				for (int ty = 0; ty < set.h * 2; ty++) {
					for (int tx = 0; tx < set.w * 2; tx++) {
						const Point tile { 16 + mx * 2 + tx, 16 + my * 2 + ty };
						Mesh->stairs[tile.x * MAXDUNY + tile.y] = 1;
						const MegaTile &plain = pMegaTiles[set.ground - 1];
						const uint16_t micros[4] = { plain.micro1, plain.micro2, plain.micro3, plain.micro4 };
						const uint16_t piece = dPiece[tile.x][tile.y];
						dPiece[tile.x][tile.y] = SDL_SwapLE16(micros[(tx & 1) + (ty & 1) * 2]);
						PaintTile(tile, 0, index, mask);
						dPiece[tile.x][tile.y] = piece;
						std::vector<uint8_t> ground(TILE_WIDTH * TILE_HEIGHT, 0);
						const int tall = MicroTileLen / 2 * TILE_HEIGHT;
						bool any = false;
						for (int y = 0; y < TILE_HEIGHT; y++) {
							for (int x = 0; x < TILE_WIDTH; x++) {
								const size_t from = static_cast<size_t>(tall - TILE_HEIGHT + y) * TILE_WIDTH + x;
								const float col = 32.0F * (tile.x - tile.y) - 32 + x + 0.5F, row = 16.0F * (tile.x + tile.y) + y + 0.5F;
								if (mask[from] == 0 || SeenHeight(Mesh->top, col, row, 95, 0) == 0)
									continue;
								ground[static_cast<size_t>(y) * TILE_WIDTH + x] = index[from];
								any = true;
							}
						}
						if (!any)
							continue;
						StairGround.push_back(std::move(ground));
						StairGroundOf[tile.x * MAXDUNY + tile.y] = static_cast<int16_t>(StairGround.size());
					}
				}
			}
		}
	}
}

} // namespace

bool DungeonKitActive()
{
	return Mesh != nullptr && KitLevelType == leveltype;
}

bool DrawDungeonScenery(const Surface &out, Point tile, Point position, const std::function<void()> &printFloor)
{
	if (!DungeonKitActive() || !InDungeonBounds(tile) || SceneryOf.size() != MAXDUNX * MAXDUNY)
		return false;
	const int which = SceneryOf[tile.x * MAXDUNY + tile.y];
	if (which == 0)
		return false;
	printFloor();
	if (leveltype == DTYPE_HELL) {
		// Bones painted on the ground belong to the standing picture: plain ground instead.
		const auto &light = LightTables[std::min<int>(dLight[tile.x][tile.y], 15)];
		const Scenery &here = Sceneries[which - 1];
		const size_t n = std::find(here.tiles.begin(), here.tiles.end(), tile) - here.tiles.begin();
		for (int y = 0; n < here.ground.size() && y < TILE_HEIGHT; y++) {
			for (int x = 0; x < TILE_WIDTH; x++) {
				const uint8_t index = here.ground[n][static_cast<size_t>(y) * TILE_WIDTH + x];
				const Point p { position.x + x, position.y - TILE_HEIGHT + 1 + y };
				if (index != 0 && out.InBounds(p))
					out[p] = light[index];
			}
		}
	}
	Scenery &g = Sceneries[which - 1];
	if (g.frame == Frame)
		return true;
	g.frame = Frame;
	bool lit = false;
	for (const Point t : g.tiles)
		lit = lit || dLight[t.x][t.y] < 15;
	if (!lit)
		return true;
	// From the front the picture stands where the game drew it; with the table
	// turned it stands in the middle of its tiles.
	const Displacement toScreen { position.x - (32 * (tile.x - tile.y) - 32), position.y - (16 * (tile.x + tile.y) + 31) };
	const bool front = std::fabs(questvr::BoardTurn()) < 0.3F;
	const int left = front ? g.x0 : g.centreX - g.w / 2;
	const int bottom = front ? g.y0 + g.h : g.centreY + 8;
	questvr::StandeeTarget target;
	if (!questvr::BeginStandee(Point { left, bottom + 16 } + toScreen, g.w, g.h + 16, target, questvr::KindScenery))
		return true;
	const int topRow = target.position.y - 16 - g.h;
	for (int y = 0; y < g.h; y++) {
		for (int x = 0; x < g.w; x++) {
			const size_t at = static_cast<size_t>(y) * g.w + x;
			if (g.tile[at] == 0)
				continue;
			const Point t = g.tiles[g.tile[at] - 1];
			const uint8_t level = dLight[t.x][t.y];
			const Point p { target.position.x + x, topRow + y };
			if (level >= 15 || !target.a.InBounds(p))
				continue;
			target.a[p] = target.b[p] = LightTables[level][g.index[at]];
		}
	}
	return true;
}

void PatchStairFloor(const Surface &out, Point tile, Point position)
{
	if (!DungeonKitActive() || !InDungeonBounds(tile) || StairGroundOf.size() != MAXDUNX * MAXDUNY)
		return;
	const int which = StairGroundOf[tile.x * MAXDUNY + tile.y];
	if (which == 0)
		return;
	const std::vector<uint8_t> &ground = StairGround[which - 1];
	const auto &light = LightTables[std::min<int>(dLight[tile.x][tile.y], 15)];
	for (int y = 0; y < TILE_HEIGHT; y++) {
		for (int x = 0; x < TILE_WIDTH; x++) {
			const uint8_t index = ground[static_cast<size_t>(y) * TILE_WIDTH + x];
			const Point p { position.x + x, position.y - TILE_HEIGHT + 1 + y };
			if (index != 0 && out.InBounds(p))
				out[p] = light[index];
		}
	}
}

bool IsDungeonKitTile(Point tile)
{
	if (!DungeonKitActive())
		return false;
	const int mx = (tile.x - 16) / 2, my = (tile.y - 16) / 2;
	if (tile.x < 16 || tile.y < 16 || mx >= DMAXX || my >= DMAXY)
		return false;
	if (Mesh->stairs.size() == MAXDUNX * MAXDUNY && Mesh->stairs[tile.x * MAXDUNY + tile.y] != 0)
		return true;
	const int k = dungeon[mx][my] - 1;
	return k >= 0 && k < static_cast<int>(Mesh->pieces.size()) && Mesh->pieces[k].used;
}

void UpdateDungeonKit()
{
	const DungeonKit *kit = CurrentKit();
	if (kit == nullptr || pMegaTiles == nullptr) {
		if (Mesh != nullptr) {
			Mesh = nullptr;
			KitLevelType = -1;
			LastMap.clear();
			questvr::SetDungeonMesh(nullptr);
		}
		return;
	}
	if (KitLevelType != leveltype) {
		KitLevelType = leveltype;
		PieceUsed.assign(kit->pieceCount, 0);
		Mesh = nullptr;
		LastMap.clear();
	}
	// New pieces (another level, a wall that opened, a quest) are painted when they first appear.
	bool missing = Mesh == nullptr;
	for (int mx = 0; mx < DMAXX; mx++) {
		for (int my = 0; my < DMAXY; my++) {
			const int k = dungeon[mx][my] - 1;
			if (k >= 0 && k < kit->pieceCount && PieceUsed[k] == 0) {
				PieceUsed[k] = 1;
				missing = missing || kit->pieces[k] >= 0;
			}
		}
	}
	const uint8_t *map = &dungeon[0][0];
	const bool changed = LastMap.size() != sizeof(dungeon) || std::memcmp(LastMap.data(), map, sizeof(dungeon)) != 0;
	if (missing)
		BuildKit(*kit);
	else if (changed)
		Mesh = std::make_shared<questvr::DungeonMesh>(*Mesh); // the XR thread may still read the old one
	if (missing || changed) {
		LastMap.assign(map, map + sizeof(dungeon));
		BuildScenery();
		BuildTops(*kit);
		questvr::SetDungeonMesh(Mesh);
	}
	Frame++;
	if (missing || changed)
		BuildStairGround();
	// This frame's pieces and doors.
	static std::vector<questvr::DungeonInstance> instances;
	instances.clear();
	for (int my = 0; my < DMAXY; my++) {
		for (int mx = 0; mx < DMAXX; mx++) {
			const int k = dungeon[mx][my] - 1;
			if (k < 0 || k >= kit->pieceCount || !Mesh->pieces[k].used)
				continue;
			const Point tile { 16 + mx * 2, 16 + my * 2 };
			questvr::DungeonInstance inst {};
			inst.piece = static_cast<uint16_t>(k);
			inst.x = static_cast<uint8_t>(tile.x);
			inst.y = static_cast<uint8_t>(tile.y);
			for (int g = 0; g < 2; g++) {
				if (Mesh->pieces[k].leaf[g][0].count == 0)
					continue;
				const Object *door = FindObjectAtPosition(g == 0 ? tile + Displacement { 0, 1 } : tile + Displacement { 1, 0 }, false);
				inst.leaf[g] = door == nullptr || !door->isDoor() ? questvr::LeafNone : door->_oVar4 == 0 ? questvr::LeafClosed : questvr::LeafOpen;
			}
			instances.push_back(inst);
		}
	}
	questvr::SetDungeonFrame(instances, &dLight[0][0], &LightTables[0][0]);
}

} // namespace devilution
