#include "platform/android/quest_vr_menu.h"

#include <cstdlib>
#include <string>
#include <vector>

#include "DiabloUI/ui_flags.hpp"
#include "control.h"
#include "effects.h"
#include "engine/backbuffer_state.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "gamemenu.h"
#include "gmenu.h"
#include "platform/android/quest_vr.h"
#include "platform/android/quest_vr_bindings.h"
#include "utils/ui_fwd.h"

namespace devilution {
namespace questvr {
namespace {

// ---------------------------------------------------------------------------
// First page: the game's own big menu items
// ---------------------------------------------------------------------------
constexpr const char *ViewNames[] = { "Visão: Telão", "Visão: PC Antigo", "Visão: Diorama" };

void ChangeView(bool activate);
void OpenButtons(bool activate);
void ToggleGuide(bool activate);
void ResetView(bool activate);
void ChangeLanguage(bool activate);
void BackToGameMenu(bool activate);

TMenuItem VrItems[] = {
	{ GMENU_ENABLED, ViewNames[0], &ChangeView },
	{ GMENU_ENABLED, "Alterar Controles", &OpenButtons },
	{ GMENU_ENABLED, "Guia: Ligado", &ToggleGuide },
	{ GMENU_ENABLED, "Restaurar Posição", &ResetView },
	{ GMENU_ENABLED, "Idioma: Português", &ChangeLanguage },
	{ GMENU_ENABLED, "Voltar", &BackToGameMenu },
	{ GMENU_ENABLED, nullptr, nullptr },
};

void UpdateVrItems()
{
	VrItems[0].pszStr = Text(ViewNames[ScreenModeNow() % 3]);
	VrItems[1].pszStr = Text("Alterar Controles");
	VrItems[2].pszStr = Text(GuideShown() ? "Guia: Ligado" : "Guia: Desligado");
	VrItems[3].pszStr = Text("Restaurar Posição");
	VrItems[4].pszStr = Text("Idioma: Português");
	VrItems[5].pszStr = Text("Voltar");
}

void ChangeView(bool /*activate*/)
{
	RequestScreenMode((ScreenModeNow() + 1) % 3);
	RedrawEverything();
}

void ToggleGuide(bool /*activate*/)
{
	RequestGuide(!GuideShown());
}

void ResetView(bool /*activate*/)
{
	RequestScreenReset();
}

void ChangeLanguage(bool /*activate*/)
{
	SetTextsInEnglish(!TextsInEnglish());
	ButtonsChanged(); // draws the guide again and saves
}

void BackToGameMenu(bool /*activate*/)
{
	gamemenu_on();
}

// ---------------------------------------------------------------------------
// Buttons: a list per grip layer, and the list of functions
// ---------------------------------------------------------------------------
constexpr const char *LayerTabs[LayerCount] = { "Sem Grip", "Grip Esq.", "Grip Dir.", "Dois Grips" };

struct ButtonRow {
	PhysicalInput input;
	const char *name;
};
constexpr ButtonRow ButtonRows[] = {
	{ InLeftTrigger, "Gatilho Esq." },
	{ InX, "Botão X" },
	{ InY, "Botão Y" },
	{ InLeftStickClick, "Clique Esq." },
	{ InMenu, "Botão Menu" },
	{ InRightTrigger, "Gatilho Dir." },
	{ InA, "Botão A" },
	{ InB, "Botão B" },
	{ InRightStickClick, "Clique Dir." },
};

enum class Page { Buttons,
	Functions };

/** Something to choose on a page. */
struct Widget {
	enum Kind { Tab,
		Row,
		Function,
		Default,
		Back } kind;
	int value;
	Rectangle rect;
	std::string text;
	std::string detail; // right half of a row
	bool marked = false;
};

Page gPage = Page::Buttons;
int gLayer = LayerBase;
int gInput = InLeftTrigger;
int gFunctionPage = 0;
int gFocus = 0;
Point gLastMouse { -1, -1 };

constexpr int BoxWidth = 624;
constexpr int BoxHeight = 344;
constexpr int LineHeight = 25;

const char *InputName(int input)
{
	for (const ButtonRow &r : ButtonRows)
		if (r.input == input)
			return Text(r.name);
	return "";
}

std::string FunctionName(int function)
{
	return function == 0 ? "-" : Text(ButtonFunctions[function].binding.label);
}

std::vector<Widget> Widgets()
{
	std::vector<Widget> w;
	const Point ui = GetUIRectangle().position;
	const int left = ui.x + (640 - BoxWidth) / 2, top = ui.y + 4;
	const int footer = top + BoxHeight - LineHeight - 6;
	auto tabs = [&](const char *const *names, int count, int current) {
		const int each = (BoxWidth - 16) / count;
		for (int i = 0; i < count; i++)
			w.push_back({ Widget::Tab, i, { { left + 8 + i * each, top + 38 }, { each, LineHeight } }, Text(names[i]), "", i == current });
	};
	if (gPage == Page::Buttons) {
		tabs(LayerTabs, LayerCount, gLayer);
		int y = top + 38 + LineHeight + 9;
		for (const ButtonRow &r : ButtonRows) {
			if (!CanRebind(gLayer, r.input))
				continue;
			const int f = FunctionAt(gLayer, r.input);
			w.push_back({ Widget::Row, r.input, { { left + 40, y }, { BoxWidth - 80, LineHeight } }, Text(r.name), FunctionName(f), f != DefaultFunction(gLayer, r.input) });
			y += LineHeight;
		}
		w.push_back({ Widget::Default, 0, { { left + 40, footer }, { 300, LineHeight } }, Text("Restaurar Padrão"), "" });
		w.push_back({ Widget::Back, 0, { { left + BoxWidth - 160, footer }, { 120, LineHeight } }, Text("Voltar"), "" });
	} else {
		tabs(FunctionPageTitle, FunctionPages, gFunctionPage);
		const int now = FunctionAt(gLayer, gInput);
		int n = 0, count = 0;
		for (const ButtonFunction &f : ButtonFunctions)
			count += f.page == gFunctionPage ? 1 : 0;
		const int rows = (count + 1) / 2;
		for (int i = 0; i < ButtonFunctionCount; i++) {
			if (ButtonFunctions[i].page != gFunctionPage)
				continue;
			const int column = n / rows, line = n % rows;
			w.push_back({ Widget::Function, i, { { left + 8 + column * ((BoxWidth - 16) / 2), top + 38 + LineHeight + 9 + line * LineHeight }, { (BoxWidth - 16) / 2, LineHeight } }, Text(ButtonFunctions[i].binding.label), "", i == now });
			n++;
		}
		w.push_back({ Widget::Function, 0, { { left + 40, footer }, { 300, LineHeight } }, Text("Sem Função"), "", now == 0 });
		w.push_back({ Widget::Back, 0, { { left + BoxWidth - 160, footer }, { 120, LineHeight } }, Text("Voltar"), "" });
	}
	if (gFocus >= static_cast<int>(w.size()))
		gFocus = static_cast<int>(w.size()) - 1;
	return w;
}

void FocusOn(Widget::Kind kind, int value)
{
	const std::vector<Widget> w = Widgets();
	for (int i = 0; i < static_cast<int>(w.size()); i++)
		if (w[i].kind == kind && w[i].value == value)
			gFocus = i;
}

void OpenFunctions(int input)
{
	gInput = input;
	gPage = Page::Functions;
	const int now = FunctionAt(gLayer, gInput);
	gFunctionPage = std::max(0, ButtonFunctions[now].page);
	gFocus = 0;
	FocusOn(Widget::Function, now);
}

void OpenButtonList()
{
	gPage = Page::Buttons;
	gFocus = 0;
	FocusOn(Widget::Row, gInput);
}

void GoBack()
{
	if (gPage == Page::Functions)
		OpenButtonList();
	else
		OpenVrMenu(true);
}

void Activate(const Widget &w)
{
	PlaySFX(IS_TITLEMOV);
	switch (w.kind) {
	case Widget::Tab:
		(gPage == Page::Buttons ? gLayer : gFunctionPage) = w.value;
		FocusOn(Widget::Tab, w.value);
		break;
	case Widget::Row:
		OpenFunctions(w.value);
		break;
	case Widget::Function:
		SetFunction(gLayer, gInput, w.value);
		ButtonsChanged();
		OpenButtonList();
		break;
	case Widget::Default:
		ResetFunctions();
		ButtonsChanged();
		break;
	case Widget::Back:
		GoBack();
		break;
	}
}

int WidgetUnder(const std::vector<Widget> &w, Point p)
{
	for (int i = 0; i < static_cast<int>(w.size()); i++)
		if (w[i].rect.contains(p))
			return i;
	return -1;
}

void DrawButtonsPage(const Surface &out)
{
	const std::vector<Widget> w = Widgets();
	if (MousePosition != gLastMouse) { // pointing chooses, like the stick
		gLastMouse = MousePosition;
		const int under = WidgetUnder(w, MousePosition);
		if (under >= 0)
			gFocus = under;
	}
	const Point ui = GetUIRectangle().position;
	const int left = ui.x + (640 - BoxWidth) / 2, top = ui.y + 4;
	DrawHalfTransparentRectTo(out, left, top, BoxWidth, BoxHeight);
	DrawHalfTransparentRectTo(out, left, top, BoxWidth, BoxHeight);
	std::string title = Text("Controles");
	if (gPage == Page::Functions) {
		title = InputName(gInput);
		if (gLayer != LayerBase)
			title += std::string(" + ") + Text(LayerTabs[gLayer]);
	}
	DrawString(out, title, Rectangle { { left, top + 2 }, { BoxWidth, 36 } }, { UiFlags::FontSize30 | UiFlags::ColorWhitegold | UiFlags::AlignCenter, 1 });

	for (int i = 0; i < static_cast<int>(w.size()); i++) {
		const Widget &it = w[i];
		const bool focus = i == gFocus;
		const bool centered = it.kind == Widget::Tab;
		// Gold: the open tab, the function in force, a function changed by the player.
		const UiFlags color = it.marked && it.kind != Widget::Row ? UiFlags::ColorWhitegold : it.kind == Widget::Tab && !focus ? UiFlags::ColorButtonface : UiFlags::ColorWhite;
		const Point at = it.rect.position + Displacement { centered ? 0 : 22, 0 };
		const Rectangle area { at, { it.rect.size.width - (centered ? 0 : 22), it.rect.size.height } };
		DrawString(out, it.text, area, { color | UiFlags::FontSize24 | (centered ? UiFlags::AlignCenter : UiFlags::None), 1 });
		if (it.kind == Widget::Row) {
			const int half = 210;
			DrawString(out, it.detail, Rectangle { at + Displacement { half, 0 }, { area.size.width - half, area.size.height } },
			    { UiFlags::FontSize24 | (it.marked ? UiFlags::ColorWhitegold : UiFlags::ColorWhite), 1 });
		}
		if (focus) {
			const ClxSprite spinner = (*pSPentSpn2Cels)[PentSpn2Spin()];
			const int tw = GetLineWidth(it.text, GameFont24, 1);
			const int x = centered ? it.rect.position.x + (it.rect.size.width - tw) / 2 - 18 : it.rect.position.x + 2;
			ClxDraw(out, { x, it.rect.position.y + 19 }, spinner);
		}
	}
}

void MoveButtonsPage(int dx, int dy);

bool PressButtonsPage(SDL_Keycode key)
{
	switch (key) {
	case SDLK_KP_ENTER:
	case SDLK_RETURN: {
		const std::vector<Widget> w = Widgets();
		Activate(w[gFocus]);
		return true;
	}
	case SDLK_UP:
	case SDLK_DOWN:
		MoveButtonsPage(0, key == SDLK_DOWN ? 1 : -1);
		return true;
	case SDLK_LEFT:
	case SDLK_RIGHT:
		MoveButtonsPage(key == SDLK_RIGHT ? 1 : -1, 0);
		return true;
	case SDLK_ESCAPE:
		PlaySFX(IS_TITLEMOV);
		GoBack();
		return true;
	default:
		return true;
	}
}

void ClickButtonsPage(Point p)
{
	const std::vector<Widget> w = Widgets();
	const int under = WidgetUnder(w, p);
	if (under >= 0) {
		gFocus = under;
		Activate(w[under]);
	}
}

/** The nearest choice in that direction. */
void MoveButtonsPage(int dx, int dy)
{
	const std::vector<Widget> w = Widgets();
	auto centre = [](const Widget &x) { return Point { x.rect.position.x + x.rect.size.width / 2, x.rect.position.y + x.rect.size.height / 2 }; };
	if (dy != 0)
		dx = 0;
	const Point from = centre(w[gFocus]);
	int best = -1, bestCost = 1 << 30;
	for (int i = 0; i < static_cast<int>(w.size()); i++) {
		const Point to = centre(w[i]);
		const int ahead = dy != 0 ? (to.y - from.y) * dy : (to.x - from.x) * dx;
		const int aside = std::abs(dy != 0 ? to.x - from.x : to.y - from.y);
		if (i == gFocus || ahead <= 0 || (dx != 0 && aside > 0))
			continue;
		const int cost = ahead * (dy != 0 ? 8 : 1) + aside;
		if (cost < bestCost) {
			bestCost = cost;
			best = i;
		}
	}
	if (best >= 0) {
		gFocus = best;
		PlaySFX(IS_TITLEMOV);
	}
}

const GMenuPage ButtonsPage { &DrawButtonsPage, &PressButtonsPage, &ClickButtonsPage, &MoveButtonsPage };

void OpenButtons(bool /*activate*/)
{
	gmenu_set_items(VrItems, nullptr);
	gmenu_set_page(&ButtonsPage);
	gLayer = LayerBase;
	gInput = InLeftTrigger;
	gLastMouse = MousePosition;
	OpenButtonList();
}

} // namespace

void OpenVrMenu(bool /*activate*/)
{
	gmenu_set_items(VrItems, UpdateVrItems);
}

} // namespace questvr
} // namespace devilution
