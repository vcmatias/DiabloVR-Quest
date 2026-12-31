#pragma once

#include <SDL.h>

namespace devilution {
namespace questvr {

/** Starts the OpenXR thread (once). Safe to call every frame. */
void EnsureStarted();

/** True once the OpenXR session is running and owns the display. */
bool IsActive();

/**
 * Called from RenderPresent on the game thread.
 * Copies the finished frame for the VR compositor and applies the latest
 * controller state (virtual gamepad + laser pointer mouse events).
 */
void SubmitFrame(SDL_Surface *surface, SDL_Renderer *renderer);

// For the VR menu (game thread).
/** 0 = big screen, 1 = old PC, 2 = diorama. */
int ScreenModeNow();
void RequestScreenMode(int mode);
bool GuideShown();
void RequestGuide(bool shown);
/** Puts the screen or board (and the panels) back where they were as delivered. */
void RequestScreenReset();
/** The buttons' functions changed: redraw the guide and save. */
void ButtonsChanged();

} // namespace questvr
} // namespace devilution
