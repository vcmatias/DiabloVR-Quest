#pragma once

#include <SDL.h>

#include "controls/controller.h"
#include "controls/controller_motion.h"

namespace devilution {

inline int PollEvent(SDL_Event *event)
{
	int result = SDL_PollEvent(event);
#ifdef DEVILUTIONX_QUEST_VR
	// On Quest the 2D Android window is hidden behind the OpenXR session.
	// Ignore the resulting hide/focus-loss events so the game keeps running.
	while (result != 0 && event->type == SDL_WINDOWEVENT
	    && (event->window.event == SDL_WINDOWEVENT_HIDDEN || event->window.event == SDL_WINDOWEVENT_MINIMIZED
	        || event->window.event == SDL_WINDOWEVENT_FOCUS_LOST || event->window.event == SDL_WINDOWEVENT_LEAVE)) {
		result = SDL_PollEvent(event);
	}
#endif
	if (result != 0) {
		UnlockControllerState(*event);
		ProcessControllerMotion(*event);
	}

	return result;
}

} // namespace devilution
