// Desktop stand-in for quest_vr.cpp (cmake -DQUESTVR_DESKTEST=ON): no headset,
// the game reads commands from the file in QUESTVR_SCRIPT, one per line:
// "wait N" (frames), "key NAME", "click X Y", "point X Y", "cheat @...",
// "mode N", "sfx N", "action KEY", "shot FILE", "quit".

#include "platform/android/quest_vr.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "DiabloUI/diabloui.h"
#include "effects.h"
#include "engine/palette.h"
#include "platform/android/quest_vr_bindings.h"
#include "platform/android/quest_vr_diorama.h"

namespace devilution {
extern bool gbRunGame;
void QuestVrCheat(const char *what);
bool QuestVrTriggerPadAction(const char *key, bool pressed);
namespace questvr {
namespace {
int gMode = 0;
bool gGuide = true;

void Key(const std::string &name)
{
	for (int k = 0; k < 2; k++) {
		SDL_Event e;
		SDL_zero(e);
		e.type = k == 0 ? SDL_KEYDOWN : SDL_KEYUP;
		e.key.state = k == 0 ? SDL_PRESSED : SDL_RELEASED;
		e.key.keysym.sym = SDL_GetKeyFromName(name.c_str());
		e.key.keysym.scancode = SDL_GetScancodeFromKey(e.key.keysym.sym);
		SDL_PushEvent(&e);
	}
}

void Mouse(int x, int y, bool click)
{
	for (int k = 0; k < (click ? 3 : 1); k++) {
		SDL_Event e;
		SDL_zero(e);
		e.type = k == 0 ? SDL_MOUSEMOTION : k == 1 ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
		if (k == 0) {
			e.motion.x = x;
			e.motion.y = y;
		} else {
			e.button.button = SDL_BUTTON_LEFT;
			e.button.state = k == 1 ? SDL_PRESSED : SDL_RELEASED;
			e.button.x = x;
			e.button.y = y;
		}
		SDL_PushEvent(&e);
	}
}

void Shot(SDL_Surface *s, const std::string &file)
{
	SDL_Surface *rgb = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_SaveBMP(rgb, file.c_str());
	SDL_FreeSurface(rgb);
}
} // namespace

void EnsureStarted() { }
bool IsActive() { return false; }
int ScreenModeNow() { return gMode; }
void RequestScreenMode(int mode)
{
	gMode = mode;
	SetDioramaActive(mode == 2);
}
bool GuideShown() { return gGuide; }
void RequestGuide(bool shown) { gGuide = shown; }
void RequestScreenReset() { std::fprintf(stderr, "desk: reset\n"); }
void ButtonsChanged()
{
	for (int l = 0; l < LayerCount; l++)
		for (int i = 0; i < InputCount; i++)
			if (CanRebind(l, i) && FunctionAt(l, i) != DefaultFunction(l, i))
				std::fprintf(stderr, "desk: button%d.%d=%s\n", l, i, ButtonFunctions[FunctionAt(l, i)].id);
	std::fprintf(stderr, "desk: --\n");
}

void SubmitFrame(SDL_Surface *surface, SDL_Renderer * /*renderer*/)
{
	static std::ifstream script { std::getenv("QUESTVR_SCRIPT") != nullptr ? std::getenv("QUESTVR_SCRIPT") : "/dev/null" };
	static int wait = 0;
	if (DioramaActive()) {
		DioramaFrame f;
		BuildDioramaFrame(f);
	}
	if (wait > 0) {
		wait--;
		return;
	}
	std::string cmd;
	while (wait == 0 && script >> cmd) {
		std::string a;
		int x = 0, y = 0;
		if (cmd == "wait") {
			script >> wait;
		} else if (cmd == "key") {
			script >> a;
			Key(a);
		} else if (cmd == "enter") {
			if (!gbRunGame)
				Key("Return");
		} else if (cmd == "click" || cmd == "point") {
			script >> x >> y;
			Mouse(x, y, cmd == "click");
		} else if (cmd == "cheat") {
			script >> a;
			QuestVrCheat(a.c_str());
		} else if (cmd == "mode") {
			script >> x;
			RequestScreenMode(x);
		} else if (cmd == "action") { // what a controller button bound to a padmapper action does
			script >> a;
			const bool ok = QuestVrTriggerPadAction(a.c_str(), true);
			QuestVrTriggerPadAction(a.c_str(), false);
			std::fprintf(stderr, "desk: action %s %s\n", a.c_str(), ok ? "ok" : "not available");
		} else if (cmd == "sfx") {
			script >> x;
			PlaySFX(static_cast<_sfx_id>(x));
			continue;
		} else if (cmd == "shot") {
			script >> a;
			Shot(surface, a);
		} else if (cmd == "quit") {
			std::fflush(nullptr);
			std::_Exit(0);
		}
		if (wait == 0)
			wait = 3;
	}
}

} // namespace questvr
} // namespace devilution
