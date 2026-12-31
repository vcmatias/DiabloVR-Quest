#include "engine/render/town_bake.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace devilution {

namespace {

// Map units: one tile per X and Y; heights of the painting in view px become
// tiles through the game camera's scale (39.19 px per tile of height).
constexpr float HeightPxPerTile = 39.19F;
// Points the camera sees lie this close (in X + Y) to the front surface.
constexpr float DepthTolerance = 0.08F;

struct V3 {
	float x, y, z;
};
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 Normalize(V3 a)
{
	const float l = std::sqrt(Dot(a, a));
	return l > 1e-9F ? a * (1.0F / l) : V3 { 0, 0, 1 };
}

// Direction from the scene towards the game's camera (map X, Y, up).
const V3 ToCamera = Normalize({ 1.0F, 1.0F, 32.0F / HeightPxPerTile });

struct Chart {
	std::vector<int> tris;
	V3 n, u, v;
	float offset;
	int a0, bTop, w, h;
	int ax, ay;
	uint8_t cls;
	std::vector<uint8_t> idx;    // w * h
	std::vector<uint8_t> state;  // 0 outside, 1 direct, 2 mirrored, 3 filled
	std::vector<uint8_t> facing; // per texel: 1 if turned to the ground
	int direct = 0;
};

class Painting {
public:
	Painting(const TownBakeInput &in, const uint8_t *index, const uint8_t *mask)
	    : in_(in)
	    , index_(index)
	    , mask_(mask)
	    , depth_(static_cast<size_t>(in.paintW) * in.paintH, -1e9F)
	{
	}

	void AddDepth(const V3 p[3])
	{
		float sx[3], sy[3], d[3];
		for (int k = 0; k < 3; k++) {
			Project(p[k], sx[k], sy[k]);
			d[k] = p[k].x + p[k].y;
		}
		const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
		if (std::fabs(area) < 1e-6F)
			return;
		const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ sx[0], sx[1], sx[2] }))));
		const int x1 = std::min(in_.paintW - 1, static_cast<int>(std::ceil(std::max({ sx[0], sx[1], sx[2] }))));
		const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ sy[0], sy[1], sy[2] }))));
		const int y1 = std::min(in_.paintH - 1, static_cast<int>(std::ceil(std::max({ sy[0], sy[1], sy[2] }))));
		for (int y = y0; y <= y1; y++) {
			for (int x = x0; x <= x1; x++) {
				const float px = x + 0.5F, py = y + 0.5F;
				const float w0 = ((sx[1] - px) * (sy[2] - py) - (sy[1] - py) * (sx[2] - px)) / area;
				const float w1 = ((sx[2] - px) * (sy[0] - py) - (sy[2] - py) * (sx[0] - px)) / area;
				const float w2 = 1.0F - w0 - w1;
				if (w0 < -0.01F || w1 < -0.01F || w2 < -0.01F)
					continue;
				float &dst = depth_[static_cast<size_t>(y) * in_.paintW + x];
				dst = std::max(dst, w0 * d[0] + w1 * d[1] + w2 * d[2]);
			}
		}
	}

	/** Palette index the camera sees at `p` on a face with normal `n`, or -1. */
	int Seen(V3 p, V3 n) const
	{
		if (Dot(n, ToCamera) <= 0.02F)
			return -1;
		float sx, sy;
		Project(p, sx, sy);
		const int x = static_cast<int>(std::floor(sx)), y = static_cast<int>(std::floor(sy));
		if (x < 0 || y < 0 || x >= in_.paintW || y >= in_.paintH)
			return -1;
		const size_t i = static_cast<size_t>(y) * in_.paintW + x;
		if (mask_[i] != 255)
			return -1;
		if (p.x + p.y < depth_[i] - DepthTolerance)
			return -1;
		return index_[i];
	}

	/** The art pixel nearest to where `p` lies in the picture (within a few pixels), or -1. */
	int Near(V3 p) const
	{
		float sx, sy;
		Project(p, sx, sy);
		const int x = static_cast<int>(std::floor(sx)), y = static_cast<int>(std::floor(sy));
		constexpr int R = 9;
		int best = -1, bestDist = R * R + 1;
		for (int dy = -R; dy <= R; dy++) {
			for (int dx = -R; dx <= R; dx++) {
				const int px = x + dx, py = y + dy, dist = dx * dx + dy * dy;
				if (dist >= bestDist || px < 0 || py < 0 || px >= in_.paintW || py >= in_.paintH)
					continue;
				const size_t i = static_cast<size_t>(py) * in_.paintW + px;
				if (mask_[i] != 255)
					continue;
				best = index_[i];
				bestDist = dist;
			}
		}
		return best;
	}

private:
	void Project(V3 p, float &sx, float &sy) const
	{
		sx = 32.0F * (p.x - p.y) - in_.paintX0;
		sy = 16.0F * (p.x + p.y) - p.z * HeightPxPerTile - in_.paintY0;
	}

	const TownBakeInput &in_;
	const uint8_t *index_;
	const uint8_t *mask_;
	std::vector<float> depth_;
};

V3 TriPoint(const TownBakeInput &in, int t, int k)
{
	const float *p = in.pos + t * 9 + k * 3;
	return { p[0], p[1], p[2] / HeightPxPerTile };
}

struct Rect {
	int x, y, w, h;
};

/** Largest rectangle of texels with state 1 (seen directly). */
Rect LargestSeenRect(const Chart &c)
{
	std::vector<int> run(c.w, 0);
	Rect best { 0, 0, 0, 0 };
	std::vector<int> stack;
	for (int y = 0; y < c.h; y++) {
		for (int x = 0; x < c.w; x++)
			run[x] = c.state[static_cast<size_t>(y) * c.w + x] == 1 ? run[x] + 1 : 0;
		stack.clear();
		for (int x = 0; x <= c.w; x++) {
			const int hx = x < c.w ? run[x] : 0;
			while (!stack.empty() && run[stack.back()] >= hx) {
				const int height = run[stack.back()];
				stack.pop_back();
				const int left = stack.empty() ? 0 : stack.back() + 1;
				const int width = x - left;
				if (width * height > best.w * best.h)
					best = { left, y - height + 1, width, height };
			}
			stack.push_back(x);
		}
	}
	return best;
}

} // namespace

int TownBake(const TownBakeInput &in, int atlasW, int startY, std::vector<uint8_t> &atlas, float *uvOut)
{
	const float s = in.texelsPerTile;
	Painting painting(in, in.paintIndex, in.paintMask);
	const bool hasDonor = in.donorIndex != nullptr && in.flags != nullptr;
	const bool hasWall = in.wallIndex != nullptr && in.flags != nullptr;
	Painting wall(in, hasWall ? in.wallIndex : in.paintIndex, hasWall ? in.wallMask : in.paintMask);
	Painting donor(in, hasDonor ? in.donorIndex : in.paintIndex, hasDonor ? in.donorMask : in.paintMask);
	for (int t = 0; t < in.triCount; t++) {
		const V3 p[3] = { TriPoint(in, t, 0), TriPoint(in, t, 1), TriPoint(in, t, 2) };
		painting.AddDepth(p);
		if (hasDonor && (in.flags[t] & TownBakeDonor) != 0)
			donor.AddDepth(p);
	}

	// Parts' extents, for mirroring.
	std::map<int, std::pair<V3, V3>> partBox;
	for (int t = 0; t < in.triCount; t++) {
		for (int k = 0; k < 3; k++) {
			const V3 p = TriPoint(in, t, k);
			auto it = partBox.find(in.part[t]);
			if (it == partBox.end()) {
				partBox[in.part[t]] = { p, p };
			} else {
				it->second.first = { std::min(it->second.first.x, p.x), std::min(it->second.first.y, p.y), 0 };
				it->second.second = { std::max(it->second.second.x, p.x), std::max(it->second.second.y, p.y), 0 };
			}
		}
	}

	// Charts: triangles of one part lying in one plane.
	std::map<std::tuple<int, int, int, int, int>, int> chartOf;
	std::vector<Chart> charts;
	std::vector<int> triChart(in.triCount);
	for (int t = 0; t < in.triCount; t++) {
		const V3 n = Normalize({ in.normal[t * 3], in.normal[t * 3 + 1], in.normal[t * 3 + 2] });
		const float off = Dot(n, TriPoint(in, t, 0));
		const auto key = std::make_tuple(static_cast<int>(in.part[t]), static_cast<int>(std::lround(n.x * 40)),
		    static_cast<int>(std::lround(n.y * 40)), static_cast<int>(std::lround(n.z * 40)), static_cast<int>(std::lround(off * 20)));
		auto it = chartOf.find(key);
		int ci;
		if (it == chartOf.end()) {
			ci = static_cast<int>(charts.size());
			chartOf[key] = ci;
			Chart c {};
			c.n = n;
			c.offset = off;
			// u runs level along the surface; v up the surface. Flat faces: u along the view's x.
			c.u = std::fabs(n.z) > 0.98F ? Normalize({ 1, -1, 0 }) : Normalize(Cross({ 0, 0, 1 }, n));
			c.v = Cross(n, c.u);
			c.cls = in.cls[t];
			charts.push_back(c);
		} else {
			ci = it->second;
		}
		charts[ci].tris.push_back(t);
		triChart[t] = ci;
	}

	// Chart extents and texels.
	for (Chart &c : charts) {
		float amin = 1e9F, amax = -1e9F, bmin = 1e9F, bmax = -1e9F;
		for (int t : c.tris) {
			for (int k = 0; k < 3; k++) {
				const V3 p = TriPoint(in, t, k);
				const float a = Dot(p, c.u) * s, b = Dot(p, c.v) * s;
				amin = std::min(amin, a);
				amax = std::max(amax, a);
				bmin = std::min(bmin, b);
				bmax = std::max(bmax, b);
			}
		}
		c.a0 = static_cast<int>(std::floor(amin)) - 2;
		c.bTop = static_cast<int>(std::ceil(bmax)) + 2;
		c.w = static_cast<int>(std::ceil(amax)) + 2 - c.a0;
		c.h = c.bTop - (static_cast<int>(std::floor(bmin)) - 2);
		c.w = std::max(c.w, 1);
		c.h = std::max(c.h, 1);
		const size_t size = static_cast<size_t>(c.w) * c.h;
		c.idx.assign(size, 0);
		c.state.assign(size, 0);
		c.facing.assign(size, 0);

		for (int t : c.tris) {
			float cx[3], cy[3];
			for (int k = 0; k < 3; k++) {
				const V3 p = TriPoint(in, t, k);
				cx[k] = Dot(p, c.u) * s - c.a0;
				cy[k] = c.bTop - Dot(p, c.v) * s;
			}
			const float area = (cx[1] - cx[0]) * (cy[2] - cy[0]) - (cy[1] - cy[0]) * (cx[2] - cx[0]);
			if (std::fabs(area) < 1e-6F)
				continue;
			// Conservative: texels whose centre lies within 0.75 texel of the
			// triangle, so thin slivers and tiny ornaments get colour too.
			float edgeLen[3];
			for (int e = 0; e < 3; e++) {
				const int f = (e + 1) % 3;
				edgeLen[e] = std::max(1e-6F, std::sqrt((cx[f] - cx[e]) * (cx[f] - cx[e]) + (cy[f] - cy[e]) * (cy[f] - cy[e])));
			}
			const float sign = area > 0 ? 1.0F : -1.0F;
			const V3 n = c.n;
			const auto &box = partBox[in.part[t]];
			const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ cx[0], cx[1], cx[2] }))) - 1);
			const int x1 = std::min(c.w - 1, static_cast<int>(std::ceil(std::max({ cx[0], cx[1], cx[2] }))) + 1);
			const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ cy[0], cy[1], cy[2] }))) - 1);
			const int y1 = std::min(c.h - 1, static_cast<int>(std::ceil(std::max({ cy[0], cy[1], cy[2] }))) + 1);
			for (int y = y0; y <= y1; y++) {
				for (int x = x0; x <= x1; x++) {
					const float px = x + 0.5F, py = y + 0.5F;
					bool inside = true;
					for (int e = 0; e < 3 && inside; e++) {
						const int f = (e + 1) % 3;
						const float d = sign * ((cx[f] - cx[e]) * (py - cy[e]) - (cy[f] - cy[e]) * (px - cx[e])) / edgeLen[e];
						inside = d >= -0.75F;
					}
					if (!inside)
						continue;
					const size_t i = static_cast<size_t>(y) * c.w + x;
					if (c.state[i] != 0)
						continue;
					const float a = (c.a0 + px) / s, b = (c.bTop - py) / s;
					const V3 p = c.u * a + c.v * b + n * c.offset;
					const uint8_t given = in.flags != nullptr ? in.flags[t] : 0;
					const bool slide = (given & TownBakeSlide) != 0;
					const uint8_t flags = slide ? given & ~TownBakePeriodX : given;
					auto see = [&](V3 at, V3 facing) {
						int c = -1;
						auto onWall = [&]() {
							const V3 step = (flags & TownBakePeriodX) != 0 ? V3 { 2, 0, 0 } : V3 { 0, 2, 0 };
							int w = wall.Seen(at, facing);
							if (w < 0 && (flags & (TownBakePeriodX | TownBakePeriodY)) != 0) {
								w = wall.Seen(at + step, facing);
								if (w < 0)
									w = wall.Seen(at + step * -1.0F, facing);
							}
							return w;
						};
						if (hasWall && (flags & TownBakeWallFirst) != 0)
							c = onWall();
						if (c < 0)
							c = painting.Seen(at, facing);
						if (c < 0 && (flags & (TownBakePeriodX | TownBakePeriodY)) != 0) {
							const V3 step = (flags & TownBakePeriodX) != 0 ? V3 { 2, 0, 0 } : V3 { 0, 2, 0 };
							c = painting.Seen(at + step, facing);
							if (c < 0)
								c = painting.Seen(at + step * -1.0F, facing);
						}
						if (c < 0 && hasDonor && (flags & TownBakeDonor) != 0)
							c = donor.Seen(at, facing);
						if (c < 0 && hasWall && (flags & (TownBakePeriodX | TownBakePeriodY | TownBakeCentre)) != 0)
							c = onWall();
						return c;
					};
					int colour = (flags & TownBakeNear) != 0 ? (hasDonor && (flags & TownBakeDonor) != 0 ? donor : painting).Near(p) : see(p, n);
					uint8_t state = 1;
					if (colour < 0) {
						// A face lying on another one, back to back (both sides of a
						// thin slab): the same colour as the face the camera sees there.
						colour = see(p, n * -1.0F);
					}
					for (int k = 2; colour < 0 && slide && k < 74; k++) {
						const float sign = (k & 1) == 0 ? 1.0F : -1.0F;
						if ((given & TownBakePeriodX) != 0) {
							// A good way to the open side first: right at the edge lie shadows and outlines.
							constexpr float Far[] = { -1.1F, -0.95F, -0.8F, -0.65F };
							colour = see(p + V3 { k < 6 ? Far[k - 2] : k < 38 ? -0.35F - 0.035F * (k - 6) : 0.35F + 0.035F * (k - 38), 0, 0 }, n);
							continue;
						}
						const float angle = sign * 0.0873F * (k / 2), ca = std::cos(angle), sa = std::sin(angle);
						const float x = p.x - in.turnX, y = p.y - in.turnY;
						colour = see(V3 { in.turnX + x * ca - y * sa, in.turnY + x * sa + y * ca, p.z }, V3 { n.x * ca - n.y * sa, n.x * sa + n.y * ca, n.z });
					}
					if (colour < 0) {
						// The other side of the part, as if the part were symmetric.
						V3 q = p, m = n;
						if (n.x < -0.05F) {
							q.x = (flags & TownBakeCentre) != 0 ? 2.0F - p.x : box.first.x + box.second.x - p.x;
							m.x = -n.x;
						}
						if (n.y < -0.05F) {
							q.y = (flags & TownBakeCentre) != 0 ? 2.0F - p.y : box.first.y + box.second.y - p.y;
							m.y = -n.y;
						}
						colour = see(q, m);
						state = 2;
					}
					if (colour < 0) {
						colour = 0;
						state = 3;
					}
					c.idx[i] = static_cast<uint8_t>(colour);
					c.state[i] = state;
					c.facing[i] = n.z < -0.3F ? 1 : 0;
					if (state == 1)
						c.direct++;
				}
			}
		}
	}

	// A patch of each material, from the chart the camera sees best.
	struct Swatch {
		int chart = -1;
		Rect r { 0, 0, 0, 0 };
	};
	Swatch swatch[TownBakeClassCount];
	for (int cls = 0; cls < TownBakeClassCount; cls++) {
		std::vector<int> order;
		for (int ci = 0; ci < static_cast<int>(charts.size()); ci++)
			if (charts[ci].cls == cls && charts[ci].direct > 0 && std::fabs(charts[ci].n.z) < 0.98F)
				order.push_back(ci);
		std::sort(order.begin(), order.end(), [&](int l, int r) { return charts[l].direct > charts[r].direct; });
		for (size_t k = 0; k < order.size() && k < 8; k++) {
			const Rect r = LargestSeenRect(charts[order[k]]);
			if (r.w * r.h > swatch[cls].r.w * swatch[cls].r.h) {
				swatch[cls].chart = order[k];
				swatch[cls].r = r;
			}
		}
		if (swatch[cls].r.w < 3 || swatch[cls].r.h < 3)
			swatch[cls].chart = -1;
	}
	const int fallback[TownBakeClassCount][4] = {
		{ TownBakeWall, TownBakeOther, TownBakeFrame, TownBakeRoof },
		{ TownBakeRoof, TownBakeWall, TownBakeOther, TownBakeFrame },
		{ TownBakeFrame, TownBakeWall, TownBakeOther, TownBakeRoof },
		{ TownBakeOpening, TownBakeFrame, TownBakeWall, TownBakeOther },
		{ TownBakeOther, TownBakeWall, TownBakeFrame, TownBakeRoof },
	};
	for (Chart &c : charts) {
		const Swatch *sw = nullptr;
		for (int k = 0; k < 4 && sw == nullptr; k++)
			if (swatch[fallback[c.cls][k]].chart >= 0)
				sw = &swatch[fallback[c.cls][k]];
		for (int y = 0; y < c.h; y++) {
			for (int x = 0; x < c.w; x++) {
				const size_t i = static_cast<size_t>(y) * c.w + x;
				if (c.state[i] != 3 || sw == nullptr)
					continue;
				const Chart &src = charts[sw->chart];
				int sx = (c.a0 + x) % sw->r.w, sy = (c.bTop - y) % sw->r.h;
				if (sx < 0)
					sx += sw->r.w;
				if (sy < 0)
					sy += sw->r.h;
				c.idx[i] = src.idx[static_cast<size_t>(sw->r.y + sw->r.h - 1 - sy) * src.w + sw->r.x + sx];
			}
		}
		if (in.darken != nullptr) {
			for (size_t i = 0; i < c.idx.size(); i++)
				if (c.state[i] != 0 && c.facing[i] != 0)
					c.idx[i] = in.darken[c.idx[i]];
		}
		// Gutter: copy texels into the empty border, so edges never show the atlas behind.
		for (int pass = 0; pass < 2; pass++) {
			std::vector<uint8_t> state = c.state;
			for (int y = 0; y < c.h; y++) {
				for (int x = 0; x < c.w; x++) {
					const size_t i = static_cast<size_t>(y) * c.w + x;
					if (state[i] != 0)
						continue;
					for (int k = 0; k < 4; k++) {
						const int nx = x + (k == 0) - (k == 1), ny = y + (k == 2) - (k == 3);
						if (nx < 0 || ny < 0 || nx >= c.w || ny >= c.h)
							continue;
						const size_t j = static_cast<size_t>(ny) * c.w + nx;
						if (state[j] != 0) {
							c.idx[i] = c.idx[j];
							c.state[i] = 4;
							break;
						}
					}
				}
			}
		}
	}

	// Pack the charts in shelves, tallest first.
	std::vector<int> order(charts.size());
	for (size_t i = 0; i < order.size(); i++)
		order[i] = static_cast<int>(i);
	std::sort(order.begin(), order.end(), [&](int l, int r) { return charts[l].h > charts[r].h; });
	int shelfX = 0, shelfY = startY, shelfH = 0;
	for (int ci : order) {
		Chart &c = charts[ci];
		if (shelfX + c.w > atlasW) {
			shelfX = 0;
			shelfY += shelfH;
			shelfH = 0;
		}
		c.ax = shelfX;
		c.ay = shelfY;
		shelfX += c.w;
		shelfH = std::max(shelfH, c.h);
	}
	const int endY = shelfY + shelfH;
	if (atlas.size() < static_cast<size_t>(atlasW) * endY * 2)
		atlas.resize(static_cast<size_t>(atlasW) * endY * 2, 0);
	for (const Chart &c : charts) {
		for (int y = 0; y < c.h; y++) {
			for (int x = 0; x < c.w; x++) {
				const size_t i = static_cast<size_t>(y) * c.w + x;
				uint8_t *dst = &atlas[(static_cast<size_t>(c.ay + y) * atlasW + c.ax + x) * 2];
				dst[0] = c.idx[i];
				dst[1] = c.state[i] != 0 ? 255 : 0;
			}
		}
	}
	for (int t = 0; t < in.triCount; t++) {
		const Chart &c = charts[triChart[t]];
		for (int k = 0; k < 3; k++) {
			const V3 p = TriPoint(in, t, k);
			uvOut[t * 6 + k * 2] = c.ax + Dot(p, c.u) * s - c.a0;
			uvOut[t * 6 + k * 2 + 1] = c.ay + c.bTop - Dot(p, c.v) * s;
		}
	}
	return endY;
}

} // namespace devilution
