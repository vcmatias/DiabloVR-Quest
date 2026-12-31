#include "platform/android/quest_vr_guide.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "platform/android/stb_truetype.h"

namespace devilution {
namespace questvr {
namespace {

struct Color {
	float r, g, b, a; // sRGB 0..1, straight alpha
};

constexpr Color PanelBg { 0.07f, 0.05f, 0.04f, 0.90f };
constexpr Color PanelBorder { 0.62f, 0.47f, 0.24f, 1.0f };
constexpr Color TitleBg { 0.30f, 0.07f, 0.04f, 1.0f };
constexpr Color TitleText { 0.98f, 0.86f, 0.58f, 1.0f };
constexpr Color BadgeBg { 0.20f, 0.15f, 0.10f, 1.0f };
constexpr Color BadgeFace { 0.36f, 0.27f, 0.14f, 1.0f };
constexpr Color BadgeText { 1.0f, 0.93f, 0.75f, 1.0f };
constexpr Color LabelText { 0.93f, 0.90f, 0.84f, 1.0f };
constexpr Color DimText { 0.50f, 0.46f, 0.40f, 1.0f };
constexpr Color HintText { 0.85f, 0.62f, 0.30f, 1.0f };

class Canvas {
public:
	Canvas(GuideAtlas &atlas)
	    : atlas_(atlas)
	{
	}

	void Blend(int x, int y, const Color &c, float coverage)
	{
		if (x < 0 || y < 0 || x >= atlas_.width || y >= atlas_.height || coverage <= 0)
			return;
		const float a = std::min(1.0f, c.a * coverage);
		uint32_t &dst = atlas_.pixels[static_cast<size_t>(y) * atlas_.width + x];
		float dr = (dst & 0xFF) / 255.0f, dg = ((dst >> 8) & 0xFF) / 255.0f, db = ((dst >> 16) & 0xFF) / 255.0f, da = (dst >> 24) / 255.0f;
		// premultiplied "over"
		dr = c.r * a + dr * (1 - a);
		dg = c.g * a + dg * (1 - a);
		db = c.b * a + db * (1 - a);
		da = a + da * (1 - a);
		auto q = [](float v) { return static_cast<uint32_t>(std::lround(std::max(0.0f, std::min(1.0f, v)) * 255.0f)); };
		dst = q(dr) | (q(dg) << 8) | (q(db) << 16) | (q(da) << 24);
	}

	/** Anti-aliased rounded rectangle (filled). */
	void RoundRect(float x0, float y0, float w, float h, float radius, const Color &c)
	{
		const float cx = x0 + w / 2, cy = y0 + h / 2;
		const float hx = w / 2 - radius, hy = h / 2 - radius;
		for (int y = static_cast<int>(y0) - 1; y <= static_cast<int>(y0 + h) + 1; y++) {
			for (int x = static_cast<int>(x0) - 1; x <= static_cast<int>(x0 + w) + 1; x++) {
				const float px = std::fabs(x + 0.5f - cx) - hx;
				const float py = std::fabs(y + 0.5f - cy) - hy;
				const float ox = std::max(px, 0.0f), oy = std::max(py, 0.0f);
				const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(px, py), 0.0f) - radius;
				Blend(x, y, c, std::max(0.0f, std::min(1.0f, 0.5f - dist)));
			}
		}
	}

	void RoundRectOutline(float x0, float y0, float w, float h, float radius, float thickness, const Color &c)
	{
		const float cx = x0 + w / 2, cy = y0 + h / 2;
		const float hx = w / 2 - radius, hy = h / 2 - radius;
		for (int y = static_cast<int>(y0) - 1; y <= static_cast<int>(y0 + h) + 1; y++) {
			for (int x = static_cast<int>(x0) - 1; x <= static_cast<int>(x0 + w) + 1; x++) {
				const float px = std::fabs(x + 0.5f - cx) - hx;
				const float py = std::fabs(y + 0.5f - cy) - hy;
				const float ox = std::max(px, 0.0f), oy = std::max(py, 0.0f);
				const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(px, py), 0.0f) - radius;
				const float edge = std::fabs(dist + thickness / 2) - thickness / 2;
				Blend(x, y, c, std::max(0.0f, std::min(1.0f, 0.5f - edge)));
			}
		}
	}

private:
	GuideAtlas &atlas_;
};

uint32_t NextCodepoint(const char *&s)
{
	const unsigned char c = static_cast<unsigned char>(*s++);
	if (c < 0x80)
		return c;
	int extra = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : 1;
	uint32_t cp = c & (0x3F >> extra);
	while (extra-- > 0 && *s != '\0')
		cp = (cp << 6) | (static_cast<unsigned char>(*s++) & 0x3F);
	return cp;
}

class Font {
public:
	bool Init(const std::vector<unsigned char> &data)
	{
		if (data.empty())
			return false;
		data_ = &data;
		return stbtt_InitFont(&info_, data.data(), stbtt_GetFontOffsetForIndex(data.data(), 0)) != 0;
	}

	float Width(const char *text, float px) const
	{
		const float scale = stbtt_ScaleForPixelHeight(&info_, px);
		float w = 0;
		uint32_t prev = 0;
		for (const char *s = text; *s != '\0';) {
			const uint32_t cp = NextCodepoint(s);
			int adv, lsb;
			stbtt_GetCodepointHMetrics(&info_, static_cast<int>(cp), &adv, &lsb);
			if (prev != 0)
				w += scale * stbtt_GetCodepointKernAdvance(&info_, static_cast<int>(prev), static_cast<int>(cp));
			w += adv * scale;
			prev = cp;
		}
		return w;
	}

	/** Draws text with its baseline at y. */
	void Draw(Canvas &canvas, float x, float y, const char *text, float px, const Color &c) const
	{
		const float scale = stbtt_ScaleForPixelHeight(&info_, px);
		uint32_t prev = 0;
		for (const char *s = text; *s != '\0';) {
			const uint32_t cp = NextCodepoint(s);
			if (prev != 0)
				x += scale * stbtt_GetCodepointKernAdvance(&info_, static_cast<int>(prev), static_cast<int>(cp));
			int adv, lsb;
			stbtt_GetCodepointHMetrics(&info_, static_cast<int>(cp), &adv, &lsb);
			const float subX = x - std::floor(x);
			int x0, y0, x1, y1;
			stbtt_GetCodepointBitmapBoxSubpixel(&info_, static_cast<int>(cp), scale, scale, subX, 0, &x0, &y0, &x1, &y1);
			const int gw = x1 - x0, gh = y1 - y0;
			if (gw > 0 && gh > 0) {
				std::vector<unsigned char> bmp(static_cast<size_t>(gw) * gh);
				stbtt_MakeCodepointBitmapSubpixel(&info_, bmp.data(), gw, gh, gw, scale, scale, subX, 0, static_cast<int>(cp));
				const int bx = static_cast<int>(std::floor(x)) + x0;
				const int by = static_cast<int>(std::lround(y)) + y0;
				for (int j = 0; j < gh; j++)
					for (int i = 0; i < gw; i++)
						canvas.Blend(bx + i, by + j, c, bmp[static_cast<size_t>(j) * gw + i] / 255.0f);
			}
			x += adv * scale;
			prev = cp;
		}
	}

	/** Shrinks the size until the text fits in maxWidth. */
	float Fit(const char *text, float px, float maxWidth) const
	{
		while (px > 10 && Width(text, px) > maxWidth)
			px -= 1;
		return px;
	}

private:
	const std::vector<unsigned char> *data_ = nullptr;
	stbtt_fontinfo info_ {};
};

struct Row {
	PhysicalInput input;
	const char *badge;
	bool round; // face button style
};

constexpr Row LeftRows[] = {
	{ InLeftTrigger, "Gatilho", false },
	{ InLeftGrip, "Grip", false },
	{ InX, "X", true },
	{ InY, "Y", true },
	{ InLeftStick, "Analógico", false },
	{ InLeftStickClick, "Clique", false },
	{ InMenu, "Menu", false },
};

constexpr Row RightRows[] = {
	{ InRightTrigger, "Gatilho", false },
	{ InRightGrip, "Grip", false },
	{ InA, "A", true },
	{ InB, "B", true },
	{ InRightStick, "Analógico", false },
	{ InRightStickClick, "Clique", false },
};

void DrawPanel(Canvas &canvas, const Font &regular, const Font &bold, int ox, int oy, int hand, int layer)
{
	const float W = GuidePanelW, H = GuidePanelH;
	canvas.RoundRect(ox + 2, oy + 2, W - 4, H - 4, 22, PanelBg);
	canvas.RoundRect(ox + 8, oy + 8, W - 16, 58, 16, TitleBg);
	canvas.RoundRectOutline(ox + 2, oy + 2, W - 4, H - 4, 22, 3, PanelBorder);

	const char *handName = Text(hand == 0 ? "MÃO ESQUERDA" : "MÃO DIREITA");
	bold.Draw(canvas, ox + 26, oy + 47, handName, 24, TitleText);
	const char *title = Text(LayerTitle[layer]);
	const float tsize = 26;
	const float tw = bold.Width(title, tsize);
	bold.Draw(canvas, ox + W - 26 - tw, oy + 47, title, tsize, HintText);

	const Row *rows = hand == 0 ? LeftRows : RightRows;
	const int rowCount = hand == 0 ? 7 : 6;
	const float rowTop = oy + 80;
	const float rowH = 47;
	for (int i = 0; i < rowCount; i++) {
		const Row &row = rows[i];
		const float y = rowTop + i * rowH;
		const Binding &b = BindingAt(layer, row.input);
		if (row.round) {
			canvas.RoundRect(ox + 60, y + 2, 40, 40, 20, BadgeFace);
			const float bw = bold.Width(row.badge, 26);
			bold.Draw(canvas, ox + 80 - bw / 2, y + 32, row.badge, 26, BadgeText);
		} else {
			canvas.RoundRect(ox + 22, y + 5, 116, 34, 10, BadgeBg);
			const char *badge = Text(row.badge);
			const float bs = bold.Fit(badge, 21, 104);
			const float bw = bold.Width(badge, bs);
			bold.Draw(canvas, ox + 80 - bw / 2, y + 29, badge, bs, BadgeText);
		}
		const bool empty = b.kind == BindKind::None || b.label == nullptr;
		const char *label = empty ? "—" : Text(b.label);
		const Color &color = empty ? DimText : (b.kind == BindKind::Info ? HintText : LabelText);
		const float maxW = W - 160 - 24;
		const float ls = regular.Fit(label, 27, maxW);
		regular.Draw(canvas, ox + 160, y + 32, label, ls, color);
	}

	const float y = rowTop + 7 * rowH + 4;
	const char *hint = Text(hand == 0 ? "Toque 2x no grip: mostrar/ocultar guia" : "Caneta toca os menus; grip dir. arrasta painel");
	const float hs = regular.Fit(hint, 22, W - 48);
	regular.Draw(canvas, ox + 24, y + 22, hint, hs, DimText);
}

} // namespace

bool BuildGuideAtlas(const std::vector<unsigned char> &regularFont, const std::vector<unsigned char> &boldFont, GuideAtlas &out)
{
	Font regular, bold;
	if (!regular.Init(regularFont))
		return false;
	if (!bold.Init(boldFont.empty() ? regularFont : boldFont))
		return false;

	out.width = GuidePanelW * 2;
	out.height = GuidePanelH * LayerCount;
	out.pixels.assign(static_cast<size_t>(out.width) * out.height, 0);
	Canvas canvas(out);
	for (int layer = 0; layer < LayerCount; layer++) {
		for (int hand = 0; hand < 2; hand++) {
			const int ox = hand * GuidePanelW;
			const int oy = layer * GuidePanelH;
			out.rects[hand][layer] = { ox, oy, GuidePanelW, GuidePanelH };
			DrawPanel(canvas, regular, bold, ox, oy, hand, layer);
		}
	}
	return true;
}

} // namespace questvr
} // namespace devilution
