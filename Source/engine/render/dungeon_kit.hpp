#pragma once
/**
 * @file dungeon_kit.hpp
 *
 * Diorama (Quest VR): the dungeons as solid 3D pieces. Every megatile (2x2
 * tiles) of a level has a shape made in Blender (tools/dungeonkit), painted on
 * level load with the game's own art of that megatile.
 */
#include <functional>

#include "engine/point.hpp"
#include "engine/surface.hpp"

namespace devilution {

/** Keeps the kit for the current level ready (call once per drawn view, diorama only). */
void UpdateDungeonKit();
/** The tile belongs to a megatile shown as a 3D piece. */
bool IsDungeonKitTile(Point tile);
/** Stairs: plain ground on the floor behind their 3D shape. position: bottom-left of the tile on screen. */
void PatchStairFloor(const Surface &out, Point tile, Point position);
/** The current level is shown with the kit. */
bool DungeonKitActive();
/**
 * Tiles of the pieces without a solid shape (hell's rib cages and horns, the
 * cathedral's altar, cave formations): the whole group stands as one picture
 * that keeps facing the viewer. position: bottom-left of the tile on screen;
 * printFloor prints the column's floor. Returns false for any other tile.
 */
bool DrawDungeonScenery(const Surface &out, Point tile, Point position, const std::function<void()> &printFloor);

} // namespace devilution
