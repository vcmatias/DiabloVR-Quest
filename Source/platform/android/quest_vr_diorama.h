#pragma once
// Quest "diorama" mode: the dungeon view becomes a printed board on a real
// table (passthrough); heroes, NPCs, monsters and objects become paper
// standees and wall columns become upright cards along the tile edges.
// Everything else drawn over the view (menus, speedbook, stores...) floats on
// a transparent sheet above the board.

#include <cstdint>
#include <memory>
#include <vector>

#include <SDL.h>

#include "engine/point.hpp"
#include "engine/surface.hpp"

namespace devilution {
namespace questvr {

/** Palette index the view is cleared to before the menus are drawn (= transparent). */
constexpr uint8_t DioramaKeyIndex = 1;

/** True while the headset is in diorama mode (read by the renderer). */
bool DioramaActive();
void SetDioramaActive(bool active);

/** Start of a world render (view size in pixels): resets the standee atlas. */
void BeginDioramaView(int viewWidth, int viewHeight);

/** The board turned on the table (radians); set by the XR thread every frame. */
void SetBoardTurn(float radians);
float BoardTurn();
/** Whole 45 degree steps of the turn (0..7): units show that many directions round. */
int BoardTurnSteps();

/** Called for every tile drawn: the first one of a frame fixes the map origin on the board. */
void NoteTilePosition(Point tile, Point targetBufferPosition);
/** Light level of the tile being drawn (wall cards in the dark thin out). */
void SetCardLight(int lightTableIndex);

struct StandeeTarget {
	Surface a;      // atlas region pre-filled with index 0
	Surface b;      // same region in the second atlas, pre-filled with 255
	Point position; // where to draw (bottom-left, like ClxDraw)
};

/**
 * Billboard standee (units, objects). renderPos / sprite size are what the
 * renderer would have used on screen. Draw twice (a and b): pixels that match
 * are opaque.
 */
bool BeginStandee(Point renderPos, int spriteWidth, int spriteHeight, StandeeTarget &target, int kind = 0);

/**
 * Upright wall card for one 32 px tile column. columnBottomLeft is the screen
 * position the column would be drawn at; side 1 = left column (NW edge),
 * 2 = right column (NE edge). target.position is the bottom-left for the first
 * micro tile; each further level goes 32 px up.
 */
bool BeginWallColumn(Point columnBottomLeft, int height, int side, StandeeTarget &target, int roofStart = 0, bool flatTop = false, bool front = false, int kind = -1);

/**
 * True when the pixels drawn into a column target form one diamond half (the
 * flat top of a rock mass) rather than a piece of wall such as an arch.
 */
bool LooksLikeFlatTop(const StandeeTarget &target, int side);
/** Forgets the standee created last (its atlas space is not reused). */
void DropLastStandee();

/** The hand cursor (with a held item) drawn on the board; topLeft in view pixels. */
bool BeginOverlay(Point topLeft, int width, int height, StandeeTarget &target);

/** Remembers which standee is the player's own hero (walls in front of it turn translucent). */
void MarkHero(Point renderPos, int spriteWidth, int spriteHeight);

/** Where the controller points: 0 nowhere / gamepad, 1 the board, 2 a floating panel. Set by the XR thread. */
void SetPointerTarget(int target);
int PointerTarget();

/** Cards created for a tile this frame (so overlays such as arches/grates can be added). */
void RememberCard(Point tile, int side, const StandeeTarget &target);
bool FindCard(Point tile, int side, StandeeTarget &target);

/**
 * The world viewport after the dungeon, automap and floor labels were drawn.
 * Copies it as the board, then clears it to DioramaKeyIndex so that whatever
 * is drawn next (menus) can be cut out.
 */
void CaptureBoard(const Surface &viewport, const SDL_Color *palette, bool town);

struct PanelRect {
	int x = 0, y = 0, w = 0, h = 0;
};

/** Main panel and the floating sheet (frame pixel rectangles), set after DrawView. */
/** The rows above the main panel as its floating copy shows them: flask tops, the rest key colour. */
struct MainStrip {
	static constexpr int rows = 16;
	int y = 0, w = 0;
	std::vector<uint8_t> pixels;
};
/** This frame's automap on the key colour, view sized (nullptr: closed). */
void SetDioramaMap(const Surface *map);
/** Where the floating parts lie in the game's picture; left / right: open windows (w = 0: none). */
void SetDioramaPanels(const PanelRect &mainPanel, const PanelRect &sheet, const PanelRect &left, const PanelRect &right, MainStrip strip);

enum StandeeKind : int {
	KindBillboard = 0,
	KindWallLeft = 1,
	KindWallRight = 2,
	KindObject = 3, // billboard; darkness drops out like on walls
	KindItem = 4,   // small standee leaning back on the floor (items, gold)
	KindMissile = 5, // billboard without a printed shadow (spells, arrows)
	KindRoofLeft = 6,  // flat top of a rock mass, lying at wall height
	KindRoofRight = 7,
	KindFrontLeft = 8,  // wall card on the tile's front (SW) edge: solid organic walls (caves, hell)
	KindFrontRight = 9, // front (SE) edge
	KindCursor = 10,    // the game's hand cursor lying on the board, drawn over everything
	KindTownLeft = 11,  // the next tile's back edges below a column (town cards)
	KindTownRight = 12,
	KindNeLineLeft = 13,  // left column carried onto a straight wall line running NE (32 px back)
	KindNwLineRight = 14, // right column carried onto a straight wall line running NW
	KindScenery = 15,     // billboard: a rib cage, altar or cave formation as one picture
};

/** Standee flags. */
constexpr int FlagSeeThrough = 1; // in front of the hero (seen from the game's camera)
constexpr int FlagHouseRoof = 2;  // town house card: roofShift = how far behind its house column's front it stands
constexpr int FlagInBuilding = 4; // a unit standing on a modelled building's ground: drawn over it from the front
constexpr int FlagPastRim = 8;    // town card

constexpr int DarkLevel = 6;       // palette channel at or below this counts as darkness
constexpr int MinLitPercent = 20; // dungeon wall cards with less visible stone are dropped

struct Standee {
	int kind;
	int ax, ay, aw, ah;                 // rectangle in the atlas
	float footX, footY;                 // billboard: foot point; wall: column bottom-left (board pixels)
	float footInRegionX, footInRegionY; // same point inside the atlas rectangle
	int height;                         // wall: column height in pixels
	int roofStart;                      // wall: pixels above the base where the card leans back (0 = upright)
	int flags = 0;                      // FlagSeeThrough...
	int roofShift = 0;                  // town houses (FlagHouseRoof): view pixels behind the front card of the column
	int lift = 0;                       // billboards: height of the step it stands on (view px)
	int light = 0;                      // wall cards: light level of the tile (0 bright .. 15 dark)
};

/**
 * Town buildings as 3D models painted with the game's own picture of them.
 * Map pixels: a map corner (X, Y) lies at column 32 (X - Y), row 16 (X + Y)
 * (the top vertex of tile (X, Y)); heights are view pixels.
 */
struct TownMesh {
	// 8 floats per vertex: column, row, height, flag (1 = seen by the game's
	// camera, + 2 * house), atlas x/y of its colour, atlas x/y where the game's
	// camera sees it. Atlas pixel = map pixel - (atlasX0, atlasY0).
	std::vector<float> vertices;
	std::vector<uint32_t> indices;
	std::vector<float> houses; // per house: footprint column x0, row y0, x1, y1 (map pixels), top height
	int atlasX0 = 0, atlasY0 = 0, atlasW = 0, atlasH = 0;
	std::vector<uint8_t> atlas; // RG: palette index, 255 = the building's art
	// Height of the buildings' tops (view px) over the map, topRes samples per
	// tile, topN x topN, index [y * topN + x] with x, y = map X, Y * topRes.
	// Where a building crosses the board's rim, the rim's wall closes it up to here.
	static constexpr int topRes = 16;
	int topN = 0;
	std::vector<uint16_t> top;
};

/** Town: the building models for this town layout (game thread, on entering the town). */
void SetTownModel(std::shared_ptr<const TownMesh> mesh, std::vector<uint8_t> tileOwner);
/** Town tile under a modelled building (its columns are not printed or carded). */
bool IsTownModelTile(Point tile);

/** Triangles of a dungeon piece: first vertex and vertex count. */
struct DungeonRange {
	int first = 0, count = 0;
};
struct DungeonPiece {
	bool used = false;
	DungeonRange fixed;
	DungeonRange leaf[2][2]; // door leaf in the NW / NE wall, closed / open
};
/** The current level type's 3D pieces, painted with the game's art. */
struct DungeonMesh {
	std::vector<float> vertices; // 5 per vertex: X, Y (tiles from the piece's corner), height (view px), atlas x, y
	std::vector<DungeonPiece> pieces;
	int atlasW = 0, atlasH = 0;
	std::vector<uint8_t> atlas; // palette index
	static constexpr int topRes = 8;
	static constexpr int topN = 112 * topRes;
	std::vector<uint8_t> stairs; // 112 x 112 [x][y]: units stand on the 3D steps here
	std::vector<uint16_t> top; // RG per sample: highest and lowest surface (view px), like TownMesh::top
};
enum DungeonLeaf : uint8_t {
	LeafNone,
	LeafClosed,
	LeafOpen,
};
struct DungeonInstance {
	uint16_t piece;
	uint8_t x, y; // map tile of the piece's corner
	uint8_t leaf[2];
};
void SetDungeonMesh(std::shared_ptr<const DungeonMesh> mesh);
/** This frame's pieces, the tiles' light (112 x 112, [x][y]) and the light tables (16 x 256). */
void SetDungeonFrame(const std::vector<DungeonInstance> &instances, const uint8_t *light, const uint8_t *tables);

struct DioramaFrame {
	bool valid = false; // a game view was captured since the last frame
	bool town = false;  // town: wall cards keep their dark pixels
	int boardW = 0, boardH = 0;
	std::vector<uint32_t> board; // RGBA, row 0 = top
	int atlasW = 0, atlasH = 0;  // atlasH = rows actually used
	std::vector<uint8_t> atlasA, atlasB;
	uint32_t palette[256] = {};
	std::vector<Standee> standees;
	std::vector<uint8_t> sheetMask; // boardW x boardH, 1 = menu pixel, 2/3 = half / double half transparent black
	PanelRect mainPanel, sheet, left, right;
	int stripRows = 0;
	std::vector<uint32_t> map; // the automap, boardW x boardH, on dark glass; empty: closed
	std::vector<uint32_t> strip; // MainStrip in colour, see-through where empty
	// Town buildings.
	std::shared_ptr<const TownMesh> townMesh;
	int townMeshVersion = 0;
	float originX = 0, originY = 0; // board position of map point 0, 0
	// Dungeon pieces.
	std::shared_ptr<const DungeonMesh> dungeonMesh;
	int dungeonMeshVersion = 0;
	std::vector<DungeonInstance> dungeon;
	std::vector<uint8_t> dungeonLight, lightTables;
	// The player's hero this frame (board pixels): tight box and foot row.
	bool heroValid = false;
	float heroBox[4] = {};
	float heroY = 0;
	float heroLift = 0; // on a 3D step this high (view px)
};

/** Game thread, at present time. */
void BuildDioramaFrame(DioramaFrame &out);

} // namespace questvr
} // namespace devilution
