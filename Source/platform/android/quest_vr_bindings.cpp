#include "platform/android/quest_vr_bindings.h"

#include <atomic>
#include <cstring>

namespace devilution {
namespace questvr {
namespace {

// -1 = as delivered. Written by the menu (game thread), read by the XR thread.
struct Table {
	std::atomic<int> at[LayerCount][InputCount];
	Table()
	{
		for (auto &layer : at)
			for (auto &f : layer)
				f = -1;
	}
};
Table gTable;

std::atomic<bool> gEnglish { false };

constexpr const char *English[][2] = {
	{ "Visão: Telão", "View: Big Screen" },
	{ "Visão: PC Antigo", "View: Old PC" },
	{ "Visão: Diorama", "View: Diorama" },
	{ "Alterar Controles", "Change Controls" },
	{ "Guia: Ligado", "Guide: On" },
	{ "Guia: Desligado", "Guide: Off" },
	{ "Restaurar Posição", "Reset Position" },
	{ "Idioma: Português", "Language: English" },
	{ "Voltar", "Back" },
	{ "Sem Grip", "No Grip" },
	{ "Grip Esq.", "Left Grip" },
	{ "Grip Dir.", "Right Grip" },
	{ "Dois Grips", "Both Grips" },
	{ "Gatilho Esq.", "Left Trigger" },
	{ "Botão X", "X Button" },
	{ "Botão Y", "Y Button" },
	{ "Clique Esq.", "Left Click" },
	{ "Botão Menu", "Menu Button" },
	{ "Gatilho Dir.", "Right Trigger" },
	{ "Botão A", "A Button" },
	{ "Botão B", "B Button" },
	{ "Clique Dir.", "Right Click" },
	{ "Restaurar Padrão", "Restore Defaults" },
	{ "Sem Função", "No Function" },
	{ "Controles", "Controls" },
	{ "Gatilho", "Trigger" },
	{ "Analógico", "Stick" },
	{ "Clique", "Click" },
	{ "MÃO ESQUERDA", "LEFT HAND" },
	{ "MÃO DIREITA", "RIGHT HAND" },
	{ "Toque 2x no grip: mostrar/ocultar guia", "Double-tap a grip: show/hide this guide" },
	{ "Caneta toca os menus; grip dir. arrasta painel", "The pen touches menus; right grip drags panels" },
	{ "Lançar feitiço", "Cast spell" },
	{ "Poção de vida", "Health potion" },
	{ "Poção de mana", "Mana potion" },
	{ "Menu do jogo", "Game menu" },
	{ "Andar", "Walk" },
	{ "Automapa", "Automap" },
	{ "Segure: Painéis", "Hold: Panels" },
	{ "Atacar / falar", "Attack / talk" },
	{ "Pegar / abrir", "Pick up / open" },
	{ "Fechar / lista feitiços", "Close / spell list" },
	{ "Tela: ↔ girar · ↕ subir", "Screen: ↔ turn · ↕ raise" },
	{ "Mostrar itens (segure)", "Show items (hold)" },
	{ "Segure: Feitiços", "Hold: Spells" },
	{ "Missões", "Quests" },
	{ "Livro de feitiços", "Spell book" },
	{ "Salvar rápido", "Quick save" },
	{ "Ajuda", "Help" },
	{ "(segurando)", "(holding)" },
	{ "Escolher feitiço", "Choose spell" },
	{ "Inventário", "Inventory" },
	{ "Personagem", "Character" },
	{ "Tela: ↕ distância · ↔ tamanho", "Screen: ↕ distance · ↔ size" },
	{ "Fixar itens visíveis", "Keep items shown" },
	{ "+ esquerdo: Sistema", "+ left: System" },
	{ "Carregar rápido", "Quick load" },
	{ "Ficar parado (alterna)", "Stand ground (toggle)" },
	{ "+ direito: Sistema", "+ right: System" },
	{ "Tela: ↕ inclinar · ↔ curvar", "Screen: ↕ tilt · ↔ curve" },
	{ "Tela na posição padrão", "Screen to default place" },
	{ "Mostrar/ocultar guia", "Show/hide guide" },
	{ "Painéis", "Panels" },
	{ "Feitiços", "Spells" },
	{ "Sistema VR", "VR System" },
	{ "Ações", "Actions" },
	{ "Feitiços e Cinto", "Spells and Belt" },
	{ "MAIÚSC", "SHIFT" },
	{ "Maiúsc", "Shift" },
	{ "Espaço", "Space" },
	{ "Apagar", "Delete" },
	{ "Feitiço rápido 1", "Quick spell 1" },
	{ "Usar cinto 1", "Use belt 1" },
	{ "Feitiço rápido 2", "Quick spell 2" },
	{ "Usar cinto 2", "Use belt 2" },
	{ "Feitiço rápido 3", "Quick spell 3" },
	{ "Usar cinto 3", "Use belt 3" },
	{ "Feitiço rápido 4", "Quick spell 4" },
	{ "Usar cinto 4", "Use belt 4" },
	{ "Feitiço rápido 5", "Quick spell 5" },
	{ "Usar cinto 5", "Use belt 5" },
	{ "Feitiço rápido 6", "Quick spell 6" },
	{ "Usar cinto 6", "Use belt 6" },
	{ "Feitiço rápido 7", "Quick spell 7" },
	{ "Usar cinto 7", "Use belt 7" },
	{ "Feitiço rápido 8", "Quick spell 8" },
	{ "Usar cinto 8", "Use belt 8" },
};

bool Valid(int layer, int input)
{
	return layer >= 0 && layer < LayerCount && input >= 0 && input < InputCount && CanRebind(layer, input);
}

} // namespace

bool TextsInEnglish()
{
	return gEnglish;
}

void SetTextsInEnglish(bool english)
{
	gEnglish = english;
}

const char *Text(const char *portuguese)
{
	if (portuguese == nullptr || !gEnglish)
		return portuguese;
	for (const auto &t : English)
		if (std::strcmp(t[0], portuguese) == 0)
			return t[1];
	return portuguese;
}

int DefaultFunction(int layer, int input)
{
	const Binding &b = DefaultBindings[layer][input];
	for (int i = 0; i < ButtonFunctionCount; i++) {
		const Binding &f = ButtonFunctions[i].binding;
		if (f.kind != b.kind || f.value != b.value)
			continue;
		if (b.action == nullptr || std::strcmp(b.action, f.action) == 0)
			return i;
	}
	return 0;
}

int FunctionAt(int layer, int input)
{
	const int f = gTable.at[layer][input].load(std::memory_order_relaxed);
	return f >= 0 ? f : DefaultFunction(layer, input);
}

const Binding &BindingAt(int layer, int input)
{
	const int f = gTable.at[layer][input].load(std::memory_order_relaxed);
	return f >= 0 ? ButtonFunctions[f].binding : DefaultBindings[layer][input];
}

void SetFunction(int layer, int input, int function)
{
	if (Valid(layer, input) && function >= 0 && function < ButtonFunctionCount)
		gTable.at[layer][input] = function == DefaultFunction(layer, input) ? -1 : function;
}

void SetFunction(int layer, int input, const char *id)
{
	for (int i = 0; i < ButtonFunctionCount; i++) {
		if (std::strcmp(ButtonFunctions[i].id, id) == 0)
			SetFunction(layer, input, i);
	}
}

void ResetFunctions()
{
	for (auto &layer : gTable.at)
		for (auto &f : layer)
			f = -1;
}

} // namespace questvr
} // namespace devilution
