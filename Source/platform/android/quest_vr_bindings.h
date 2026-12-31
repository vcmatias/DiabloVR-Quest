#pragma once
// Touch controller layout for the Quest build.
// The grips are modifiers: each one switches the buttons of BOTH hands to
// another layer, and holding both grips opens the "system" layer.
// The table below holds the defaults; the player changes them in the VR menu
// (BindingAt gives what is in force, for the input mapping and the guide).

#include <SDL.h>

namespace devilution {
namespace questvr {

enum Layer : int {
	LayerBase = 0,
	LayerLeftGrip,  // panels / menus
	LayerRightGrip, // spells
	LayerBothGrips, // VR system settings
	LayerCount
};

enum PhysicalInput : int {
	InLeftTrigger = 0,
	InX,
	InY,
	InMenu,
	InLeftStick,
	InLeftStickClick,
	InLeftGrip,
	InRightTrigger,
	InA,
	InB,
	InRightStick,
	InRightStickClick,
	InRightGrip,
	InputCount
};

enum class BindKind {
	None,
	Info,      // shown in the guide only (sticks, grips)
	PadButton, // held virtual gamepad button
	PadAxis,   // virtual gamepad trigger axis
	Action,    // DevilutionX padmapper action (by key)
	Internal,  // handled by the VR layer itself
};

enum InternalAction : int {
	InternalNone = 0,
	InternalToggleGuide,
	InternalResetScreen,
};

/** The VR texts are written in Portuguese; in English they come from a table. */
bool TextsInEnglish();
void SetTextsInEnglish(bool english);
const char *Text(const char *portuguese);

struct Binding {
	BindKind kind;
	int value;          // SDL button / axis / InternalAction
	const char *action; // padmapper key for BindKind::Action
	const char *label;  // text shown in the guide (UTF-8)
};

constexpr Binding None { BindKind::None, 0, nullptr, nullptr };
constexpr Binding Info(const char *label) { return { BindKind::Info, 0, nullptr, label }; }
constexpr Binding Pad(int button, const char *label) { return { BindKind::PadButton, button, nullptr, label }; }
constexpr Binding Axis(int axis, const char *label) { return { BindKind::PadAxis, axis, nullptr, label }; }
constexpr Binding Act(const char *key, const char *label) { return { BindKind::Action, 0, key, label }; }
constexpr Binding Sys(int internal, const char *label) { return { BindKind::Internal, internal, nullptr, label }; }

// DevilutionX default padmapper (SDL positions):
//   B (east)  = PrimaryAction (attack / talk / confirm)
//   Y (north) = SecondaryAction (pick up / open)
//   X (west)  = SpellAction (cast active spell)
//   A (south) = CancelAction (close / back)
constexpr Binding DefaultBindings[LayerCount][InputCount] = {
	// LayerBase
	{
	    /* InLeftTrigger     */ Pad(SDL_CONTROLLER_BUTTON_X, "Lançar feitiço"),
	    /* InX               */ Pad(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "Poção de vida"),
	    /* InY               */ Pad(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "Poção de mana"),
	    /* InMenu            */ Act("ToggleGameMenu1", "Menu do jogo"),
	    /* InLeftStick       */ Info("Andar"),
	    /* InLeftStickClick  */ Act("Toggle Automap", "Automapa"),
	    /* InLeftGrip        */ Info("Segure: Painéis"),
	    /* InRightTrigger    */ Pad(SDL_CONTROLLER_BUTTON_B, "Atacar / falar"),
	    /* InA               */ Pad(SDL_CONTROLLER_BUTTON_Y, "Pegar / abrir"),
	    /* InB               */ Pad(SDL_CONTROLLER_BUTTON_A, "Fechar / lista feitiços"),
	    /* InRightStick      */ Info("Tela: ↔ girar · ↕ subir"),
	    /* InRightStickClick */ Act("Item Highlighting", "Mostrar itens (segure)"),
	    /* InRightGrip       */ Info("Segure: Feitiços"),
	},
	// LayerLeftGrip: panels
	{
	    /* InLeftTrigger     */ Act("Zoom", "Zoom"),
	    /* InX               */ Act("QuestLog", "Missões"),
	    /* InY               */ Act("SpellBook", "Livro de feitiços"),
	    /* InMenu            */ Act("QuickSave", "Salvar rápido"),
	    /* InLeftStick       */ Info("Andar"),
	    /* InLeftStickClick  */ Act("Help", "Ajuda"),
	    /* InLeftGrip        */ Info("(segurando)"),
	    /* InRightTrigger    */ Act("DisplaySpells", "Escolher feitiço"),
	    /* InA               */ Act("Inventory", "Inventário"),
	    /* InB               */ Act("Character", "Personagem"),
	    /* InRightStick      */ Info("Tela: ↕ distância · ↔ tamanho"),
	    /* InRightStickClick */ Act("Toggle Item Highlighting", "Fixar itens visíveis"),
	    /* InRightGrip       */ Info("+ esquerdo: Sistema"),
	},
	// LayerRightGrip: spells
	{
	    /* InLeftTrigger     */ Act("QuickSpell5", "Feitiço rápido 5"),
	    /* InX               */ Act("QuickSpell3", "Feitiço rápido 3"),
	    /* InY               */ Act("QuickSpell4", "Feitiço rápido 4"),
	    /* InMenu            */ Act("QuickLoad", "Carregar rápido"),
	    /* InLeftStick       */ Info("Andar"),
	    /* InLeftStickClick  */ Act("ToggleStandGround", "Ficar parado (alterna)"),
	    /* InLeftGrip        */ Info("+ direito: Sistema"),
	    /* InRightTrigger    */ Act("QuickSpell6", "Feitiço rápido 6"),
	    /* InA               */ Act("QuickSpell1", "Feitiço rápido 1"),
	    /* InB               */ Act("QuickSpell2", "Feitiço rápido 2"),
	    /* InRightStick      */ Info("Tela: ↕ inclinar · ↔ curvar"),
	    /* InRightStickClick */ Act("BeltItem1", "Usar cinto 1"),
	    /* InRightGrip       */ Info("(segurando)"),
	},
	// LayerBothGrips: VR system
	{
	    /* InLeftTrigger     */ Sys(InternalResetScreen, "Tela na posição padrão"),
	    /* InX               */ None,
	    /* InY               */ None,
	    /* InMenu            */ None,
	    /* InLeftStick       */ Info("Andar"),
	    /* InLeftStickClick  */ None,
	    /* InLeftGrip        */ Info("(segurando)"),
	    /* InRightTrigger    */ None,
	    /* InA               */ Sys(InternalToggleGuide, "Mostrar/ocultar guia"),
	    /* InB               */ None,
	    /* InRightStick      */ None,
	    /* InRightStickClick */ None,
	    /* InRightGrip       */ Info("(segurando)"),
	},
};

constexpr const char *LayerTitle[LayerCount] = { "Controles", "Painéis", "Feitiços", "Sistema VR" };

/** Something a button can do; `id` is its name in vr_screen.cfg. */
struct ButtonFunction {
	const char *id;
	int page; // of the list in the VR menu
	Binding binding;
};

constexpr int FunctionPages = 3;
constexpr const char *FunctionPageTitle[FunctionPages] = { "Ações", "Painéis", "Feitiços e Cinto" };

constexpr ButtonFunction ButtonFunctions[] = {
	{ "none", -1, None },
	{ "attack", 0, Pad(SDL_CONTROLLER_BUTTON_B, "Atacar / falar") },
	{ "use", 0, Pad(SDL_CONTROLLER_BUTTON_Y, "Pegar / abrir") },
	{ "cast", 0, Pad(SDL_CONTROLLER_BUTTON_X, "Lançar feitiço") },
	{ "close", 0, Pad(SDL_CONTROLLER_BUTTON_A, "Fechar / lista feitiços") },
	{ "health", 0, Pad(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "Poção de vida") },
	{ "mana", 0, Pad(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "Poção de mana") },
	{ "automap", 0, Act("Toggle Automap", "Automapa") },
	{ "items", 0, Act("Item Highlighting", "Mostrar itens (segure)") },
	{ "itemson", 0, Act("Toggle Item Highlighting", "Fixar itens visíveis") },
	{ "stand", 0, Act("ToggleStandGround", "Ficar parado (alterna)") },
	{ "zoom", 0, Act("Zoom", "Zoom") },
	{ "inventory", 1, Act("Inventory", "Inventário") },
	{ "character", 1, Act("Character", "Personagem") },
	{ "quests", 1, Act("QuestLog", "Missões") },
	{ "spellbook", 1, Act("SpellBook", "Livro de feitiços") },
	{ "speedbook", 1, Act("DisplaySpells", "Escolher feitiço") },
	{ "menu", 1, Act("ToggleGameMenu1", "Menu do jogo") },
	{ "save", 1, Act("QuickSave", "Salvar rápido") },
	{ "load", 1, Act("QuickLoad", "Carregar rápido") },
	{ "help", 1, Act("Help", "Ajuda") },
	{ "guide", 1, Sys(InternalToggleGuide, "Mostrar/ocultar guia") },
	{ "reset", 1, Sys(InternalResetScreen, "Tela na posição padrão") },
	{ "spell1", 2, Act("QuickSpell1", "Feitiço rápido 1") },
	{ "spell2", 2, Act("QuickSpell2", "Feitiço rápido 2") },
	{ "spell3", 2, Act("QuickSpell3", "Feitiço rápido 3") },
	{ "spell4", 2, Act("QuickSpell4", "Feitiço rápido 4") },
	{ "spell5", 2, Act("QuickSpell5", "Feitiço rápido 5") },
	{ "spell6", 2, Act("QuickSpell6", "Feitiço rápido 6") },
	{ "spell7", 2, Act("QuickSpell7", "Feitiço rápido 7") },
	{ "spell8", 2, Act("QuickSpell8", "Feitiço rápido 8") },
	{ "belt1", 2, Act("BeltItem1", "Usar cinto 1") },
	{ "belt2", 2, Act("BeltItem2", "Usar cinto 2") },
	{ "belt3", 2, Act("BeltItem3", "Usar cinto 3") },
	{ "belt4", 2, Act("BeltItem4", "Usar cinto 4") },
	{ "belt5", 2, Act("BeltItem5", "Usar cinto 5") },
	{ "belt6", 2, Act("BeltItem6", "Usar cinto 6") },
	{ "belt7", 2, Act("BeltItem7", "Usar cinto 7") },
	{ "belt8", 2, Act("BeltItem8", "Usar cinto 8") },
};
constexpr int ButtonFunctionCount = sizeof(ButtonFunctions) / sizeof(ButtonFunctions[0]);

/** The player may give this button another function (sticks, grips and the way into the menu are fixed). */
constexpr bool CanRebind(int layer, int input)
{
	return input != InLeftStick && input != InRightStick && input != InLeftGrip && input != InRightGrip
	    && !(layer == LayerBase && input == InMenu);
}

/** What the button does now. Any thread. */
const Binding &BindingAt(int layer, int input);
/** Index in ButtonFunctions, now and as delivered. */
int FunctionAt(int layer, int input);
int DefaultFunction(int layer, int input);
void SetFunction(int layer, int input, int function);
/** By name, for the settings file; unknown names are ignored. */
void SetFunction(int layer, int input, const char *id);
void ResetFunctions();

} // namespace questvr
} // namespace devilution
