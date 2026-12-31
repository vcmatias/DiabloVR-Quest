/**
 * @file scrollrt.cpp
 *
 * Implementation of functionality for rendering the dungeons, monsters and calling other render routines.
 */
#include "engine/render/scrollrt.h"

#include <cstdint>

#include "DiabloUI/ui_flags.hpp"
#include "automap.h"
#include "controls/plrctrls.h"
#include "cursor.h"
#include "dead.h"
#include "doom.h"
#include "engine/backbuffer_state.hpp"
#include "engine/dx.h"
#include "engine/render/clx_render.hpp"
#include "engine/render/dun_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/trn.hpp"
#include "error.h"
#include "gmenu.h"
#include "help.h"
#include "hwcursor.hpp"
#include "init.h"
#include "inv.h"
#include "lighting.h"
#include "minitext.h"
#include "missiles.h"
#include "nthread.h"
#include "options.h"
#include "panels/charpanel.hpp"
#include "plrmsg.h"
#include "qol/chatlog.h"
#include "qol/floatingnumbers.h"
#include "qol/itemlabels.h"
#include "qol/monhealthbar.h"
#include "qol/stash.h"
#include "qol/xpbar.h"
#include "stores.h"
#include "towners.h"
#include "utils/bitset2d.hpp"
#include "utils/display.h"
#include "utils/endian_read.hpp"
#include "utils/log.hpp"
#include "utils/str_cat.hpp"

#ifndef USE_SDL1
#include "controls/touch/renderers.h"
#endif

#ifdef DEVILUTIONX_QUEST_VR
#include <algorithm>
#include <cstring>

#include "engine/palette.h"
#include "utils/paths.h"
#include "engine/render/town_bake.hpp"
#include "engine/render/dungeon_kit.hpp"
#include "platform/android/quest_vr_diorama.h"
#endif

#ifdef _DEBUG
#include "debug.h"
#endif

#ifdef DUN_RENDER_STATS
#include "utils/format_int.hpp"
#endif

namespace devilution {

/**
 * Specifies the current light entry.
 */
int LightTableIndex;

bool AutoMapShowItems;

// DevilutionX extension.
extern void DrawControllerModifierHints(const Surface &out);

bool frameflag;

namespace {

/**
 * @brief Hash algorithm for point
 */
struct PointHash {
	std::size_t operator()(Point const &s) const noexcept
	{
		return s.x ^ (s.y << 1);
	}
};

/**
 * @brief Contains all Missile at rendering position
 */
std::unordered_multimap<Point, Missile *, PointHash> MissilesAtRenderingTile;

/**
 * @brief Could the missile (at the next game tick) collide? This method is a simplified version of CheckMissileCol (for example without random).
 */
#ifdef DEVILUTIONX_QUEST_VR
/**
 * Diorama with the board turned: the sprite of the animation's direction as
 * seen from the viewer's side (k steps of 45 degrees), same frame.
 */
template <typename Sheets>
std::optional<ClxSprite> TurnedFrom(const Sheets &sheets, ClxSpriteList current, int frame, int steps)
{
	for (int d = 0; d < 8; d++) {
		const ClxSpriteList list = sheets[d];
		if (list.data() != current.data())
			continue;
		const ClxSpriteList turned = sheets[((d - steps) % 8 + 8) % 8];
		if (frame >= 0 && static_cast<unsigned>(frame) < turned.numSprites())
			return turned[frame];
		return std::nullopt;
	}
	return std::nullopt;
}

ClxSprite TurnedPlayerSprite(const Player &player)
{
	if (player.previewCelSprite)
		return *player.previewCelSprite;
	const ClxSprite sprite = player.AnimInfo.currentSprite();
	if (!questvr::DioramaActive())
		return sprite;
	const int steps = questvr::BoardTurnSteps();
	if (steps == 0 || !player.AnimInfo.sprites)
		return sprite;
	const int frame = player.AnimInfo.getFrameToUseForRendering();
	for (const PlayerAnimationData &anim : player.AnimationData) {
		if (!anim.sprites)
			continue;
		if (std::optional<ClxSprite> t = TurnedFrom(*anim.sprites, *player.AnimInfo.sprites, frame, steps))
			return *t;
	}
	return sprite;
}

ClxSprite TurnedMonsterSprite(const Monster &monster)
{
	const ClxSprite sprite = monster.animInfo.currentSprite();
	if (!questvr::DioramaActive())
		return sprite;
	const int steps = questvr::BoardTurnSteps();
	if (steps == 0 || !monster.animInfo.sprites)
		return sprite;
	const int frame = monster.animInfo.getFrameToUseForRendering();
	for (const AnimStruct &anim : monster.type().anims) {
		if (!anim.sprites || !anim.sprites->isSheet())
			continue;
		if (std::optional<ClxSprite> t = TurnedFrom(anim.sprites->sheet(), *monster.animInfo.sprites, frame, steps))
			return *t;
	}
	return sprite;
}

/** Diorama: the tile has wall art on levels 1-2 of the given column (0 left, 1 right). */
bool TallSide(Point p, int side)
{
	if (p.x < 0 || p.y < 0 || p.x >= MAXDUNX || p.y >= MAXDUNY)
		return false;
	const MICROS &m = DPieceMicros[dPiece[p.x][p.y]];
	return LevelCelBlock { m.mt[2 + side] }.hasValue() || LevelCelBlock { m.mt[4 + side] }.hasValue();
}

/**
 * Diorama mode: draws a unit into the standee atlas instead of the view.
 * `draw(surface, position)` is called twice (two atlases, transparency trick).
 * Returns true when the unit was diverted.
 */
template <typename DrawFn>
bool DrawAsStandee(Point renderPos, ClxSprite sprite, DrawFn &&draw, int kind = questvr::KindBillboard)
{
	if (!questvr::DioramaActive())
		return false;
	questvr::StandeeTarget target;
	if (questvr::BeginStandee(renderPos, sprite.width(), sprite.height(), target, kind)) {
		draw(target.a, target.position);
		draw(target.b, target.position);
	}
	return true;
}
#endif

bool CouldMissileCollide(Point tile, bool checkPlayerAndMonster)
{
	if (!InDungeonBounds(tile))
		return true;
	if (checkPlayerAndMonster) {
		if (dMonster[tile.x][tile.y] > 0)
			return true;
		if (dPlayer[tile.x][tile.y] > 0)
			return true;
	}

	return IsMissileBlockedByTile(tile);
}

void UpdateMissilePositionForRendering(Missile &m, int progress)
{
	DisplacementOf<int64_t> velocity = m.position.velocity;
	velocity *= progress;
	velocity /= AnimationInfo::baseValueFraction;
	Displacement pixelsTravelled = (m.position.traveled + Displacement { static_cast<int>(velocity.deltaX), static_cast<int>(velocity.deltaY) }) >> 16;
	Displacement tileOffset = pixelsTravelled.screenToMissile();

	// calculcate the future missile position
	m.position.tileForRendering = m.position.start + tileOffset;
	m.position.offsetForRendering = pixelsTravelled + tileOffset.worldToScreen();
}

void UpdateMissileRendererData(Missile &m)
{
	m.position.tileForRendering = m.position.tile;
	m.position.offsetForRendering = m.position.offset;

	const MissileMovementDistribution missileMovement = GetMissileData(m._mitype).movementDistribution;
	// don't calculate missile position if they don't move
	if (missileMovement == MissileMovementDistribution::Disabled || m.position.velocity == Displacement {})
		return;

	int progress = ProgressToNextGameTick;
	UpdateMissilePositionForRendering(m, progress);

	// In some cases this calculcated position is invalid.
	// For example a missile shouldn't move inside a wall.
	// In this case the game logic don't advance the missile position and removes the missile or shows an explosion animation at the old position.
	// For the animation distribution logic this means we are not allowed to move to a tile where the missile could collide, cause this could be a invalid position.

	// If we are still at the current tile, this tile was already checked and is a valid tile
	if (m.position.tileForRendering == m.position.tile)
		return;

	// If no collision can happen at the new tile we can advance
	if (!CouldMissileCollide(m.position.tileForRendering, missileMovement == MissileMovementDistribution::Blockable))
		return;

	// The new tile could be invalid, so don't advance to it.
	// We search the last offset that is in the old (valid) tile.
	// Implementation note: If someone knows the correct math to calculate this without the loop, I would really appreciate it.
	while (m.position.tile != m.position.tileForRendering) {
		progress -= 1;

		if (progress <= 0) {
			m.position.tileForRendering = m.position.tile;
			m.position.offsetForRendering = m.position.offset;
			return;
		}

		UpdateMissilePositionForRendering(m, progress);
	}
}

void UpdateMissilesRendererData()
{
	MissilesAtRenderingTile.clear();

	for (auto &m : Missiles) {
		UpdateMissileRendererData(m);
		MissilesAtRenderingTile.insert(std::make_pair(m.position.tileForRendering, &m));
	}
}

/**
 * @brief Keeps track of which tiles have been rendered already.
 */
Bitset2d<MAXDUNX, MAXDUNY> dRendered;

int lastFpsUpdateInMs;

const char *const PlayerModeNames[] = {
	"standing",
	"walking (1)",
	"walking (2)",
	"walking (3)",
	"attacking (melee)",
	"attacking (ranged)",
	"blocking",
	"getting hit",
	"dying",
	"casting a spell",
	"changing levels",
	"quitting"
};

Rectangle PrevCursorRect;

void BlitCursor(uint8_t *dst, uint32_t dstPitch, uint8_t *src, uint32_t srcPitch, uint32_t srcWidth, uint32_t srcHeight)
{
	for (std::uint32_t i = 0; i < srcHeight; ++i, src += srcPitch, dst += dstPitch) {
		memcpy(dst, src, srcWidth);
	}
}

/**
 * @brief Remove the cursor from the buffer
 */
void UndrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
	BlitCursor(&out[cursor.rect.position], out.pitch(), cursor.behindBuffer, cursor.rect.size.width, cursor.rect.size.width, cursor.rect.size.height);
	PrevCursorRect = cursor.rect;
}

bool ShouldShowCursor()
{
	if (ControlMode == ControlTypes::KeyboardAndMouse)
		return true;
	if (pcurs == CURSOR_TELEPORT)
		return true;
	if (invflag)
		return true;
	if (chrflag && MyPlayer->_pStatPts > 0)
		return true;

	return false;
}

/**
 * @brief Blit CL2 sprite, and apply lighting, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
void ClxDrawLight(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDraw(out, position, clx);
	}
}

/**
 * @brief Blit CL2 sprite, and apply lighting and transparency blending, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
void ClxDrawLightBlended(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawBlendedTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDrawBlended(out, position, clx);
	}
}

/**
 * @brief Save the content behind the cursor to a temporary buffer, then draw the cursor.
 */
void DrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
	if (IsHardwareCursor()) {
		SetHardwareCursorVisible(ShouldShowCursor());
		cursor.rect.size = { 0, 0 };
		return;
	}

	if (pcurs <= CURSOR_NONE || !ShouldShowCursor()) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	Size cursSize = GetInvItemSize(pcurs);
	if (cursSize.width == 0 || cursSize.height == 0) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	constexpr auto Clip = [](int &pos, int &length, int posEnd) {
		if (pos + length <= 0 || pos >= posEnd) {
			pos = 0;
			length = 0;
		} else if (pos < 0) {
			length += pos;
			pos = 0;
		} else if (pos + length > posEnd) {
			length = posEnd - pos;
		}
	};

	// Copy the buffer before the item cursor and its 1px outline are drawn to a temporary buffer.
	const int outlineWidth = !MyPlayer->HoldItem.isEmpty() ? 1 : 0;
	Displacement offset = !MyPlayer->HoldItem.isEmpty() ? Displacement { cursSize / 2 } : Displacement { 0 };
	Point cursPosition = MousePosition - offset;

	Rectangle &rect = cursor.rect;
	rect.position.x = cursPosition.x - outlineWidth;
	rect.size.width = cursSize.width + 2 * outlineWidth;
	Clip(rect.position.x, rect.size.width, out.w());

	rect.position.y = cursPosition.y - outlineWidth;
	rect.size.height = cursSize.height + 2 * outlineWidth;
	Clip(rect.position.y, rect.size.height, out.h());

	if (rect.size.width == 0 || rect.size.height == 0)
		return;

	BlitCursor(cursor.behindBuffer, rect.size.width, &out[rect.position], out.pitch(), rect.size.width, rect.size.height);
	DrawSoftwareCursor(out, cursPosition + Displacement { 0, cursSize.height - 1 }, pcurs);
}

#ifdef DEVILUTIONX_QUEST_VR
/** Diorama: puts the hand (or the held item) on the board instead of the menu sheet. */
bool DrawBoardCursor(const Surface &out)
{
	const int target = questvr::PointerTarget();
	const bool overKey = MousePosition.y >= 0 && MousePosition.y < gnViewportHeight && MousePosition.x >= 0
	    && MousePosition.x < gnScreenWidth && out[MousePosition] == questvr::DioramaKeyIndex;
	if (target == 2 || (target == 0 && !overKey))
		return false;
	if (MousePosition.y >= gnViewportHeight)
		return false;
	DrawnCursor &cursor = GetDrawnCursor();
	cursor.rect.size = { 0, 0 };
	if (pcurs <= CURSOR_NONE || !ShouldShowCursor())
		return true;
	const Size cursSize = GetInvItemSize(pcurs);
	if (cursSize.width == 0 || cursSize.height == 0)
		return true;
	const Displacement offset = !MyPlayer->HoldItem.isEmpty() ? Displacement { cursSize / 2 } : Displacement { 0 };
	const Point topLeft = MousePosition - offset;
	questvr::StandeeTarget t;
	if (questvr::BeginOverlay(topLeft, cursSize.width, cursSize.height, t)) {
		DrawSoftwareCursor(t.a, t.position, pcurs);
		DrawSoftwareCursor(t.b, t.position, pcurs);
	}
	return true;
}
#endif

/**
 * @brief Render a missile sprite
 * @param out Output buffer
 * @param missile Pointer to Missile struct
 * @param targetBufferPosition Output buffer coordinate
 * @param pre Is the sprite in the background
 */
void DrawMissilePrivate(const Surface &out, const Missile &missile, Point targetBufferPosition, bool pre, int lightTableIndex)
{
	if (missile._miPreFlag != pre || !missile._miDrawFlag)
		return;

	const Point missileRenderPosition { targetBufferPosition + missile.position.offsetForRendering - Displacement { missile._miAnimWidth2, 0 } };
	const ClxSprite sprite = (*missile._miAnimData)[missile._miAnimFrame - 1];
#ifdef DEVILUTIONX_QUEST_VR
	if (DrawAsStandee(missileRenderPosition, sprite, [&](const Surface &dst, Point pos) {
		    if (missile._miUniqTrans != 0)
			    ClxDrawTRN(dst, pos, sprite, Monsters[missile._misource].uniqueMonsterTRN.get());
		    else if (missile._miLightFlag)
			    ClxDrawLight(dst, pos, sprite, lightTableIndex);
		    else
			    ClxDraw(dst, pos, sprite);
	    },
	        questvr::KindMissile))
		return;
#endif
	if (missile._miUniqTrans != 0)
		ClxDrawTRN(out, missileRenderPosition, sprite, Monsters[missile._misource].uniqueMonsterTRN.get());
	else if (missile._miLightFlag)
		ClxDrawLight(out, missileRenderPosition, sprite, lightTableIndex);
	else
		ClxDraw(out, missileRenderPosition, sprite);
}

/**
 * @brief Render a missile sprites for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawMissile(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre, int lightTableIndex)
{
	const auto range = MissilesAtRenderingTile.equal_range(tilePosition);
	for (auto it = range.first; it != range.second; it++) {
		DrawMissilePrivate(out, *it->second, targetBufferPosition, pre, lightTableIndex);
	}
}

/**
 * @brief Render a monster sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param monster Monster reference
 */
void DrawMonster(const Surface &out, Point tilePosition, Point targetBufferPosition, const Monster &monster)
{
	if (!monster.animInfo.sprites) {
		Log("Draw Monster \"{}\": NULL Cel Buffer", monster.name());
		return;
	}

	const ClxSprite sprite = TurnedMonsterSprite(monster);

	if (!IsTileLit(tilePosition)) {
		ClxDrawTRN(out, targetBufferPosition, sprite, GetInfravisionTRN());
		return;
	}
	uint8_t *trn = nullptr;
	if (monster.isUnique())
		trn = monster.uniqueMonsterTRN.get();
	if (monster.mode == MonsterMode::Petrified)
		trn = GetStoneTRN();
	if (MyPlayer->_pInfraFlag && LightTableIndex > 8)
		trn = GetInfravisionTRN();
	if (trn != nullptr)
		ClxDrawTRN(out, targetBufferPosition, sprite, trn);
	else
		ClxDrawLight(out, targetBufferPosition, sprite, LightTableIndex);
}

/**
 * @brief Helper for rendering a specific player icon (Mana Shield or Reflect)
 */
void DrawPlayerIconHelper(const Surface &out, MissileGraphicID missileGraphicId, Point position, bool lighting, bool infraVision)
{
	position.x -= GetMissileSpriteData(missileGraphicId).animWidth2;

	const ClxSprite sprite = (*GetMissileSpriteData(missileGraphicId).sprites).list()[0];

	if (!lighting) {
		ClxDraw(out, position, sprite);
		return;
	}

	if (infraVision) {
		ClxDrawTRN(out, position, sprite, GetInfravisionTRN());
		return;
	}

	ClxDrawLight(out, position, sprite, LightTableIndex);
}

/**
 * @brief Helper for rendering player icons (Mana Shield and Reflect)
 * @param out Output buffer
 * @param player Player reference
 * @param position Output buffer coordinates
 * @param infraVision Should infravision be applied
 */
void DrawPlayerIcons(const Surface &out, const Player &player, Point position, bool infraVision)
{
	if (player.pManaShield)
		DrawPlayerIconHelper(out, MissileGraphicID::ManaShield, position, &player != MyPlayer, infraVision);
	if (player.wReflections > 0)
		DrawPlayerIconHelper(out, MissileGraphicID::Reflect, position + Displacement { 0, 16 }, &player != MyPlayer, infraVision);
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param player Player reference
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawPlayer(const Surface &out, const Player &player, Point tilePosition, Point targetBufferPosition)
{
	if (!IsTileLit(tilePosition) && !MyPlayer->_pInfraFlag && !MyPlayer->isOnArenaLevel() && leveltype != DTYPE_TOWN) {
		return;
	}

	const ClxSprite sprite = TurnedPlayerSprite(player);

	Point spriteBufferPosition = targetBufferPosition - Displacement { CalculateWidth2(sprite.width()), 0 };

	if (static_cast<size_t>(pcursplr) < Players.size() && &player == &Players[pcursplr])
		ClxDrawOutlineSkipColorZero(out, 165, spriteBufferPosition, sprite);

	if (&player == MyPlayer && IsNoneOf(leveltype, DTYPE_NEST, DTYPE_CRYPT)) {
		ClxDraw(out, spriteBufferPosition, sprite);
		DrawPlayerIcons(out, player, targetBufferPosition, false);
		return;
	}

	if (!IsTileLit(tilePosition) || ((MyPlayer->_pInfraFlag || MyPlayer->isOnArenaLevel()) && LightTableIndex > 8)) {
		ClxDrawTRN(out, spriteBufferPosition, sprite, GetInfravisionTRN());
		DrawPlayerIcons(out, player, targetBufferPosition, true);
		return;
	}

	int l = LightTableIndex;
	if (LightTableIndex < 5)
		LightTableIndex = 0;
	else
		LightTableIndex -= 5;

	ClxDrawLight(out, spriteBufferPosition, sprite, LightTableIndex);
	DrawPlayerIcons(out, player, targetBufferPosition, false);

	LightTableIndex = l;
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawDeadPlayer(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	dFlags[tilePosition.x][tilePosition.y] &= ~DungeonFlag::DeadPlayer;

	for (Player &player : Players) {
		if (player.plractive && player._pHitPoints == 0 && player.isOnActiveLevel() && player.position.tile == tilePosition) {
			dFlags[tilePosition.x][tilePosition.y] |= DungeonFlag::DeadPlayer;
			const Point playerRenderPosition { targetBufferPosition };
			DrawPlayer(out, player, tilePosition, playerRenderPosition);
		}
	}
}

/**
 * @brief Render an object sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawObject(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre)
{
	if (LightTableIndex >= LightsMax) {
		return;
	}

	Object *object = FindObjectAtPosition(tilePosition);
	if (object == nullptr) {
		return;
	}

	const Object &objectToDraw = *object;
	if (objectToDraw._oPreFlag != pre) {
		return;
	}

	const ClxSprite sprite = (*objectToDraw._oAnimData)[objectToDraw._oAnimFrame - 1];

	Point screenPosition = targetBufferPosition - Displacement { CalculateWidth2(sprite.width()), 0 };
	if (objectToDraw.position != tilePosition) {
		// drawing a large or offset object, calculate the correct position for the center of the sprite
		Displacement worldOffset = objectToDraw.position - tilePosition;
		screenPosition -= worldOffset.worldToScreen();
	}

#ifdef DEVILUTIONX_QUEST_VR
	// Doors are part of the 3D pieces.
	if (questvr::DioramaActive() && objectToDraw.isDoor() && IsDungeonKitTile(objectToDraw.position))
		return;
	if (DrawAsStandee(screenPosition, sprite, [&](const Surface &dst, Point pos) {
		    if (&objectToDraw == ObjectUnderCursor)
			    ClxDrawOutlineSkipColorZero(dst, 194, pos, sprite);
		    if (objectToDraw.applyLighting)
			    ClxDrawLight(dst, pos, sprite, LightTableIndex);
		    else
			    ClxDraw(dst, pos, sprite);
	    }, questvr::KindObject))
		return;
#endif
	if (&objectToDraw == ObjectUnderCursor) {
		ClxDrawOutlineSkipColorZero(out, 194, screenPosition, sprite);
	}
	if (objectToDraw.applyLighting) {
		ClxDrawLight(out, screenPosition, sprite, LightTableIndex);
	} else {
		ClxDraw(out, screenPosition, sprite);
	}
}

static void DrawDungeon(const Surface & /*out*/, Point /*tilePosition*/, Point /*targetBufferPosition*/);

/**
 * @brief Render a cell
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawCell(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	const MICROS *pMap = &DPieceMicros[levelPieceId];

	const uint8_t *tbl = LightTables[LightTableIndex].data();
#ifdef _DEBUG
	if (DebugPath && MyPlayer->IsPositionInPath(tilePosition))
		tbl = GetPauseTRN();
#endif

	bool transparency = TileHasAny(levelPieceId, TileProperties::Transparent) && TransList[dTransVal[tilePosition.x][tilePosition.y]];
#ifdef _DEBUG
	if ((SDL_GetModState() & KMOD_ALT) != 0)
		transparency = false;
#endif
	const bool foliage = !TileHasAny(levelPieceId, TileProperties::Solid);
#ifdef DEVILUTIONX_QUEST_VR
	if (questvr::DioramaActive()) {
		// Walls are paper cards in the diorama: they always stay solid (the
		// see-through effect near the hero left holes in roofs, pillars and arches).
		transparency = false;
	}
#endif

	const auto getFirstTileMaskLeft = [=](TileType tile) -> MaskType {
		if (transparency) {
			switch (tile) {
			case TileType::LeftTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(levelPieceId, TileProperties::TransparentLeft)
				    ? MaskType::Left
				    : MaskType::Solid;
			case TileType::LeftTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		if (foliage)
			return MaskType::LeftFoliage;
		return MaskType::Solid;
	};

	const auto getFirstTileMaskRight = [=](TileType tile) -> MaskType {
		if (transparency) {
			switch (tile) {
			case TileType::RightTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(levelPieceId, TileProperties::TransparentRight)
				    ? MaskType::Right
				    : MaskType::Solid;
			case TileType::RightTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		if (foliage)
			return MaskType::RightFoliage;
		return MaskType::Solid;
	};

#ifdef DEVILUTIONX_QUEST_VR
	if (questvr::DioramaActive()) {
		// Columns with upper levels become upright wall cards; their first
		// level is also printed on the board (it holds the floor triangle).
		questvr::NoteTilePosition(tilePosition, targetBufferPosition);
		questvr::SetCardLight(LightTableIndex);
		for (int side = 0; side < 2; side++) {
			int top = -1;
			for (uint_fast8_t i = 2 + side; i < MicroTileLen; i += 2) {
				if (LevelCelBlock { pMap->mt[i] }.hasValue())
					top = i / 2;
			}
			const Point columnPos = targetBufferPosition + Displacement { side * (TILE_WIDTH / 2), 0 };
			const LevelCelBlock first { pMap->mt[side] };
			const TileType firstType = first.type();
			const MaskType firstMask = side == 0 ? getFirstTileMaskLeft(firstType) : getFirstTileMaskRight(firstType);
			const bool drawFirst = first.hasValue()
			    && (side == 0 ? (firstMask != MaskType::LeftFoliage || firstType == TileType::TransparentSquare)
			                  : ((transparency || !foliage || firstType == TileType::TransparentSquare) && (firstMask != MaskType::RightFoliage || firstType == TileType::TransparentSquare)));
			auto drawColumn = [&](const Surface &dst, Point pos, int levels) {
				if (drawFirst)
					RenderTile(dst, pos, first, firstMask, tbl);
				for (int level = 1; level < levels; level++) {
					const LevelCelBlock block { pMap->mt[level * 2 + side] };
					if (block.hasValue())
						RenderTile(dst, pos - Displacement { 0, level * TILE_HEIGHT }, block, transparency ? MaskType::Transparent : MaskType::Solid, tbl);
				}
			};
			// Straight wall lines (cathedral, catacombs): a column whose own side has
			// no wall but whose tile sits in a straight wall running the other way
			// puts its card on that line (kinds 13 / 14), so the wall stays one
			// straight sheet instead of a zigzag of half cards.
			int lineKind = -1;
			if (leveltype == DTYPE_CATHEDRAL || leveltype == DTYPE_CATACOMBS) {
				const bool nwLine = TallSide(tilePosition, 0) && TallSide(tilePosition + Displacement { 0, -1 }, 0) && TallSide(tilePosition + Displacement { 0, 1 }, 0);
				const bool neLine = TallSide(tilePosition, 1) && TallSide(tilePosition + Displacement { -1, 0 }, 1) && TallSide(tilePosition + Displacement { 1, 0 }, 1);
				if (side == 0 && neLine && !nwLine)
					lineKind = questvr::KindNeLineLeft;
				else if (side == 1 && nwLine && !neLine)
					lineKind = questvr::KindNwLineRight;
			}
			const bool onLine = lineKind >= 0;
			// Only floor stays printed on the board: the part of the first level
			// above the tile's back edge (or above the wall line) goes on the card.
			auto printFloor = [&]() {
				if (!drawFirst)
					return;
				const Rectangle block { columnPos - Displacement { 0, TILE_HEIGHT - 1 }, Size { TILE_WIDTH / 2, TILE_HEIGHT } };
				uint8_t saved[TILE_HEIGHT][TILE_WIDTH / 2];
				for (int y = 0; y < TILE_HEIGHT; y++)
					for (int x = 0; x < TILE_WIDTH / 2; x++) {
						const Point p = block.position + Displacement { x, y };
						saved[y][x] = out.InBounds(p) ? out[p] : 0;
					}
				RenderTile(out, columnPos, first, firstMask, tbl);
				for (int y = 0; y < TILE_HEIGHT; y++) {
					for (int x = 0; x < TILE_WIDTH / 2; x++) {
						// Edge height above the column bottom: NW edge rises 16->32, NE edge falls 32->16;
						// a wall line 32 px further back: 48->32 (left) or 32->48 (right).
						const int edge = onLine ? (side == 0 ? 48 - x / 2 : 32 + x / 2) : (side == 0 ? 16 + x / 2 : 32 - x / 2);
						const int above = TILE_HEIGHT - 1 - y; // rows above the bottom
						const Point p = block.position + Displacement { x, y };
						if (above >= edge && out.InBounds(p))
							out[p] = saved[y][x];
					}
				}
			};
			// Town buildings with a 3D model: only their floor stays on the board.
			if (leveltype == DTYPE_TOWN && questvr::IsTownModelTile(tilePosition)) {
				printFloor();
				continue;
			}
			// Dungeon pieces in 3D: the same.
			if (leveltype != DTYPE_TOWN && IsDungeonKitTile(tilePosition)) {
				printFloor();
				PatchStairFloor(out, tilePosition, targetBufferPosition);
				continue;
			}
			// Rib cages, altars, cave formations: one standing picture each.
			if (leveltype != DTYPE_TOWN && DrawDungeonScenery(out, tilePosition, targetBufferPosition, printFloor))
				continue;
			// Hell: the plate on top of the big rib cages is drawn as floor pieces;
			// it lies raised at the height of the ribs.
			if (top < 1 && leveltype == DTYPE_HELL && levelPieceId >= 101 && levelPieceId <= 112 && LightTableIndex < LightsMax && first.hasValue()) {
				questvr::StandeeTarget target;
				if (questvr::BeginWallColumn(columnPos, TILE_HEIGHT, side + 1, target, 3 * TILE_HEIGHT, true)) {
					RenderTile(target.a, target.position, first, firstMask, tbl);
					RenderTile(target.b, target.position, first, firstMask, tbl);
					continue;
				}
			}
			// Fully dark tiles stay black on the board (no black cards in the void).
			if (top < 1 || LightTableIndex >= LightsMax) {
				if (top < 1)
					drawColumn(out, columnPos, 1);
				else
					printFloor();
				continue;
			}
			const int levels = top + 1;
			questvr::StandeeTarget target;
			// Dungeon pieces floating above an empty first level may be the flat top
			// of a rock mass (catacombs, caves, hell): those lie at wall height.
			if (leveltype != DTYPE_TOWN && top >= 2 && !LevelCelBlock { pMap->mt[2 + side] }.hasValue()
			    && questvr::BeginWallColumn(columnPos, levels * TILE_HEIGHT, side + 1, target, 0, true)) {
				for (int level = 1; level < levels; level++) {
					const LevelCelBlock block { pMap->mt[level * 2 + side] };
					if (!block.hasValue())
						continue;
					RenderTile(target.a, target.position - Displacement { 0, level * TILE_HEIGHT }, block, MaskType::Solid, tbl);
					RenderTile(target.b, target.position - Displacement { 0, level * TILE_HEIGHT }, block, MaskType::Solid, tbl);
				}
				if (questvr::LooksLikeFlatTop(target, side)) {
					printFloor();
					continue;
				}
				questvr::DropLastStandee(); // e.g. the top of an arch: an upright card below
			}
			// Caves and hell: solid tiles are organic rock filling the whole diamond,
			// so their card stands on the front edge and carries the first level too.
			// Cathedral and catacomb pillars (a see-through first piece under a column)
			// stand on the front edge too, base included, unless they are part of a
			// wall line. Everything else in town (trees, walls, fences) is a back card.
			const bool pillar = (leveltype == DTYPE_CATHEDRAL || leveltype == DTYPE_CATACOMBS) && !onLine && first.hasValue() && first.type() == TileType::TransparentSquare;
			const bool front = pillar || (!foliage && (leveltype == DTYPE_CAVES || leveltype == DTYPE_HELL));
			if (!front)
				printFloor();
			if (questvr::BeginWallColumn(columnPos, levels * TILE_HEIGHT, side + 1, target, 0, false, front, lineKind)) {
				drawColumn(target.a, target.position, levels);
				drawColumn(target.b, target.position, levels);
				questvr::RememberCard(tilePosition, side, target);
			}
		}
		return;
	}
#endif
	// The first micro tile may be rendered with a foliage mask.
	// Only `TransparentSquare` tiles are rendered when `foliage` is true.
	{
		{
			const LevelCelBlock levelCelBlock { pMap->mt[0] };
			const TileType tileType = levelCelBlock.type();
			const MaskType maskType = getFirstTileMaskLeft(tileType);
			if (levelCelBlock.hasValue()) {
				if (maskType != MaskType::LeftFoliage || tileType == TileType::TransparentSquare) {
					RenderTile(out, targetBufferPosition,
					    levelCelBlock, maskType, tbl);
				}
			}
		}
		{
			const LevelCelBlock levelCelBlock { pMap->mt[1] };
			const TileType tileType = levelCelBlock.type();
			const MaskType maskType = getFirstTileMaskRight(tileType);
			if (levelCelBlock.hasValue()) {
				if (transparency || !foliage || levelCelBlock.type() == TileType::TransparentSquare) {
					if (maskType != MaskType::RightFoliage || tileType == TileType::TransparentSquare) {
						RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
						    levelCelBlock, maskType, tbl);
					}
				}
			}
		}
		targetBufferPosition.y -= TILE_HEIGHT;
	}

	for (uint_fast8_t i = 2, n = MicroTileLen; i < n; i += 2) {
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, targetBufferPosition,
				    levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, tbl);
			}
		}
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i + 1] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
				    levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, tbl);
			}
		}
		targetBufferPosition.y -= TILE_HEIGHT;
	}
}

/**
 * @brief Render a floor tile.
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinate
 */
void DrawFloor(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	LightTableIndex = dLight[tilePosition.x][tilePosition.y];

	const uint8_t *tbl = LightTables[LightTableIndex].data();
#ifdef _DEBUG
	if (DebugPath && MyPlayer->IsPositionInPath(tilePosition))
		tbl = GetPauseTRN();
#endif

	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[0] };
		if (levelCelBlock.hasValue()) {
			RenderTile(out, targetBufferPosition,
			    levelCelBlock, MaskType::Solid, tbl);
		}
	}
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[1] };
		if (levelCelBlock.hasValue()) {
			RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
			    levelCelBlock, MaskType::Solid, tbl);
		}
	}
}

/**
 * @brief Draw item for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawItem(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre)
{
	int8_t bItem = dItem[tilePosition.x][tilePosition.y];

	if (bItem <= 0)
		return;

	auto &item = Items[bItem - 1];
	if (item._iPostDraw == pre)
		return;

	const ClxSprite sprite = item.AnimInfo.currentSprite();
	int px = targetBufferPosition.x - CalculateWidth2(sprite.width());
	const Point position { px, targetBufferPosition.y };
#ifdef DEVILUTIONX_QUEST_VR
	if (DrawAsStandee(position, sprite, [&](const Surface &dst, Point pos) {
		    if (stextflag == TalkID::None && (bItem - 1 == pcursitem || AutoMapShowItems))
			    ClxDrawOutlineSkipColorZero(dst, GetOutlineColor(item, false), pos, sprite);
		    ClxDrawLight(dst, pos, sprite, LightTableIndex);
	    }, questvr::KindItem)) {
		if (item.AnimInfo.isLastFrame() || item._iCurs == ICURS_MAGIC_ROCK)
			AddItemToLabelQueue(bItem - 1, position);
		return;
	}
#endif
	if (stextflag == TalkID::None && (bItem - 1 == pcursitem || AutoMapShowItems)) {
		ClxDrawOutlineSkipColorZero(out, GetOutlineColor(item, false), position, sprite);
	}
	ClxDrawLight(out, position, sprite, LightTableIndex);
	if (item.AnimInfo.isLastFrame() || item._iCurs == ICURS_MAGIC_ROCK)
		AddItemToLabelQueue(bItem - 1, position);
}

/**
 * @brief Check if and how a monster should be rendered
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawMonsterHelper(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	int mi = dMonster[tilePosition.x][tilePosition.y];
	bool isNegativeMonster = mi < 0;
	mi = abs(mi) - 1;

	if (leveltype == DTYPE_TOWN) {
		if (isNegativeMonster)
			return;
		auto &towner = Towners[mi];
		int px = targetBufferPosition.x - CalculateWidth2(towner._tAnimWidth);
		const Point position { px, targetBufferPosition.y };
		const ClxSprite sprite = towner.currentSprite();
#ifdef DEVILUTIONX_QUEST_VR
		if (DrawAsStandee(position, sprite, [&](const Surface &dst, Point pos) {
			    if (mi == pcursmonst)
				    ClxDrawOutlineSkipColorZero(dst, 166, pos, sprite);
			    ClxDraw(dst, pos, sprite);
		    }))
			return;
#endif
		if (mi == pcursmonst) {
			ClxDrawOutlineSkipColorZero(out, 166, position, sprite);
		}
		ClxDraw(out, position, sprite);
		return;
	}

	if (!IsTileLit(tilePosition) && !MyPlayer->_pInfraFlag)
		return;

	if (static_cast<size_t>(mi) >= MaxMonsters) {
		Log("Draw Monster: tried to draw illegal monster {}", mi);
		return;
	}

	const auto &monster = Monsters[mi];
	if ((monster.flags & MFLAG_HIDDEN) != 0) {
		return;
	}

	const ClxSprite sprite = TurnedMonsterSprite(monster);

	Displacement offset = {};
	if (monster.isWalking()) {
		bool isSideWalkingToLeft = monster.mode == MonsterMode::MoveSideways && monster.direction == Direction::West;
		if (isNegativeMonster && !isSideWalkingToLeft)
			return;
		if (!isNegativeMonster && isSideWalkingToLeft)
			return;
		offset = GetOffsetForWalking(monster.animInfo, monster.direction);
		if (isSideWalkingToLeft)
			offset -= Displacement { 64, 0 };
	} else if (isNegativeMonster) {
		return;
	}

	const Point monsterRenderPosition { targetBufferPosition + offset - Displacement { CalculateWidth2(sprite.width()), 0 } };
#ifdef DEVILUTIONX_QUEST_VR
	if (DrawAsStandee(monsterRenderPosition, sprite, [&](const Surface &dst, Point pos) {
		    if (mi == pcursmonst)
			    ClxDrawOutlineSkipColorZero(dst, 233, pos, sprite);
		    DrawMonster(dst, tilePosition, pos, monster);
	    }))
		return;
#endif
	if (mi == pcursmonst) {
		ClxDrawOutlineSkipColorZero(out, 233, monsterRenderPosition, sprite);
	}
	DrawMonster(out, tilePosition, monsterRenderPosition, monster);
}

/**
 * @brief Check if and how a player should be rendered
 * @param out Output buffer
 * @param player Player reference
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawPlayerHelper(const Surface &out, const Player &player, Point tilePosition, Point targetBufferPosition)
{
	Displacement offset = {};
	if (player.isWalking()) {
		offset = GetOffsetForWalking(player.AnimInfo, player._pdir);
	}

	const Point playerRenderPosition { targetBufferPosition + offset };

#ifdef DEVILUTIONX_QUEST_VR
	{
		const ClxSprite sprite = TurnedPlayerSprite(player);
		const Displacement width2 { CalculateWidth2(sprite.width()), 0 };
		if (DrawAsStandee(playerRenderPosition - width2, sprite, [&](const Surface &dst, Point pos) {
			    DrawPlayer(dst, player, tilePosition, pos + width2);
		    })) {
			if (&player == MyPlayer)
				questvr::MarkHero(playerRenderPosition - width2, sprite.width(), sprite.height());
			return;
		}
	}
#endif
	DrawPlayer(out, player, tilePosition, playerRenderPosition);
}

/**
 * @brief Render object sprites
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawDungeon(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	assert(InDungeonBounds(tilePosition));

	if (dRendered.test(tilePosition.x, tilePosition.y))
		return;
	dRendered.set(tilePosition.x, tilePosition.y);

	LightTableIndex = dLight[tilePosition.x][tilePosition.y];

	DrawCell(out, tilePosition, targetBufferPosition);

	int8_t bDead = dCorpse[tilePosition.x][tilePosition.y];
	int8_t bMap = dTransVal[tilePosition.x][tilePosition.y];

#ifdef _DEBUG
	if (DebugVision && IsTileLit(tilePosition)) {
		ClxDraw(out, targetBufferPosition, (*pSquareCel)[0]);
	}
#endif

	if (MissilePreFlag) {
		DrawMissile(out, tilePosition, targetBufferPosition, true, LightTableIndex);
	}

	if (LightTableIndex < LightsMax && bDead != 0) {
		Corpse &corpse = Corpses[(bDead & 0x1F) - 1];
		const Point position { targetBufferPosition.x - CalculateWidth2(corpse.width), targetBufferPosition.y };
		const ClxSprite sprite = corpse.spritesForDirection(static_cast<Direction>((bDead >> 5) & 7))[corpse.frame];
		if (corpse.translationPaletteIndex != 0) {
			const uint8_t *trn = Monsters[corpse.translationPaletteIndex - 1].uniqueMonsterTRN.get();
			ClxDrawTRN(out, position, sprite, trn);
		} else {
			ClxDrawLight(out, position, sprite, LightTableIndex);
		}
	}
	DrawObject(out, tilePosition, targetBufferPosition, true);
	DrawItem(out, tilePosition, targetBufferPosition, true);

	if (TileContainsDeadPlayer(tilePosition)) {
		DrawDeadPlayer(out, tilePosition, targetBufferPosition);
	}
	int8_t playerId = dPlayer[tilePosition.x][tilePosition.y];
	if (static_cast<size_t>(playerId - 1) < Players.size()) {
		DrawPlayerHelper(out, Players[playerId - 1], tilePosition, targetBufferPosition);
	}
	if (dMonster[tilePosition.x][tilePosition.y] != 0) {
		DrawMonsterHelper(out, tilePosition, targetBufferPosition);
	}
	DrawMissile(out, tilePosition, targetBufferPosition, false, LightTableIndex);
	DrawObject(out, tilePosition, targetBufferPosition, false);
	DrawItem(out, tilePosition, targetBufferPosition, false);

	if (leveltype != DTYPE_TOWN) {
		char bArch = dSpecial[tilePosition.x][tilePosition.y];
#ifdef DEVILUTIONX_QUEST_VR
		if (bArch != 0 && questvr::DioramaActive()) {
			// Arches and grates belong to the wall cards of this tile (the 3D pieces
			// have their own).
			if (LightTableIndex < LightsMax && !DungeonKitActive()) {
				const ClxSprite sprite = (*pSpecialCels)[bArch - 1];
				const bool transparency = false; // cards are always solid
				for (int side = 0; side < 2; side++) {
					questvr::StandeeTarget card;
					if (!questvr::FindCard(tilePosition, side, card)) {
						const int height = std::max(TILE_HEIGHT, (static_cast<int>(sprite.height()) + TILE_HEIGHT - 1) / TILE_HEIGHT * TILE_HEIGHT);
						if (!questvr::BeginWallColumn(targetBufferPosition + Displacement { side * (TILE_WIDTH / 2), 0 }, height, side + 1, card))
							continue;
						questvr::RememberCard(tilePosition, side, card);
					}
					const Point pos = card.position - Displacement { side * (TILE_WIDTH / 2), 0 };
					for (const Surface *dst : { &card.a, &card.b }) {
						if (transparency)
							ClxDrawLightBlended(*dst, pos, sprite, LightTableIndex);
						else
							ClxDrawLight(*dst, pos, sprite, LightTableIndex);
					}
				}
			}
			bArch = 0;
		}
#endif
		if (bArch != 0) {
			bool transparency = TransList[bMap];
#ifdef _DEBUG
			// Turn transparency off here for debugging
			transparency = transparency && (SDL_GetModState() & KMOD_ALT) == 0;
#endif
			if (transparency) {
				ClxDrawLightBlended(out, targetBufferPosition, (*pSpecialCels)[bArch - 1], LightTableIndex);
			} else {
				ClxDrawLight(out, targetBufferPosition, (*pSpecialCels)[bArch - 1], LightTableIndex);
			}
		}
	} else {
		// Tree leaves should always cover player when entering or leaving the tile,
		// So delay the rendering until after the next row is being drawn.
		// This could probably have been better solved by sprites in screen space.
		if (tilePosition.x > 0 && tilePosition.y > 0 && targetBufferPosition.y > TILE_HEIGHT) {
			char bArch = dSpecial[tilePosition.x - 1][tilePosition.y - 1];
#ifdef DEVILUTIONX_QUEST_VR
			if (bArch != 0 && questvr::DioramaActive()) {
				// Tree crowns belong to the upright cards of the tile they hang over.
				const ClxSprite sprite = (*pSpecialCels)[bArch - 1];
				const Point treeTile = tilePosition - Displacement { 1, 1 };
				const Point treePos = targetBufferPosition + Displacement { 0, -TILE_HEIGHT };
				for (int side = 0; side < 2; side++) {
					questvr::StandeeTarget card;
					if (!questvr::FindCard(treeTile, side, card)) {
						const int height = std::max(TILE_HEIGHT, (static_cast<int>(sprite.height()) + TILE_HEIGHT - 1) / TILE_HEIGHT * TILE_HEIGHT);
						if (!questvr::BeginWallColumn(treePos + Displacement { side * (TILE_WIDTH / 2), 0 }, height, side + 1, card))
							continue;
						questvr::RememberCard(treeTile, side, card);
					}
					const Point pos = card.position - Displacement { side * (TILE_WIDTH / 2), 0 };
					ClxDraw(card.a, pos, sprite);
					ClxDraw(card.b, pos, sprite);
				}
				bArch = 0;
			}
#endif
			if (bArch != 0) {
				ClxDraw(out, targetBufferPosition + Displacement { 0, -TILE_HEIGHT }, (*pSpecialCels)[bArch - 1]);
			}
		}
	}
}

/**
 * @brief Render a row of tiles
 * @param out Buffer to render to
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawFloor(const Surface &out, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition)) {
				if (!TileHasAny(dPiece[tilePosition.x][tilePosition.y], TileProperties::Solid))
					DrawFloor(out, tilePosition, targetBufferPosition);
			} else {
				world_draw_black_tile(out, targetBufferPosition.x, targetBufferPosition.y);
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

bool IsWall(Point position)
{
	return TileHasAny(dPiece[position.x][position.y], TileProperties::Solid) || dSpecial[position.x][position.y] != 0;
}

/**
 * @brief Render a row of tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawTileContent(const Surface &out, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	// Keep evaluating until MicroTiles can't affect screen
	rows += MicroTileLen;
	dRendered.reset();

	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition)) {
#ifdef _DEBUG
				DebugCoordsMap[tilePosition.x + tilePosition.y * MAXDUNX] = targetBufferPosition;
#endif
				if (tilePosition.x + 1 < MAXDUNX && tilePosition.y - 1 >= 0 && targetBufferPosition.x + TILE_WIDTH <= gnScreenWidth) {
					// Render objects behind walls first to prevent sprites, that are moving
					// between tiles, from poking through the walls as they exceed the tile bounds.
					// A proper fix for this would probably be to layout the sceen and render by
					// sprite screen position rather than tile position.
					if (IsWall(tilePosition) && (IsWall(tilePosition + Displacement { 1, 0 }) || (tilePosition.x > 0 && IsWall(tilePosition + Displacement { -1, 0 })))) { // Part of a wall aligned on the x-axis
						if (IsTileNotSolid(tilePosition + Displacement { 1, -1 }) && IsTileNotSolid(tilePosition + Displacement { 0, -1 })) {                              // Has walkable area behind it
							DrawDungeon(out, tilePosition + Direction::East, { targetBufferPosition.x + TILE_WIDTH, targetBufferPosition.y });
						}
					}
				}
				DrawDungeon(out, tilePosition, targetBufferPosition);
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

/**
 * @brief Scale up the top left part of the buffer 2x.
 */
void Zoom(const Surface &out)
{
	int viewportWidth = out.w();
	int viewportOffsetX = 0;
	if (CanPanelsCoverView()) {
		if (IsLeftPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
			viewportOffsetX = SidePanelSize.width;
		} else if (IsRightPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
		}
	}

	// We round to even for the source width and height.
	// If the width / height was odd, we copy just one extra pixel / row later on.
	const int srcWidth = (viewportWidth + 1) / 2;
	const int doubleableWidth = viewportWidth / 2;
	const int srcHeight = (out.h() + 1) / 2;
	const int doubleableHeight = out.h() / 2;

	uint8_t *src = out.at(srcWidth - 1, srcHeight - 1);
	uint8_t *dst = out.at(viewportOffsetX + viewportWidth - 1, out.h() - 1);
	const bool oddViewportWidth = (viewportWidth % 2) == 1;

	for (int hgt = 0; hgt < doubleableHeight; hgt++) {
		// Double the pixels in the line.
		for (int i = 0; i < doubleableWidth; i++) {
			*dst-- = *src;
			*dst-- = *src;
			--src;
		}

		// Copy a single extra pixel if the output width is odd.
		if (oddViewportWidth) {
			*dst-- = *src;
			--src;
		}

		// Skip the rest of the source line.
		src -= (out.pitch() - srcWidth);

		// Double the line.
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);

		// Skip the rest of the destination line.
		dst -= 2 * out.pitch() - viewportWidth;
	}
	if ((out.h() % 2) == 1) {
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);
	}
}

Displacement tileOffset;
Displacement tileShift;
int tileColums;
int tileRows;

void CalcFirstTilePosition(Point &position, Displacement &offset)
{
	// Adjust by player offset and tile grid alignment
	Player &myPlayer = *MyPlayer;
	offset = tileOffset;
	if (myPlayer.isWalking())
		offset += GetOffsetForWalking(myPlayer.AnimInfo, myPlayer._pdir, true);

	position += tileShift;

	// Skip rendering parts covered by the panels
	bool panelsCoverView = CanPanelsCoverView();
#ifdef DEVILUTIONX_QUEST_VR
	if (questvr::DioramaActive())
		panelsCoverView = false; // the board is shown whole; panels float elsewhere
#endif
	if (panelsCoverView && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		int multiplier = (*sgOptions.Graphics.zoom) ? 1 : 2;
		position += Displacement(Direction::East) * multiplier;
		offset.deltaX += -TILE_WIDTH * multiplier / 2 / 2;

		if (IsLeftPanelOpen() && !*sgOptions.Graphics.zoom) {
			offset.deltaX += SidePanelSize.width;
			// SidePanelSize.width accounted for in Zoom()
		}
	}

	// Draw areas moving in and out of the screen
	if (myPlayer.isWalking()) {
		switch (myPlayer._pdir) {
		case Direction::North:
		case Direction::NorthEast:
			offset.deltaY -= TILE_HEIGHT;
			position += Direction::North;
			break;
		case Direction::SouthWest:
		case Direction::West:
			offset.deltaX -= TILE_WIDTH;
			position += Direction::West;
			break;
		case Direction::NorthWest:
			offset.deltaX -= TILE_WIDTH / 2;
			offset.deltaY -= TILE_HEIGHT / 2;
			position += Direction::NorthWest;
		default:
			break;
		}
	}
}

/**
 * @brief Configure render and process screen rows
 * @param fullOut Buffer to render to
 * @param position First tile of view in dPiece coordinate
 * @param offset Amount to offset the rendering in screen space
 */
void DrawGame(const Surface &fullOut, Point position, Displacement offset)
{
	// Limit rendering to the view area
	const Surface &out = !*sgOptions.Graphics.zoom
	    ? fullOut.subregionY(0, gnViewportHeight)
	    : fullOut.subregionY(0, (gnViewportHeight + 1) / 2);

	int columns = tileColums;
	int rows = tileRows;

	// Skip rendering parts covered by the panels
	if (CanPanelsCoverView() && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		columns -= (*sgOptions.Graphics.zoom) ? 2 : 4;
	}

	UpdateMissilesRendererData();

	// Draw areas moving in and out of the screen
	if (MyPlayer->isWalking()) {
		switch (MyPlayer->_pdir) {
		case Direction::NoDirection:
			break;
		case Direction::North:
		case Direction::South:
			rows += 2;
			break;
		case Direction::NorthEast:
			columns++;
			rows += 2;
			break;
		case Direction::East:
		case Direction::West:
			columns++;
			break;
		case Direction::SouthEast:
		case Direction::SouthWest:
		case Direction::NorthWest:
			columns++;
			rows++;
			break;
		}
	}

#ifdef DUN_RENDER_STATS
	DunRenderStats.clear();
#endif

	DrawFloor(out, position, Point {} + offset, rows, columns);
	DrawTileContent(out, position, Point {} + offset, rows, columns);

	if (*sgOptions.Graphics.zoom) {
		Zoom(fullOut.subregionY(0, gnViewportHeight));
	}

#ifdef DUN_RENDER_STATS
	std::vector<std::pair<DunRenderType, size_t>> sortedStats(DunRenderStats.begin(), DunRenderStats.end());
	std::sort(sortedStats.begin(), sortedStats.end(),
	    [](const std::pair<DunRenderType, size_t> &a, const std::pair<DunRenderType, size_t> &b) {
		    return a.first.maskType == b.first.maskType
		        ? static_cast<uint8_t>(a.first.tileType) < static_cast<uint8_t>(b.first.tileType)
		        : static_cast<uint8_t>(a.first.maskType) < static_cast<uint8_t>(b.first.maskType);
	    });
	Point pos { 100, 20 };
	for (size_t i = 0; i < sortedStats.size(); ++i) {
		const auto &stat = sortedStats[i];
		DrawString(out, StrCat(i, "."), Rectangle(pos, Size { 20, 16 }), { UiFlags::AlignRight });
		DrawString(out, MaskTypeToString(stat.first.maskType), { pos.x + 24, pos.y });
		DrawString(out, TileTypeToString(stat.first.tileType), { pos.x + 184, pos.y });
		DrawString(out, FormatInteger(stat.second), Rectangle({ pos.x + 354, pos.y }, Size(40, 16)), { UiFlags::AlignRight });
		pos.y += 16;
	}
#endif
}

#ifdef DEVILUTIONX_QUEST_VR
#include "engine/render/town_models.inc"

bool TownMeshBuilt = false;

/**
 * Diorama, town: the buildings become 3D models (Brutal Diablo's Tristram)
 * painted with the game's own picture of them. Each building's columns are
 * drawn once into an atlas, in the game's drawing order, and the model's
 * points look up their colour there the way the game's camera sees them.
 */
void BuildTownMesh()
{
	// The town never changes: build (and bake) once per run.
	static std::shared_ptr<const questvr::TownMesh> cachedMesh;
	static std::vector<uint8_t> cachedOwner;
	if (cachedMesh != nullptr) {
		questvr::SetTownModel(cachedMesh, cachedOwner);
		return;
	}
	constexpr int N = 112;
	const uint32_t buildStart = SDL_GetTicks();
	auto mesh = std::make_shared<questvr::TownMesh>();
	std::vector<uint8_t> owner(N * N, 0);
	const int levels = MicroTileLen / 2;
	const uint8_t *tbl = LightTables[0].data();
	auto hasUpper = [&](Point t) {
		const MICROS &m = DPieceMicros[dPiece[t.x][t.y]];
		for (int i = 2; i < MicroTileLen; i++)
			if (LevelCelBlock { m.mt[i] }.hasValue())
				return true;
		return false;
	};
	struct Pic {
		int x0, y0, w, h; // map pixels
		int ax, ay;       // place in the atlas
		std::vector<uint8_t> a, b;
	};
	std::vector<Pic> pics;
	int house = 0;
	for (const TownModel &model : kTownModels) {
		// The building's tiles: those in its rectangles with something standing on them.
		std::vector<Point> tiles;
		// Baked buildings: the picture also holds the low tiles under the model
		// (walkable ground around it stays out).
		std::vector<uint8_t> under;
		if (model.bake != 0) {
			under.assign(N * N, 0);
			for (int i = 0; i < model.count; i++) {
				const auto &v = model.tris[i].v;
				const float minX = std::min({ v[0][0], v[1][0], v[2][0] }), maxX = std::max({ v[0][0], v[1][0], v[2][0] });
				const float minY = std::min({ v[0][1], v[1][1], v[2][1] }), maxY = std::max({ v[0][1], v[1][1], v[2][1] });
				const float area = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[1][1] - v[0][1]) * (v[2][0] - v[0][0]);
				for (int x = std::max(0, static_cast<int>(std::floor(minX))); x <= std::min(N - 1, static_cast<int>(std::floor(maxX))); x++) {
					for (int y = std::max(0, static_cast<int>(std::floor(minY))); y <= std::min(N - 1, static_cast<int>(std::floor(maxY))); y++) {
						bool hit = false;
						for (int k = 0; k < 9 && !hit; k++) {
							const float px = x + 0.15F + 0.35F * (k % 3), py = y + 0.15F + 0.35F * (k / 3);
							if (std::fabs(area) < 1e-6F) {
								hit = px >= minX && px <= maxX && py >= minY && py <= maxY;
								continue;
							}
							const float w0 = ((v[1][0] - px) * (v[2][1] - py) - (v[1][1] - py) * (v[2][0] - px)) / area;
							const float w1 = ((v[2][0] - px) * (v[0][1] - py) - (v[2][1] - py) * (v[0][0] - px)) / area;
							hit = w0 >= 0 && w1 >= 0 && w0 + w1 <= 1;
						}
						if (hit)
							under[x * N + y] = 1;
					}
				}
			}
		}
		auto take = [&](int x0, int y0, int x1, int y1) {
			for (int x = std::max(0, x0); x <= std::min(N - 1, x1); x++)
				for (int y = std::max(0, y0); y <= std::min(N - 1, y1); y++) {
					const bool free = owner[x * N + y] == 0;
					if (free && hasUpper({ x, y }))
						owner[x * N + y] = static_cast<uint8_t>(house + 1);
					if (!free)
						continue;
					// Baked buildings: low tiles under the model too (inside a house
					// the roof is drawn on the floor pieces).
					if (hasUpper({ x, y }) || (model.bake != 0 && under[x * N + y] != 0))
						tiles.push_back({ x, y });
				}
		};
		take(model.ex0, model.ey0, model.ex1, model.ey1);
		if (model.fx0 >= 0)
			take(model.fx0, model.fy0, model.fx1, model.fy1);
		// The picture's extent: the tiles' columns and the model as the game's camera sees it.
		int px0 = 1 << 20, py0 = 1 << 20, px1 = -(1 << 20), py1 = -(1 << 20);
		for (Point t : tiles) {
			const int col = 32 * (t.x - t.y), bottom = 16 * (t.x + t.y) + 32;
			px0 = std::min(px0, col - 32);
			px1 = std::max(px1, col + 32);
			py0 = std::min(py0, bottom - levels * TILE_HEIGHT);
			py1 = std::max(py1, bottom);
		}
		for (int i = 0; i < model.count; i++)
			for (const float *v : model.tris[i].v) {
				const float col = 32.0f * (v[0] - v[1]), row = 16.0f * (v[0] + v[1]) - v[2];
				px0 = std::min(px0, static_cast<int>(std::floor(col)) - 2);
				px1 = std::max(px1, static_cast<int>(std::ceil(col)) + 2);
				py0 = std::min(py0, static_cast<int>(std::floor(row)) - 2);
				py1 = std::max(py1, static_cast<int>(std::ceil(row)) + 2);
			}
		Pic pic {};
		pic.x0 = px0;
		pic.y0 = py0;
		pic.w = std::max(1, px1 - px0);
		pic.h = std::max(1, py1 - py0);
		pic.a.assign(static_cast<size_t>(pic.w) * pic.h, 0);
		pic.b.assign(static_cast<size_t>(pic.w) * pic.h, 255);
		// Draw the columns as the game does: rows back to front.
		std::sort(tiles.begin(), tiles.end(), [](Point l, Point r) { return l.x + l.y != r.x + r.y ? l.x + l.y < r.x + r.y : l.x < r.x; });
		SDL_Surface *sa = SDL_CreateRGBSurfaceWithFormatFrom(pic.a.data(), pic.w, pic.h, 8, pic.w, SDL_PIXELFORMAT_INDEX8);
		SDL_Surface *sb = SDL_CreateRGBSurfaceWithFormatFrom(pic.b.data(), pic.w, pic.h, 8, pic.w, SDL_PIXELFORMAT_INDEX8);
		if (sa != nullptr && sb != nullptr) {
			const Surface da { sa }, db { sb };
			for (Point t : tiles) {
				const MICROS &m = DPieceMicros[dPiece[t.x][t.y]];
				const Point bottomLeft { 32 * (t.x - t.y) - 32 - pic.x0, 16 * (t.x + t.y) + 32 - pic.y0 };
				for (int side = 0; side < 2; side++) {
					const Point pos = bottomLeft + Displacement { side * (TILE_WIDTH / 2), 0 };
					for (int level = 0; level < levels; level++) {
						const LevelCelBlock block { m.mt[level * 2 + side] };
						if (!block.hasValue())
							continue;
						const Point p = pos - Displacement { 0, level * TILE_HEIGHT };
						RenderTile(da, p, block, MaskType::Solid, tbl);
						RenderTile(db, p, block, MaskType::Solid, tbl);
					}
				}
			}
		}
		SDL_FreeSurface(sa);
		SDL_FreeSurface(sb);
		pics.push_back(std::move(pic));
		house++;
	}
	// Pack the pictures into one atlas (shelves).
	constexpr int AtlasW = 4096;
	int shelfX = 0, shelfY = 0, shelfH = 0;
	for (Pic &pic : pics) {
		if (shelfX + pic.w > AtlasW) {
			shelfX = 0;
			shelfY += shelfH;
			shelfH = 0;
		}
		pic.ax = shelfX;
		pic.ay = shelfY;
		shelfX += pic.w + 2;
		shelfH = std::max(shelfH, pic.h + 2);
	}
	mesh->atlasW = AtlasW;
	mesh->atlasH = shelfY + shelfH;
	mesh->atlas.assign(static_cast<size_t>(mesh->atlasW) * mesh->atlasH * 2, 0);
	for (const Pic &pic : pics) {
		for (int y = 0; y < pic.h; y++) {
			for (int x = 0; x < pic.w; x++) {
				const size_t i = static_cast<size_t>(y) * pic.w + x;
				uint8_t *dst = &mesh->atlas[(static_cast<size_t>(pic.ay + y) * mesh->atlasW + pic.ax + x) * 2];
				dst[0] = pic.a[i];
				dst[1] = pic.a[i] == pic.b[i] ? 255 : 0;
			}
		}
	}
	// Bake the models' textures (all but the forge) under the pictures.
	std::vector<std::vector<float>> bakedUv(pics.size());
	{
		std::vector<uint8_t> baked;
		const int bakeStart = mesh->atlasH;
		int bakeY = bakeStart;
		baked.assign(static_cast<size_t>(mesh->atlasW) * bakeY * 2, 0);
		house = 0;
		for (const TownModel &model : kTownModels) {
			if (model.bake != 0) {
				const Pic &pic = pics[house];
				std::vector<float> pos(static_cast<size_t>(model.count) * 9), nrm(static_cast<size_t>(model.count) * 3);
				std::vector<uint16_t> part(model.count);
				std::vector<uint8_t> cls(model.count), mask(pic.a.size());
				for (int i = 0; i < model.count; i++) {
					const TownModelTri &t = model.tris[i];
					for (int k = 0; k < 3; k++)
						for (int c = 0; c < 3; c++)
							pos[static_cast<size_t>(i) * 9 + k * 3 + c] = t.v[k][c];
					for (int c = 0; c < 3; c++)
						nrm[static_cast<size_t>(i) * 3 + c] = t.n[c];
					part[i] = t.part;
					cls[i] = t.cls;
				}
				for (size_t i = 0; i < mask.size(); i++)
					mask[i] = pic.a[i] == pic.b[i] ? 255 : 0;
				TownBakeInput in {};
				in.triCount = model.count;
				in.pos = pos.data();
				in.normal = nrm.data();
				in.part = part.data();
				in.cls = cls.data();
				in.paintIndex = pic.a.data();
				in.paintMask = mask.data();
				in.paintW = pic.w;
				in.paintH = pic.h;
				in.paintX0 = pic.x0;
				in.paintY0 = pic.y0;
				in.darken = nullptr;
				in.texelsPerTile = 32.0F;
				bakedUv[house].resize(static_cast<size_t>(model.count) * 6);
				bakeY = TownBake(in, mesh->atlasW, bakeY, baked, bakedUv[house].data());
			}
			house++;
		}
		if (bakeY > bakeStart) {
			std::copy(mesh->atlas.begin(), mesh->atlas.end(), baked.begin());
			mesh->atlas = std::move(baked);
			mesh->atlasH = bakeY;
		}
	}
	// The models' triangles.
	house = 0;
	for (const TownModel &model : kTownModels) {
		const Pic &pic = pics[house];
		const float ox = static_cast<float>(pic.ax - pic.x0), oy = static_cast<float>(pic.ay - pic.y0);
		float fx0 = 1e9f, fy0 = 1e9f, fx1 = -1e9f, fy1 = -1e9f, top = 0;
		const std::vector<float> &uv = bakedUv[house];
		for (int i = 0; i < model.count; i++) {
			const TownModelTri &t = model.tris[i];
			for (int k = 0; k < 3; k++) {
				const float *v = t.v[k];
				const float col = 32.0f * (v[0] - v[1]), row = 16.0f * (v[0] + v[1]);
				mesh->indices.push_back(static_cast<uint32_t>(mesh->vertices.size() / 8));
				const bool baked = !uv.empty();
				const float vert[8] = {
					col, row, v[2], static_cast<float>(t.seen + 2 * house),
					baked ? uv[static_cast<size_t>(i) * 6 + k * 2] : 32.0f * (v[3] - v[4]) + ox,
					baked ? uv[static_cast<size_t>(i) * 6 + k * 2 + 1] : 16.0f * (v[3] + v[4]) - v[5] + oy,
					col + ox, row - v[2] + oy,
				};
				mesh->vertices.insert(mesh->vertices.end(), vert, vert + 8);
				fx0 = std::min(fx0, col);
				fx1 = std::max(fx1, col);
				fy0 = std::min(fy0, row);
				fy1 = std::max(fy1, row);
				top = std::max(top, v[2]);
			}
		}
		const float h[5] = { fx0, fy0, fx1, fy1, top };
		mesh->houses.insert(mesh->houses.end(), h, h + 5);
		house++;
	}
	// Test aid: with "vr_dump_town" in the data folder, the paintings are saved
	// to vr_town_dump.bin (header, per house x0 y0 w h ax ay, palette, atlas).
	{
		const std::string flag = paths::PrefPath() + "vr_dump_town";
		if (FILE *f = std::fopen(flag.c_str(), "rb")) {
			std::fclose(f);
			const std::string path = paths::PrefPath() + "vr_town_dump.bin";
			if (FILE *o = std::fopen(path.c_str(), "wb")) {
				const int32_t head[4] = { 0x31545644, static_cast<int32_t>(pics.size()), mesh->atlasW, mesh->atlasH };
				std::fwrite(head, sizeof(head), 1, o);
				for (const Pic &pic : pics) {
					const int32_t r[6] = { pic.x0, pic.y0, pic.w, pic.h, pic.ax, pic.ay };
					std::fwrite(r, sizeof(r), 1, o);
				}
				for (const SDL_Color &c : logical_palette) {
					const uint8_t rgb[3] = { c.r, c.g, c.b };
					std::fwrite(rgb, 3, 1, o);
				}
				std::fwrite(mesh->atlas.data(), 1, mesh->atlas.size(), o);
				std::fwrite(owner.data(), 1, owner.size(), o);
				const int32_t counts[2] = { static_cast<int32_t>(mesh->vertices.size()), static_cast<int32_t>(mesh->indices.size()) };
				std::fwrite(counts, sizeof(counts), 1, o);
				std::fwrite(mesh->vertices.data(), sizeof(float), mesh->vertices.size(), o);
				std::fwrite(mesh->indices.data(), sizeof(uint32_t), mesh->indices.size(), o);
				std::fclose(o);
			}
		}
	}
	// The buildings' top surface over the map: the board's rim walls rise to it
	// where they cut through a building.
	{
		constexpr int R = questvr::TownMesh::topRes;
		mesh->topN = N * R;
		mesh->top.assign(static_cast<size_t>(mesh->topN) * mesh->topN, 0);
		for (const TownModel &model : kTownModels) {
			for (int i = 0; i < model.count; i++) {
				const auto &v = model.tris[i].v;
				// Sample the triangle at about half a sample apart (vertical walls too).
				float extent = 0;
				for (int a = 0; a < 3; a++) {
					const int b = (a + 1) % 3;
					extent = std::max(extent, std::max(std::fabs(v[a][0] - v[b][0]), std::fabs(v[a][1] - v[b][1])));
				}
				const int steps = std::max(1, static_cast<int>(std::ceil(extent * R * 2.0F)));
				for (int si = 0; si <= steps; si++) {
					for (int sj = 0; sj <= steps - si; sj++) {
						const float a = static_cast<float>(si) / steps, b = static_cast<float>(sj) / steps, c = 1.0F - a - b;
						const float X = a * v[0][0] + b * v[1][0] + c * v[2][0];
						const float Y = a * v[0][1] + b * v[1][1] + c * v[2][1];
						const float H = a * v[0][2] + b * v[1][2] + c * v[2][2];
						const int ix = static_cast<int>(X * R), iy = static_cast<int>(Y * R);
						if (ix < 0 || iy < 0 || ix >= mesh->topN || iy >= mesh->topN)
							continue;
						uint16_t &dst = mesh->top[static_cast<size_t>(iy) * mesh->topN + ix];
						dst = std::max<uint16_t>(dst, static_cast<uint16_t>(std::clamp(H + 0.5F, 0.0F, 65535.0F)));
					}
				}
			}
		}
	}
	Log("Quest VR: town models built in {} ms (atlas {}x{})", SDL_GetTicks() - buildStart, mesh->atlasW, mesh->atlasH);
	cachedMesh = mesh;
	cachedOwner = owner;
	questvr::SetTownModel(std::move(mesh), std::move(owner));
}
#endif

/**
 * @brief Start rendering of screen, town variation
 * @param out Buffer to render to
 * @param startPosition Center of view in dPiece coordinates
 */
void DrawView(const Surface &out, Point startPosition)
{
#ifdef _DEBUG
	DebugCoordsMap.clear();
#endif
	Displacement offset = {};
	CalcFirstTilePosition(startPosition, offset);
#ifdef DEVILUTIONX_QUEST_VR
	const bool diorama = questvr::DioramaActive();
	if (diorama) {
		questvr::BeginDioramaView(gnScreenWidth, gnViewportHeight);
		if (leveltype == DTYPE_TOWN) {
			if (!TownMeshBuilt) {
				BuildTownMesh();
				TownMeshBuilt = true;
			}
		} else {
			TownMeshBuilt = false;
		}
		UpdateDungeonKit();
		// Areas outside the dungeon are never drawn: start from black, not from
		// last frame's menus.
		const Surface view = out.subregionY(0, gnViewportHeight);
		for (int y = 0; y < view.h(); y++)
			std::memset(view.at(0, y), 0, view.w());
	}
#endif
	DrawGame(out, startPosition, offset);
	bool mapOnScreen = AutomapActive;
#ifdef DEVILUTIONX_QUEST_VR
	// Diorama: the automap has a floating panel of its own instead of the board.
	if (diorama) {
		static std::optional<OwnedSurface> mapPicture;
		if (AutomapActive) {
			if (!mapPicture || mapPicture->w() != gnScreenWidth || mapPicture->h() != static_cast<int>(gnViewportHeight))
				mapPicture.emplace(static_cast<int>(gnScreenWidth), static_cast<int>(gnViewportHeight));
			for (int y = 0; y < mapPicture->h(); y++)
				std::memset(mapPicture->at(0, y), questvr::DioramaKeyIndex, mapPicture->w());
			DrawAutomap(*mapPicture);
		}
		questvr::SetDioramaMap(AutomapActive ? &*mapPicture : nullptr);
		mapOnScreen = false;
	}
#endif
	if (mapOnScreen) {
		DrawAutomap(out.subregionY(0, gnViewportHeight));
	}
#ifdef DEVILUTIONX_QUEST_VR
	if (diorama) {
		// Labels that belong to places on the map are printed on the board.
		DrawItemNameLabels(out);
		DrawFloatingNumbers(out, startPosition, offset);
		questvr::CaptureBoard(out.subregionY(0, gnViewportHeight), system_palette.data(), leveltype == DTYPE_TOWN);
	}
#endif
#ifdef _DEBUG
	bool debugGridTextNeeded = IsDebugGridTextNeeded();
	if (debugGridTextNeeded || DebugGrid) {
		// force redrawing or debug stuff stays on panel on 640x480 resolution
		RedrawEverything();
		char debugGridTextBuffer[10];
		bool megaTiles = IsDebugGridInMegatiles();

		for (auto m : DebugCoordsMap) {
			Point dunCoords = { m.first % MAXDUNX, m.first / MAXDUNX };
			if (megaTiles && (dunCoords.x % 2 == 1 || dunCoords.y % 2 == 1))
				continue;
			Point pixelCoords = m.second;
			if (megaTiles)
				pixelCoords += Displacement { 0, TILE_HEIGHT / 2 };
			if (*sgOptions.Graphics.zoom)
				pixelCoords *= 2;
			if (debugGridTextNeeded && GetDebugGridText(dunCoords, debugGridTextBuffer)) {
				Size tileSize = { TILE_WIDTH, TILE_HEIGHT };
				if (*sgOptions.Graphics.zoom)
					tileSize *= 2;
				DrawString(out, debugGridTextBuffer, { pixelCoords - Displacement { 0, tileSize.height }, tileSize }, { UiFlags::ColorRed | UiFlags::AlignCenter | UiFlags::VerticalCenter });
			}
			if (DebugGrid) {
				auto DrawDebugSquare = [&out](Point center, Displacement hor, Displacement ver, uint8_t col) {
					auto DrawLine = [&out](Point from, Point to, uint8_t col) {
						int dx = to.x - from.x;
						int dy = to.y - from.y;
						int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
						float ix = dx / (float)steps;
						float iy = dy / (float)steps;
						float sx = from.x;
						float sy = from.y;

						for (int i = 0; i <= steps; i++, sx += ix, sy += iy)
							out.SetPixel({ (int)sx, (int)sy }, col);
					};
					DrawLine(center - hor, center + ver, col);
					DrawLine(center + hor, center + ver, col);
					DrawLine(center - hor, center - ver, col);
					DrawLine(center + hor, center - ver, col);
				};

				Displacement hor = { TILE_WIDTH / 2, 0 };
				Displacement ver = { 0, TILE_HEIGHT / 2 };
				if (*sgOptions.Graphics.zoom) {
					hor *= 2;
					ver *= 2;
				}
				Point center = pixelCoords + hor - ver;

				if (megaTiles) {
					hor *= 2;
					ver *= 2;
				}

				uint8_t col = PAL16_BEIGE;

				DrawDebugSquare(center, hor, ver, col);
			}
		}
	}
#endif
#ifdef DEVILUTIONX_QUEST_VR
	if (!diorama)
#endif
		DrawItemNameLabels(out);
	DrawMonsterHealthBar(out);
#ifdef DEVILUTIONX_QUEST_VR
	if (!diorama)
#endif
		DrawFloatingNumbers(out, startPosition, offset);

	if (stextflag != TalkID::None && !qtextflag)
		DrawSText(out);
	if (invflag) {
		DrawInv(out);
	} else if (sbookflag) {
		DrawSpellBook(out);
	}

	DrawDurIcon(out);

	if (chrflag) {
		DrawChr(out);
	} else if (QuestLogIsOpen) {
		DrawQuestLog(out);
	} else if (IsStashOpen) {
		DrawStash(out);
	}
	DrawLevelUpIcon(out);
	if (ShowUniqueItemInfoBox) {
		DrawUniqueInfo(out);
	}
	if (qtextflag) {
		DrawQText(out);
	}
	if (spselflag) {
		DrawSpellList(out);
	}
	if (DropGoldFlag) {
		DrawGoldSplit(out);
	}
	DrawGoldWithdraw(out);
	if (HelpFlag) {
		DrawHelp(out);
	}
	if (ChatLogFlag) {
		DrawChatLog(out);
	}
	if (IsDiabloMsgAvailable()) {
		DrawDiabloMsg(out);
	}
	if (MyPlayerIsDead) {
		RedBack(out);
	} else if (PauseMode != 0) {
		gmenu_draw_pause(out);
	}

	DrawControllerModifierHints(out);
	DrawPlrMsg(out);
	gmenu_draw(out);
	doom_draw(out);
	DrawInfoBox(out);
	control_update_life_mana(); // Update life/mana totals before rendering any portion of the flask.
#ifdef DEVILUTIONX_QUEST_VR
	// The flask tops rise into the rows where the open windows end: they go on a
	// strip of their own, for the main panel's floating copy.
	questvr::MainStrip mainStrip;
	std::vector<uint8_t> underStrip;
	if (diorama) {
		mainStrip.y = GetMainPanel().position.y - questvr::MainStrip::rows;
		mainStrip.w = out.w();
		mainStrip.pixels.resize(static_cast<size_t>(mainStrip.w) * questvr::MainStrip::rows);
		underStrip.resize(mainStrip.pixels.size());
		for (int y = 0; y < questvr::MainStrip::rows; y++) {
			std::memcpy(&underStrip[static_cast<size_t>(y) * mainStrip.w], out.at(0, mainStrip.y + y), mainStrip.w);
			std::memset(out.at(0, mainStrip.y + y), questvr::DioramaKeyIndex, mainStrip.w);
		}
	}
#endif
	DrawLifeFlaskUpper(out);
	DrawManaFlaskUpper(out);
#ifdef DEVILUTIONX_QUEST_VR
	if (diorama) {
		for (int y = 0; y < questvr::MainStrip::rows; y++) {
			std::memcpy(&mainStrip.pixels[static_cast<size_t>(y) * mainStrip.w], out.at(0, mainStrip.y + y), mainStrip.w);
			std::memcpy(out.at(0, mainStrip.y + y), &underStrip[static_cast<size_t>(y) * mainStrip.w], mainStrip.w);
		}
		const Rectangle &mp = GetMainPanel();
		// Include the flask tops and icons that rise above the panel.
		const questvr::PanelRect mainRect { mp.position.x, mainStrip.y, mp.size.width, mp.size.height + questvr::MainStrip::rows };
		// Windows float on their own; the sheet carries the rest. Text and menus
		// that cross the whole screen keep it in one piece.
		const bool whole = stextflag != TalkID::None || qtextflag || spselflag || HelpFlag || ChatLogFlag || IsDiabloMsgAvailable() || MyPlayerIsDead || PauseMode != 0 || gmenu_is_active() || talkflag;
		auto window = [&](const Rectangle &r, bool open) {
			return open && !whole ? questvr::PanelRect { r.position.x, r.position.y, r.size.width, std::min(r.size.height, static_cast<int>(gnViewportHeight) - r.position.y) } : questvr::PanelRect {};
		};
		const questvr::PanelRect left = window(GetLeftPanel(), IsLeftPanelOpen()), right = window(GetRightPanel(), IsRightPanelOpen());
		const int sheetX0 = left.w > 0 ? left.x + left.w : 0, sheetX1 = right.w > 0 ? right.x : static_cast<int>(gnScreenWidth);
		questvr::SetDioramaPanels(mainRect, { sheetX0, 0, std::max(0, sheetX1 - sheetX0), static_cast<int>(gnViewportHeight) }, left, right, std::move(mainStrip));
	}
#endif
}

/**
 * @brief Display the current average FPS over 1 sec
 */
void DrawFPS(const Surface &out)
{
	static int framesSinceLastUpdate = 0;
	static string_view formatted {};

	if (!frameflag || !gbActive) {
		return;
	}

	framesSinceLastUpdate++;
	uint32_t runtimeInMs = SDL_GetTicks();
	uint32_t msSinceLastUpdate = runtimeInMs - lastFpsUpdateInMs;
	if (msSinceLastUpdate >= 1000) {
		lastFpsUpdateInMs = runtimeInMs;
		constexpr int FpsPow10 = 10;
		const int fps = 1000 * FpsPow10 * framesSinceLastUpdate / msSinceLastUpdate;
		framesSinceLastUpdate = 0;

		static char buf[15] {};
		const char *end = fps >= 100 * FpsPow10
		    ? BufCopy(buf, fps / FpsPow10, " FPS")
		    : BufCopy(buf, fps / FpsPow10, ".", fps % FpsPow10, " FPS");
		formatted = { buf, static_cast<string_view::size_type>(end - buf) };
	};
	DrawString(out, formatted, Point { 8, 68 }, { UiFlags::ColorRed });
}

/**
 * @brief Update part of the screen from the back buffer
 * @param x Back buffer coordinate
 * @param y Back buffer coordinate
 * @param w Back buffer coordinate
 * @param h Back buffer coordinate
 */
void DoBlitScreen(int x, int y, int w, int h)
{
#ifdef DEBUG_DO_BLIT_SCREEN
	const Surface &out = GlobalBackBuffer();
	const uint8_t debugColor = PAL8_RED;
	DrawHorizontalLine(out, Point(x, y), w, debugColor);
	DrawHorizontalLine(out, Point(x, y + h - 1), w, debugColor);
	DrawVerticalLine(out, Point(x, y), h, debugColor);
	DrawVerticalLine(out, Point(x + w - 1, y), h, debugColor);
#endif
	SDL_Rect srcRect = MakeSdlRect(x, y, w, h);
	SDL_Rect dstRect = MakeSdlRect(x, y, w, h);
	BltFast(&srcRect, &dstRect);
}

/**
 * @brief Check render pipeline and update individual screen parts
 * @param out Output surface.
 * @param dwHgt Section of screen to update from top to bottom
 * @param drawDesc Render info box
 * @param drawHp Render health bar
 * @param drawMana Render mana bar
 * @param drawSbar Render belt
 * @param drawBtn Render panel buttons
 */
void DrawMain(const Surface &out, int dwHgt, bool drawDesc, bool drawHp, bool drawMana, bool drawSbar, bool drawBtn)
{
	if (!gbActive || RenderDirectlyToOutputSurface) {
		return;
	}

	assert(dwHgt >= 0 && dwHgt <= gnScreenHeight);

	if (dwHgt > 0) {
		DoBlitScreen(0, 0, gnScreenWidth, dwHgt);
	}
	if (dwHgt < gnScreenHeight) {
		const Point mainPanelPosition = GetMainPanel().position;
		if (drawSbar) {
			DoBlitScreen(mainPanelPosition.x + 204, mainPanelPosition.y + 5, 232, 28);
		}
		if (drawDesc) {
			if (talkflag) {
				// When chat input is displayed, the belt is hidden and the chat moves up.
				DoBlitScreen(mainPanelPosition.x + 171, mainPanelPosition.y + 6, 298, 116);
			} else {
				DoBlitScreen(mainPanelPosition.x + InfoBoxTopLeft.deltaX, mainPanelPosition.y + InfoBoxTopLeft.deltaY,
				    InfoBoxSize.width, InfoBoxSize.height);
			}
		}
		if (drawMana) {
			DoBlitScreen(mainPanelPosition.x + 460, mainPanelPosition.y, 88, 72);
			DoBlitScreen(mainPanelPosition.x + 564, mainPanelPosition.y + 64, 56, 56);
		}
		if (drawHp) {
			DoBlitScreen(mainPanelPosition.x + 96, mainPanelPosition.y, 88, 72);
		}
		if (drawBtn) {
			DoBlitScreen(mainPanelPosition.x + 8, mainPanelPosition.y + 7, 74, 114);
			DoBlitScreen(mainPanelPosition.x + 559, mainPanelPosition.y + 7, 74, 48);
			if (gbIsMultiplayer) {
				DoBlitScreen(mainPanelPosition.x + 86, mainPanelPosition.y + 91, 34, 32);
				DoBlitScreen(mainPanelPosition.x + 526, mainPanelPosition.y + 91, 34, 32);
			}
		}
		if (PrevCursorRect.size.width != 0 && PrevCursorRect.size.height != 0) {
			DoBlitScreen(PrevCursorRect.position.x, PrevCursorRect.position.y, PrevCursorRect.size.width, PrevCursorRect.size.height);
		}
		Rectangle &cursorRect = GetDrawnCursor().rect;
		if (cursorRect.size.width != 0 && cursorRect.size.height != 0) {
			DoBlitScreen(cursorRect.position.x, cursorRect.position.y, cursorRect.size.width, cursorRect.size.height);
		}
	}
}

} // namespace

Displacement GetOffsetForWalking(const AnimationInfo &animationInfo, const Direction dir, bool cameraMode /*= false*/)
{
	// clang-format off
	//                                           South,        SouthWest,    West,         NorthWest,    North,        NorthEast,     East,         SouthEast,
	constexpr Displacement StartOffset[8]    = { {   0, -32 }, {  32, -16 }, {  64,   0 }, {   0,   0 }, {   0,   0 }, {  0,    0 },  { -64,   0 }, { -32, -16 } };
	constexpr Displacement MovingOffset[8]   = { {   0,  32 }, { -32,  16 }, { -64,   0 }, { -32, -16 }, {   0, -32 }, {  32, -16 },  {  64,   0 }, {  32,  16 } };
	// clang-format on

	uint8_t animationProgress = animationInfo.getAnimationProgress();
	Displacement offset = MovingOffset[static_cast<size_t>(dir)];
	offset *= animationProgress;
	offset /= AnimationInfo::baseValueFraction;

	if (cameraMode) {
		offset = -offset;
	} else {
		offset += StartOffset[static_cast<size_t>(dir)];
	}

	return offset;
}

void ClearCursor() // CODE_FIX: this was supposed to be in cursor.cpp
{
	PrevCursorRect = {};
}

void ShiftGrid(int *x, int *y, int horizontal, int vertical)
{
	*x += vertical + horizontal;
	*y += vertical - horizontal;
}

int RowsCoveredByPanel()
{
	auto &mainPanelSize = GetMainPanel().size;
	if (GetScreenWidth() <= mainPanelSize.width) {
		return 0;
	}

	int rows = mainPanelSize.height / TILE_HEIGHT;
	if (*sgOptions.Graphics.zoom) {
		rows /= 2;
	}

	return rows;
}

void CalcTileOffset(int *offsetX, int *offsetY)
{
	uint16_t screenWidth = GetScreenWidth();
	uint16_t viewportHeight = GetViewportHeight();

	int x;
	int y;

	if (!*sgOptions.Graphics.zoom) {
		x = screenWidth % TILE_WIDTH;
		y = viewportHeight % TILE_HEIGHT;
	} else {
		x = (screenWidth / 2) % TILE_WIDTH;
		y = (viewportHeight / 2) % TILE_HEIGHT;
	}

	if (x != 0)
		x = (TILE_WIDTH - x) / 2;
	if (y != 0)
		y = (TILE_HEIGHT - y) / 2;

	*offsetX = x;
	*offsetY = y;
}

void TilesInView(int *rcolumns, int *rrows)
{
	uint16_t screenWidth = GetScreenWidth();
	uint16_t viewportHeight = GetViewportHeight();

	int columns = screenWidth / TILE_WIDTH;
	if ((screenWidth % TILE_WIDTH) != 0) {
		columns++;
	}
	int rows = viewportHeight / TILE_HEIGHT;
	if ((viewportHeight % TILE_HEIGHT) != 0) {
		rows++;
	}

	if (*sgOptions.Graphics.zoom) {
		// Half the number of tiles, rounded up
		if ((columns & 1) != 0) {
			columns++;
		}
		columns /= 2;
		if ((rows & 1) != 0) {
			rows++;
		}
		rows /= 2;
	}

	*rcolumns = columns;
	*rrows = rows;
}

void CalcViewportGeometry()
{
	const int zoomFactor = *sgOptions.Graphics.zoom ? 2 : 1;
	const int screenWidth = GetScreenWidth() / zoomFactor;
	const int screenHeight = GetScreenHeight() / zoomFactor;
	const int panelHeight = GetMainPanel().size.height / zoomFactor;
	const int pixelsToPanel = screenHeight - panelHeight;
	Point playerPosition { screenWidth / 2, pixelsToPanel / 2 };

	if (*sgOptions.Graphics.zoom)
		playerPosition.y += TILE_HEIGHT / 4;

	const int tilesToTop = (playerPosition.y + TILE_HEIGHT - 1) / TILE_HEIGHT;
	const int tilesToLeft = (playerPosition.x + TILE_WIDTH - 1) / TILE_WIDTH;

	// Location of the center of the tile from which to start rendering, relative to the viewport origin
	Point startPosition = playerPosition - Displacement { tilesToLeft * TILE_WIDTH, tilesToTop * TILE_HEIGHT };

	// Position of the tile from which to start rendering in tile space,
	// relative to the tile the player character occupies
	tileShift = { 0, 0 };
	tileShift += Displacement(Direction::North) * tilesToTop;
	tileShift += Displacement(Direction::West) * tilesToLeft;

	// The rendering loop expects to start on a row with fewer columns
	if (tilesToLeft * TILE_WIDTH >= playerPosition.x) {
		startPosition += Displacement { TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
		tileShift += Displacement(Direction::NorthEast);
	} else if (tilesToTop * TILE_HEIGHT < playerPosition.y) {
		// There is one row above the current row that needs to be rendered,
		// but we skip to the row above it because it has too many columns
		startPosition += Displacement { 0, -TILE_HEIGHT };
		tileShift += Displacement(Direction::North);
	}

	// Location of the bottom-left corner of the bounding box around the
	// tile from which to start rendering, relative to the viewport origin
	tileOffset = { startPosition.x - TILE_WIDTH / 2, startPosition.y + TILE_HEIGHT / 2 - 1 };

	// Compute the number of rows to be rendered as well as
	// the number of columns to be rendered in the first row
	const int viewportHeight = GetViewportHeight() / zoomFactor;
	const Point renderStart = startPosition - Displacement { TILE_WIDTH / 2, TILE_HEIGHT / 2 };
	tileRows = (viewportHeight - renderStart.y + TILE_HEIGHT / 2 - 1) / (TILE_HEIGHT / 2);
	tileColums = (screenWidth - renderStart.x + TILE_WIDTH - 1) / TILE_WIDTH;
}

extern SDL_Surface *PalSurface;

void ClearScreenBuffer()
{
	if (HeadlessMode)
		return;

	assert(PalSurface != nullptr);
	SDL_FillRect(PalSurface, nullptr, 0);
}

#ifdef _DEBUG
void ScrollView()
{
	if (!MyPlayer->HoldItem.isEmpty())
		return;

	if (MousePosition.x < 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.y++;
			ViewPosition.x--;
		}
	}
	if (MousePosition.x > gnScreenWidth - 20) {
		if (dmaxPosition.x - 1 <= ViewPosition.x || dminPosition.y >= ViewPosition.y) {
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
		} else {
			ViewPosition.y--;
			ViewPosition.x++;
		}
	}
	if (MousePosition.y < 20) {
		if (dminPosition.y >= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.x--;
			ViewPosition.y--;
		}
	}
	if (MousePosition.y > gnScreenHeight - 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dmaxPosition.x - 1 <= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
		} else {
			ViewPosition.x++;
			ViewPosition.y++;
		}
	}
}
#endif

void EnableFrameCount()
{
	frameflag = true;
	lastFpsUpdateInMs = SDL_GetTicks();
}

void scrollrt_draw_game_screen()
{
	if (HeadlessMode)
		return;

	int hgt = 0;

	if (IsRedrawEverything()) {
		RedrawComplete();
		hgt = gnScreenHeight;
	}

	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);
	DrawMain(out, hgt, false, false, false, false, false);
	DrawCursor(out);

	RenderPresent();
}

void DrawAndBlit()
{
	if (!gbRunGame || HeadlessMode) {
		return;
	}

	int hgt = 0;
	bool drawHealth = IsRedrawComponent(PanelDrawComponent::Health);
	bool drawMana = IsRedrawComponent(PanelDrawComponent::Mana);
	bool drawControlButtons = IsRedrawComponent(PanelDrawComponent::ControlButtons);
	bool drawBelt = IsRedrawComponent(PanelDrawComponent::Belt);
	bool drawChatInput = talkflag;
	bool drawInfoBox = false;
	bool drawCtrlPan = false;

	const Rectangle &mainPanel = GetMainPanel();

	if (gnScreenWidth > mainPanel.size.width || IsRedrawEverything()) {
		drawHealth = true;
		drawMana = true;
		drawControlButtons = true;
		drawBelt = true;
		drawInfoBox = false;
		drawCtrlPan = true;
		hgt = gnScreenHeight;
	} else if (IsRedrawViewport()) {
		drawInfoBox = true;
		drawCtrlPan = false;
		hgt = gnViewportHeight;
	}

	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);

	nthread_UpdateProgressToNextGameTick();

	DrawView(out, ViewPosition);
	if (drawCtrlPan) {
		DrawCtrlPan(out);
	}
	if (drawHealth) {
		DrawLifeFlaskLower(out);
	}
	if (drawMana) {
		DrawManaFlaskLower(out);

		DrawSpell(out);
	}
	if (drawControlButtons) {
		DrawCtrlBtns(out);
	}
	if (drawBelt) {
		DrawInvBelt(out);
	}
	if (drawChatInput) {
		DrawTalkPan(out);
	}
	DrawXPBar(out);
	if (*sgOptions.Gameplay.showHealthValues)
		DrawFlaskValues(out, { mainPanel.position.x + 134, mainPanel.position.y + 28 }, MyPlayer->_pHitPoints >> 6, MyPlayer->_pMaxHP >> 6);
	if (*sgOptions.Gameplay.showManaValues)
		DrawFlaskValues(out, { mainPanel.position.x + mainPanel.size.width - 138, mainPanel.position.y + 28 }, MyPlayer->_pMana >> 6, MyPlayer->_pMaxMana >> 6);

#ifdef DEVILUTIONX_QUEST_VR
	// Diorama: the hand is the only cursor. Pointing at the board it lies on the
	// board; pointing at a panel it is drawn on that panel.
	if (questvr::DioramaActive() && DrawBoardCursor(out))
		; // drawn on the board
	else
#endif
		DrawCursor(out);

	DrawFPS(out);

	DrawMain(out, hgt, drawInfoBox, drawHealth, drawMana, drawBelt, drawControlButtons);

	RedrawComplete();
	for (PanelDrawComponent component : enum_values<PanelDrawComponent>()) {
		if (IsRedrawComponent(component)) {
			RedrawComponentComplete(component);
		}
	}

	RenderPresent();
}

} // namespace devilution
