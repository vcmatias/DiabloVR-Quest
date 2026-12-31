#include "platform/android/quest_vr_diorama.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "engine/palette.h"

namespace devilution {
namespace questvr {
namespace {

std::atomic<bool> gDiorama { false };
std::atomic<float> gBoardTurn { 0.0f };

// The first tile drawn this frame and where it went (fixes the map origin on the board).
bool gTileNoted = false;
Point gNoteTile {}, gNoteScreen {};
int gCardLight = 0;

// Town building models (game thread).
std::shared_ptr<const TownMesh> gTownMesh;
std::vector<uint8_t> gTileOwner; // 112 x 112, building number + 1, 0 = none
int gTownMeshVersion = 0;

// Dungeon pieces (game thread).
std::shared_ptr<const DungeonMesh> gDungeonMesh;
int gDungeonMeshVersion = 0;
std::vector<DungeonInstance> gDungeonInstances;
std::vector<uint8_t> gDungeonLight, gLightTables;

constexpr int AtlasW = 2048;
constexpr int AtlasH = 2048;
constexpr int UnitPad = 8;
constexpr int WallPad = 2;
constexpr int WallHeadroom = 32;

SDL_Surface *gAtlasA = nullptr;
SDL_Surface *gAtlasB = nullptr;
int gShelfX = 0, gShelfY = 0, gShelfH = 0;
std::vector<Standee> gStandees;
std::unordered_map<int, StandeeTarget> gCards;

std::vector<uint8_t> gBoard8;
int gBoardW = 0, gBoardH = 0;
SDL_Color gPalette[256];
bool gCaptured = false;
bool gTown = false;
Surface gViewport; // the live back-buffer viewport (menus are read from it at present time)

PanelRect gMain, gSheet, gLeft, gRight;
MainStrip gStrip;
std::vector<uint8_t> gMap; // automap, gBoardW x gBoardH
std::atomic<int> gPointerTarget { 0 };
struct HeroMark {
	bool valid = false;
	float footX = 0, footY = 0;
	int aw = 0, ah = 0;
} gHero;

bool EnsureAtlas()
{
	if (gAtlasA == nullptr)
		gAtlasA = SDL_CreateRGBSurfaceWithFormat(0, AtlasW, AtlasH, 8, SDL_PIXELFORMAT_INDEX8);
	if (gAtlasB == nullptr)
		gAtlasB = SDL_CreateRGBSurfaceWithFormat(0, AtlasW, AtlasH, 8, SDL_PIXELFORMAT_INDEX8);
	return gAtlasA != nullptr && gAtlasB != nullptr;
}

uint32_t ToRgba(const SDL_Color &c)
{
	return static_cast<uint32_t>(c.r) | (static_cast<uint32_t>(c.g) << 8) | (static_cast<uint32_t>(c.b) << 16) | 0xFF000000u;
}

bool Allocate(int w, int h, SDL_Rect &r)
{
	if (!EnsureAtlas() || w > AtlasW || h > AtlasH)
		return false;
	if (gShelfX + w > AtlasW) {
		gShelfX = 0;
		gShelfY += gShelfH;
		gShelfH = 0;
	}
	if (gShelfY + h > AtlasH)
		return false;
	r = SDL_Rect { gShelfX, gShelfY, w, h };
	gShelfX += w;
	gShelfH = std::max(gShelfH, h);
	for (int y = 0; y < h; y++) {
		std::memset(static_cast<uint8_t *>(gAtlasA->pixels) + (r.y + y) * gAtlasA->pitch + r.x, 0, w);
		std::memset(static_cast<uint8_t *>(gAtlasB->pixels) + (r.y + y) * gAtlasB->pitch + r.x, 255, w);
	}
	return true;
}

} // namespace

bool DioramaActive()
{
	return gDiorama.load(std::memory_order_relaxed);
}

void SetDioramaActive(bool active)
{
	gDiorama.store(active, std::memory_order_relaxed);
}

void BeginDioramaView(int /*viewWidth*/, int /*viewHeight*/)
{
	gShelfX = gShelfY = gShelfH = 0;
	gStandees.clear();
	gCards.clear();
	gHero.valid = false;
	gTileNoted = false;
}

void SetBoardTurn(float radians)
{
	gBoardTurn.store(radians, std::memory_order_relaxed);
}

float BoardTurn()
{
	return gBoardTurn.load(std::memory_order_relaxed);
}

int BoardTurnSteps()
{
	return static_cast<int>(static_cast<long>(BoardTurn() / 0.7853982f)) & 7;
}

void NoteTilePosition(Point tile, Point targetBufferPosition)
{
	if (gTileNoted)
		return;
	gTileNoted = true;
	gNoteTile = tile;
	gNoteScreen = targetBufferPosition;
}

void SetCardLight(int lightTableIndex)
{
	gCardLight = lightTableIndex;
}

void SetTownModel(std::shared_ptr<const TownMesh> mesh, std::vector<uint8_t> tileOwner)
{
	gTownMesh = std::move(mesh);
	gTileOwner = std::move(tileOwner);
	gTownMeshVersion++;
}

void SetDungeonMesh(std::shared_ptr<const DungeonMesh> mesh)
{
	gDungeonMesh = std::move(mesh);
	gDungeonMeshVersion++;
	gDungeonInstances.clear();
}

void SetDungeonFrame(const std::vector<DungeonInstance> &instances, const uint8_t *light, const uint8_t *tables)
{
	gDungeonInstances = instances;
	gDungeonLight.assign(light, light + 112 * 112);
	gLightTables.assign(tables, tables + 16 * 256);
}

bool IsTownModelTile(Point tile)
{
	if (gTownMesh == nullptr || tile.x < 0 || tile.y < 0 || tile.x >= 112 || tile.y >= 112 || gTileOwner.size() < 112 * 112)
		return false;
	return gTileOwner[tile.x * 112 + tile.y] != 0;
}

bool BeginStandee(Point renderPos, int spriteWidth, int spriteHeight, StandeeTarget &target, int kind)
{
	// Large objects are drawn once per tile they cover: keep one standee.
	const float fx = static_cast<float>(renderPos.x + spriteWidth / 2), fy = static_cast<float>(renderPos.y - 16);
	for (const Standee &o : gStandees) {
		// Same kind only: a hero standing on barrel remains has the same foot and size.
		if (o.kind == kind && (kind == KindObject || kind == KindItem) && o.footX == fx && o.footY == fy && o.aw == spriteWidth + 2 * UnitPad && o.ah == spriteHeight + 2 * UnitPad)
			return false;
	}
	SDL_Rect r;
	if (!Allocate(spriteWidth + 2 * UnitPad, spriteHeight + 2 * UnitPad, r))
		return false;
	target.a = Surface(gAtlasA, r);
	target.b = Surface(gAtlasB, r);
	target.position = Point { UnitPad, UnitPad + spriteHeight };

	// Feet sit at the centre of the tile diamond, 16 px above the sprite bottom.
	Standee s {};
	s.kind = kind;
	s.ax = r.x;
	s.ay = r.y;
	s.aw = r.w;
	s.ah = r.h;
	s.footX = static_cast<float>(renderPos.x + spriteWidth / 2);
	s.footY = static_cast<float>(renderPos.y - 16);
	s.footInRegionX = static_cast<float>(UnitPad + spriteWidth / 2);
	s.footInRegionY = static_cast<float>(UnitPad + spriteHeight - 16);
	gStandees.push_back(s);
	return true;
}

bool BeginWallColumn(Point columnBottomLeft, int height, int side, StandeeTarget &target, int roofStart, bool flatTop, bool front, int kind)
{
	SDL_Rect r;
	if (!Allocate(32 + 2 * WallPad, height + WallHeadroom + 2 * WallPad, r))
		return false;
	target.a = Surface(gAtlasA, r);
	target.b = Surface(gAtlasB, r);
	target.position = Point { WallPad, WallPad + WallHeadroom + height };

	Standee s {};
	if (kind < 0)
		kind = flatTop ? (side == 1 ? KindRoofLeft : KindRoofRight) : front ? (side == 1 ? KindFrontLeft : KindFrontRight) : (side == 1 ? KindWallLeft : KindWallRight);
	s.kind = kind;
	s.light = gCardLight;
	s.ax = r.x;
	s.ay = r.y;
	s.aw = r.w;
	s.ah = r.h;
	s.footX = static_cast<float>(columnBottomLeft.x);
	s.footY = static_cast<float>(columnBottomLeft.y);
	s.footInRegionX = static_cast<float>(WallPad);
	s.footInRegionY = static_cast<float>(WallPad + WallHeadroom + height);
	s.height = height;
	s.roofStart = roofStart;
	gStandees.push_back(s);
	return true;
}

bool LooksLikeFlatTop(const StandeeTarget &target, int side)
{
	const int w = target.a.w(), h = target.a.h();
	int area = 0, top = h, bottom = -1;
	int spanAt[64] {};
	for (int x = 0; x < w && x < 64; x++) {
		int t = -1, b = -1;
		for (int y = 0; y < h; y++) {
			if (*target.a.at(x, y) != *target.b.at(x, y))
				continue;
			area++;
			if (t < 0)
				t = y;
			b = y;
		}
		if (t >= 0) {
			spanAt[x] = b - t + 1;
			top = std::min(top, t);
			bottom = std::max(bottom, b);
		}
	}
	if (area == 0 || bottom - top + 1 > 36)
		return false;
	if (area < 300 || area > 700)
		return false;
	// The half diamond is thin at its outer tip and full height at the middle seam.
	const int tip = side == 0 ? WallPad + 1 : w - WallPad - 2;
	const int seam = side == 0 ? w - WallPad - 2 : WallPad + 1;
	return spanAt[tip] <= 8 && spanAt[seam] >= 24;
}

void DropLastStandee()
{
	if (!gStandees.empty())
		gStandees.pop_back();
}

bool BeginOverlay(Point topLeft, int width, int height, StandeeTarget &target)
{
	SDL_Rect r;
	if (!Allocate(width + 2 * UnitPad, height + 2 * UnitPad, r))
		return false;
	target.a = Surface(gAtlasA, r);
	target.b = Surface(gAtlasB, r);
	target.position = Point { UnitPad, UnitPad + height - 1 };
	Standee s {};
	s.kind = KindCursor;
	s.ax = r.x;
	s.ay = r.y;
	s.aw = r.w;
	s.ah = r.h;
	s.footX = static_cast<float>(topLeft.x);
	s.footY = static_cast<float>(topLeft.y);
	s.footInRegionX = static_cast<float>(UnitPad);
	s.footInRegionY = static_cast<float>(UnitPad);
	gStandees.push_back(s);
	return true;
}

void MarkHero(Point renderPos, int spriteWidth, int spriteHeight)
{
	gHero.valid = true;
	gHero.footX = static_cast<float>(renderPos.x + spriteWidth / 2);
	gHero.footY = static_cast<float>(renderPos.y - 16);
	gHero.aw = spriteWidth + 2 * UnitPad;
	gHero.ah = spriteHeight + 2 * UnitPad;
}

void SetPointerTarget(int target)
{
	gPointerTarget.store(target, std::memory_order_relaxed);
}

int PointerTarget()
{
	return gPointerTarget.load(std::memory_order_relaxed);
}

void RememberCard(Point tile, int side, const StandeeTarget &target)
{
	gCards[(tile.x * 256 + tile.y) * 2 + side] = target;
}

bool FindCard(Point tile, int side, StandeeTarget &target)
{
	const auto it = gCards.find((tile.x * 256 + tile.y) * 2 + side);
	if (it == gCards.end())
		return false;
	target = it->second;
	return true;
}

void CaptureBoard(const Surface &viewport, const SDL_Color *palette, bool town)
{
	gBoardW = viewport.w();
	gBoardH = viewport.h();
	gBoard8.resize(static_cast<size_t>(gBoardW) * gBoardH);
	for (int y = 0; y < gBoardH; y++) {
		std::memcpy(&gBoard8[static_cast<size_t>(y) * gBoardW], viewport.at(0, y), gBoardW);
		std::memset(viewport.at(0, y), DioramaKeyIndex, gBoardW);
	}
	for (int i = 0; i < 256; i++)
		gPalette[i] = palette[i];
	gViewport = viewport;
	gTown = town;
	gCaptured = true;
}

void SetDioramaMap(const Surface *map)
{
	gMap.clear();
	if (map == nullptr)
		return;
	for (int y = 0; y < map->h(); y++)
		gMap.insert(gMap.end(), map->at(0, y), map->at(0, y) + map->w());
}

void SetDioramaPanels(const PanelRect &mainPanel, const PanelRect &sheet, const PanelRect &left, const PanelRect &right, MainStrip strip)
{
	gMain = mainPanel;
	gSheet = sheet;
	gLeft = left;
	gRight = right;
	gStrip = std::move(strip);
}

void BuildDioramaFrame(DioramaFrame &out)
{
	out.valid = gCaptured;
	if (!gCaptured)
		return;
	gCaptured = false;
	out.town = gTown;
	out.mainPanel = gMain;
	out.sheet = gSheet;
	out.left = gLeft;
	out.right = gRight;

	for (int i = 0; i < 256; i++)
		out.palette[i] = ToRgba(gPalette[i]);
	out.stripRows = gStrip.pixels.empty() ? 0 : MainStrip::rows;
	out.strip.resize(gStrip.pixels.size());
	for (size_t i = 0; i < gStrip.pixels.size(); i++)
		out.strip[i] = gStrip.pixels[i] == DioramaKeyIndex ? 0 : out.palette[gStrip.pixels[i]] | 0xFF000000u;
	out.map.clear();
	if (!gMap.empty() && gMap.size() == static_cast<size_t>(gBoardW) * gBoardH) {
		out.map.resize(gMap.size());
		for (size_t i = 0; i < gMap.size(); i++)
			out.map[i] = gMap[i] == DioramaKeyIndex ? 0xC0050403u : out.palette[gMap[i]] | 0xFF000000u;
	}
	out.boardW = gBoardW;
	out.boardH = gBoardH;
	out.board.resize(gBoard8.size());
	for (size_t i = 0; i < gBoard8.size(); i++)
		out.board[i] = out.palette[gBoard8[i]];

	// Menus drawn over the cleared view: everything that is not the key colour.
	out.sheetMask.assign(static_cast<size_t>(gBoardW) * gBoardH, 0);
	// The game's half transparent boxes (speech, labels) darken the key colour
	// through its blend table: those pixels become translucent black.
	const uint8_t half = paletteTransparencyLookup[0][DioramaKeyIndex];
	const uint8_t half2 = paletteTransparencyLookup[0][half];
	if (gViewport.surface != nullptr && gViewport.w() == gBoardW && gViewport.h() == gBoardH) {
		for (int y = 0; y < gBoardH; y++) {
			const uint8_t *row = gViewport.at(0, y);
			uint8_t *dst = &out.sheetMask[static_cast<size_t>(y) * gBoardW];
			for (int x = 0; x < gBoardW; x++) {
				const uint8_t c = row[x];
				dst[x] = c == DioramaKeyIndex ? 0 : (half != DioramaKeyIndex && c == half) ? 2 : (half2 != half && half2 != DioramaKeyIndex && c == half2) ? 3 : 1;
			}
		}
	}

	auto isWall = [](int kind) {
		return kind == KindWallLeft || kind == KindWallRight || kind == KindFrontLeft || kind == KindFrontRight
		    || kind == KindTownLeft || kind == KindTownRight || kind == KindNeLineLeft || kind == KindNwLineRight;
	};
	// Cards with nothing drawn on them are dropped; in the dark the renderer
	// thins cards out by their light level instead.
	out.standees.clear();
	for (const Standee &s : gStandees) {
		Standee kept = s;
		const bool roof = s.kind == KindRoofLeft || s.kind == KindRoofRight;
		if (!gTown && (isWall(s.kind) || roof) && gAtlasA != nullptr) {
			int opaque = 0, lowest = -1;
			for (int y = s.ay; y < s.ay + s.ah; y++) {
				const uint8_t *ra = static_cast<const uint8_t *>(gAtlasA->pixels) + y * gAtlasA->pitch;
				const uint8_t *rb = static_cast<const uint8_t *>(gAtlasB->pixels) + y * gAtlasB->pitch;
				for (int x = s.ax; x < s.ax + s.aw; x++) {
					if (ra[x] != rb[x])
						continue;
					opaque++;
					lowest = y;
				}
			}
			if (opaque == 0)
				continue;
			// Roof pieces lie at the height where their lowest pixel meets the
			// tile corner, so from the game's camera they cover the same pixels.
			if (roof)
				kept.height = std::max(1, static_cast<int>(s.footInRegionY) - (lowest - s.ay)) + s.roofStart - 1;
		}
		out.standees.push_back(kept);
	}

	// Town buildings: the models and where map point 0, 0 lies on the board
	// this frame. Units standing on a building's ground are marked.
	out.townMesh.reset();
	out.dungeonMesh.reset();
	out.dungeon.clear();
	if (gTileNoted) {
		out.originX = static_cast<float>(gNoteScreen.x + 32) - 32.0f * (gNoteTile.x - gNoteTile.y);
		out.originY = static_cast<float>(gNoteScreen.y - 32) - 16.0f * (gNoteTile.x + gNoteTile.y);
	}
	if (!gTown && gTileNoted && gDungeonMesh != nullptr) {
		out.dungeonMesh = gDungeonMesh;
		out.dungeonMeshVersion = gDungeonMeshVersion;
		out.dungeonLight = gDungeonLight;
		out.lightTables = gLightTables;
		// Units on the stairs stand on the step the game drew them on.
		if (gDungeonMesh->stairs.size() == 112 * 112) {
			constexpr int n = DungeonMesh::topN, res = DungeonMesh::topRes;
			for (Standee &s : out.standees) {
				if (!(s.kind == KindBillboard || s.kind == KindObject || s.kind == KindItem || s.kind == KindMissile))
					continue;
				const float d = (s.footX - out.originX) / 32.0f, row = s.footY - out.originY;
				const int tx = static_cast<int>(std::floor((row / 16.0f + d) * 0.5f)), ty = static_cast<int>(std::floor((row / 16.0f - d) * 0.5f));
				if (tx < 0 || ty < 0 || tx >= 112 || ty >= 112 || gDungeonMesh->stairs[tx * 112 + ty] == 0)
					continue;
				for (int h = 40; h >= 3; h--) {
					const float sum = (row + h) / 16.0f;
					const int x = static_cast<int>((sum + d) * 0.5f * res), y = static_cast<int>((sum - d) * 0.5f * res);
					if (x < 0 || y < 0 || x >= n || y >= n)
						continue;
					const int top = gDungeonMesh->top[(static_cast<size_t>(y) * n + x) * 2];
					if (top >= h && top - h <= 4) {
						s.lift = top;
						break;
					}
				}
			}
		}
		// Pieces that can reach the board and stand in some light.
		for (const DungeonInstance &inst : gDungeonInstances) {
			const float col = out.originX + 32.0f * (inst.x - inst.y), row = out.originY + 16.0f * (inst.x + inst.y);
			if (col < -120 || col > gBoardW + 120 || row < -120 || row > gBoardH + 60)
				continue;
			bool lit = false;
			for (int x = std::max(0, inst.x - 1); x <= std::min(111, inst.x + 2) && !lit; x++)
				for (int y = std::max(0, inst.y - 1); y <= std::min(111, inst.y + 2) && !lit; y++)
					lit = gDungeonLight[x * 112 + y] < 15;
			if (lit)
				out.dungeon.push_back(inst);
		}
	}
	if (gTown && gTileNoted && gTownMesh != nullptr) {
		out.townMesh = gTownMesh;
		out.townMeshVersion = gTownMeshVersion;
		for (Standee &s : out.standees) {
			if (!(s.kind == KindBillboard || s.kind == KindObject || s.kind == KindItem) || gTileOwner.size() < 112 * 112)
				continue;
			const float c = (s.footX - out.originX) / 32.0f, r = (s.footY - 8.0f - out.originY) / 16.0f;
			const int tx = static_cast<int>(std::floor((c + r) * 0.5f)), ty = static_cast<int>(std::floor((r - c) * 0.5f));
			if (tx >= 0 && ty >= 0 && tx < 112 && ty < 112 && gTileOwner[tx * 112 + ty] != 0)
				s.flags |= FlagInBuilding;
		}
	}
	if (gTown) {
		for (Standee &s : out.standees)
			if (isWall(s.kind))
				s.flags |= FlagPastRim;
	}

	// Walls, rock tops and roofs that would hide the hero (seen from the game's
	// camera) turn translucent, like the game's own see-through walls.
	const Standee *hero = nullptr;
	out.heroValid = false;
	if (gHero.valid) {
		for (const Standee &s : out.standees) {
			if (s.kind == KindBillboard && s.footX == gHero.footX && s.footY == gHero.footY && s.aw == gHero.aw && s.ah == gHero.ah) {
				hero = &s;
				break;
			}
		}
	}
	if (hero != nullptr && gAtlasA != nullptr) {
		auto opaque = [](int x, int y) {
			return *(static_cast<const uint8_t *>(gAtlasA->pixels) + y * gAtlasA->pitch + x) == *(static_cast<const uint8_t *>(gAtlasB->pixels) + y * gAtlasB->pitch + x);
		};
		// Tight box of the hero's pixels in view coordinates, with a small margin.
		const int hx0 = static_cast<int>(hero->footX - hero->footInRegionX), hy0 = static_cast<int>(hero->footY - hero->footInRegionY);
		int bx0 = 1 << 20, by0 = 1 << 20, bx1 = -(1 << 20), by1 = -(1 << 20);
		for (int y = 0; y < hero->ah; y++)
			for (int x = 0; x < hero->aw; x++)
				if (opaque(hero->ax + x, hero->ay + y)) {
					bx0 = std::min(bx0, hx0 + x);
					bx1 = std::max(bx1, hx0 + x);
					by0 = std::min(by0, hy0 + y);
					by1 = std::max(by1, hy0 + y);
				}
		constexpr int Margin = 6;
		bx0 -= Margin;
		by0 -= Margin;
		bx1 += Margin;
		by1 += Margin;
		out.heroValid = bx1 >= bx0;
		out.heroBox[0] = static_cast<float>(bx0);
		out.heroBox[1] = static_cast<float>(by0);
		out.heroBox[2] = static_cast<float>(bx1);
		out.heroBox[3] = static_cast<float>(by1);
		out.heroY = hero->footY + 8.0f;
		out.heroLift = static_cast<float>(hero->lift);
		const float heroY = hero->footY + 8.0f; // the standee's depth pull
		for (Standee &s : out.standees) {
			const bool wall = isWall(s.kind);
			const bool slab = s.kind == KindRoofLeft || s.kind == KindRoofRight;
			if (!wall && !slab)
				continue;
			const int sx0 = static_cast<int>(s.footX - s.footInRegionX), sy0 = static_cast<int>(s.footY - s.footInRegionY);
			const int x0 = std::max(bx0, sx0), x1 = std::min(bx1, sx0 + s.aw - 1);
			const int y0 = std::max(by0, sy0), y1 = std::min(by1, sy0 + s.ah - 1);
			bool hides = false;
			for (int x = x0; x <= x1 && !hides; x++) {
				// Board row of the card's foot under this column (walls), or the
				// slab's lift (rock tops lie that far forward).
				const float dx = static_cast<float>(x) - s.footX;
				float base = 0;
				if (s.kind == KindWallLeft)
					base = s.footY - 16 - dx / 2;
				else if (s.kind == KindWallRight)
					base = s.footY - 32 + dx / 2;
				else if (s.kind == KindFrontLeft)
					base = s.footY - 16 + dx / 2;
				else if (s.kind == KindFrontRight)
					base = s.footY - dx / 2;
				else if (s.kind == KindTownLeft)
					base = s.footY + 16 - dx / 2;
				else if (s.kind == KindTownRight)
					base = s.footY + dx / 2;
				else if (s.kind == KindNeLineLeft)
					base = s.footY - 47.5f + dx / 2;
				else if (s.kind == KindNwLineRight)
					base = s.footY - 31.5f - dx / 2;
				for (int y = y0; y <= y1; y++) {
					const float boardY = slab ? static_cast<float>(y + s.height) : base;
					if (boardY > heroY && opaque(s.ax + (x - sx0), s.ay + (y - sy0))) {
						hides = true;
						break;
					}
				}
			}
			if (hides)
				s.flags |= FlagSeeThrough;
		}
	}
	// Wall cards: repeat the outer pixel columns into the pads (cards are drawn
	// one pixel wider so neighbours overlap instead of leaving seams).
	if (gAtlasA != nullptr) {
		for (const Standee &s : out.standees) {
			if (!isWall(s.kind))
				continue;
			for (int y = s.ay; y < s.ay + s.ah; y++) {
				uint8_t *ra = static_cast<uint8_t *>(gAtlasA->pixels) + y * gAtlasA->pitch;
				uint8_t *rb = static_cast<uint8_t *>(gAtlasB->pixels) + y * gAtlasB->pitch;
				const int l = s.ax + WallPad, r = s.ax + WallPad + 31;
				if (ra[l - 1] != rb[l - 1]) {
					ra[l - 1] = ra[l];
					rb[l - 1] = rb[l];
				}
				if (ra[r + 1] != rb[r + 1]) {
					ra[r + 1] = ra[r];
					rb[r + 1] = rb[r];
				}
			}
		}
	}
	int used = 0;
	for (const Standee &s : out.standees)
		used = std::max(used, s.ay + s.ah);
	out.atlasW = AtlasW;
	out.atlasH = used;
	out.atlasA.resize(static_cast<size_t>(AtlasW) * used);
	out.atlasB.resize(static_cast<size_t>(AtlasW) * used);
	if (used > 0 && gAtlasA != nullptr) {
		for (int y = 0; y < used; y++) {
			std::memcpy(&out.atlasA[static_cast<size_t>(y) * AtlasW], static_cast<const uint8_t *>(gAtlasA->pixels) + y * gAtlasA->pitch, AtlasW);
			std::memcpy(&out.atlasB[static_cast<size_t>(y) * AtlasW], static_cast<const uint8_t *>(gAtlasB->pixels) + y * gAtlasB->pitch, AtlasW);
		}
	}
}

} // namespace questvr
} // namespace devilution
