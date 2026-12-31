// Scene, math and screen geometry for the Quest front-end.
// Included inside quest_vr.cpp's anonymous namespace (and by the desktop preview tool).

// Screen placement (XR thread only; adjusted with the right stick).
// The screen frame sits at the eye pivot (0, height, 0), turned by yaw/pitch;
// the screen's front point is `distance` metres ahead and the cylinder radius
// is distance * curve (curve = 1: the viewer sits at the centre of the arc).
struct ScreenParams {
	float distance = 2.6f;
	float width = 3.25f;
	float curve = 1.0f;
	float height = -0.12f;
	float yaw = 0.0f;
	float pitch = 0.0f;
	float spin = 0.0f; // diorama: the board turned about its own centre (radians)
};

constexpr float FloorY = -1.45f;

// ---------------------------------------------------------------------------
// Small math helpers
// ---------------------------------------------------------------------------
struct Vec3 {
	float x, y, z;
};

Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 operator*(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }

Vec3 Rotate(const XrQuaternionf &q, Vec3 v)
{
	// v' = v + 2w(u x v) + 2u x (u x v)
	Vec3 u { q.x, q.y, q.z };
	auto cross = [](Vec3 a, Vec3 b) { return Vec3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; };
	Vec3 t = cross(u, v) * 2.0f;
	return v + t * q.w + cross(u, t);
}

struct Mat4 {
	float m[16]; // column major
};

Mat4 Identity()
{
	Mat4 r {};
	r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
	return r;
}

Mat4 Mul(const Mat4 &a, const Mat4 &b)
{
	Mat4 r {};
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += a.m[k * 4 + row] * b.m[c * 4 + k];
			r.m[c * 4 + row] = s;
		}
	return r;
}

Mat4 FromPose(const XrPosef &p)
{
	const XrQuaternionf &q = p.orientation;
	Mat4 r = Identity();
	const float x2 = q.x + q.x, y2 = q.y + q.y, z2 = q.z + q.z;
	const float xx = q.x * x2, yy = q.y * y2, zz = q.z * z2;
	const float xy = q.x * y2, xz = q.x * z2, yz = q.y * z2;
	const float wx = q.w * x2, wy = q.w * y2, wz = q.w * z2;
	r.m[0] = 1 - (yy + zz);
	r.m[1] = xy + wz;
	r.m[2] = xz - wy;
	r.m[4] = xy - wz;
	r.m[5] = 1 - (xx + zz);
	r.m[6] = yz + wx;
	r.m[8] = xz + wy;
	r.m[9] = yz - wx;
	r.m[10] = 1 - (xx + yy);
	r.m[12] = p.position.x;
	r.m[13] = p.position.y;
	r.m[14] = p.position.z;
	return r;
}

Mat4 InvertRigid(const Mat4 &a)
{
	Mat4 r = Identity();
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			r.m[j * 4 + i] = a.m[i * 4 + j];
	for (int i = 0; i < 3; i++)
		r.m[12 + i] = -(r.m[0 + i] * a.m[12] + r.m[4 + i] * a.m[13] + r.m[8 + i] * a.m[14]);
	return r;
}

Mat4 TranslateScale(Vec3 t, Vec3 s)
{
	Mat4 r = Identity();
	r.m[0] = s.x;
	r.m[5] = s.y;
	r.m[10] = s.z;
	r.m[12] = t.x;
	r.m[13] = t.y;
	r.m[14] = t.z;
	return r;
}

Mat4 Projection(const XrFovf &fov, float nearZ, float farZ)
{
	const float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight);
	const float d = std::tan(fov.angleDown), u = std::tan(fov.angleUp);
	const float w = r - l, h = u - d;
	Mat4 m {};
	m.m[0] = 2.0f / w;
	m.m[5] = 2.0f / h;
	m.m[8] = (r + l) / w;
	m.m[9] = (u + d) / h;
	m.m[10] = -(farZ + nearZ) / (farZ - nearZ);
	m.m[11] = -1.0f;
	m.m[14] = -(2.0f * farZ * nearZ) / (farZ - nearZ);
	return m;
}

// ---------------------------------------------------------------------------
// GL scene: a candle-lit crypt and an iron frame around the screen
// ---------------------------------------------------------------------------
const char *VertexShader = R"(#version 300 es
uniform mat4 uMvp;
uniform mat4 uModel;
layout(location=0) in vec3 aPos;
layout(location=1) in float aShade;
layout(location=2) in vec3 aNormal;
out vec3 vWorld;
out vec3 vNormal;
out float vShade;
void main() {
	vec4 w = uModel * vec4(aPos, 1.0);
	vWorld = w.xyz;
	vNormal = mat3(uModel) * aNormal;
	vShade = aShade;
	gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char *FragmentShader = R"(#version 300 es
precision highp float;
uniform vec4 uColor;
uniform int uMat;
uniform vec3 uEye;
uniform vec4 uLights[6];
uniform float uTime;
uniform float uFog;
uniform vec3 uAmbient;
in vec3 vWorld;
in vec3 vNormal;
in float vShade;
out vec4 oColor;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float noise(vec2 p) {
	vec2 i = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}
float fbm(vec2 p) { return 0.5 * noise(p) + 0.3 * noise(p * 2.7) + 0.2 * noise(p * 6.1); }
float segment(vec2 p, vec2 a, vec2 b) {
	vec2 pa = p - a, ba = b - a;
	float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
	return length(pa - ba * h);
}

void main() {
	vec3 n = normalize(vNormal);
	vec3 base = uColor.rgb;
	vec3 glow = vec3(0.0);
	if (uMat == 4) { // flame / emissive
		float f = 0.85 + 0.15 * sin(uTime * 17.0 + vWorld.x * 40.0);
		oColor = vec4(uColor.rgb * f, 1.0);
		return;
	}
	if (uMat == 1) { // flagstone floor with a faint pentagram
		vec2 p = vWorld.xz / 0.85;
		vec2 cell = floor(p + vec2(0.5 * mod(floor(p.y), 2.0), 0.0));
		vec2 f = fract(p + vec2(0.5 * mod(floor(p.y), 2.0), 0.0));
		float edge = min(min(f.x, 1.0 - f.x), min(f.y, 1.0 - f.y));
		float mortar = smoothstep(0.015, 0.05, edge);
		float tone = 0.65 + 0.6 * hash(cell);
		base *= mix(0.2, tone * (0.7 + 0.6 * fbm(vWorld.xz * 5.0)), mortar);
		vec2 q = vWorld.xz;
		float r = length(q);
		float lines = min(abs(r - 1.05), abs(r - 1.18));
		for (int k = 0; k < 5; k++) {
			float a0 = 1.5708 + float(k) * 2.51327;
			float a1 = a0 + 2.51327;
			lines = min(lines, segment(q, 1.05 * vec2(cos(a0), sin(a0)), 1.05 * vec2(cos(a1), sin(a1))));
		}
		float pulse = 0.75 + 0.25 * sin(uTime * 1.1);
		glow = vec3(0.32, 0.02, 0.008) * smoothstep(0.022, 0.004, lines) * pulse;
	} else if (uMat == 2) { // stone blocks
		vec2 uv = abs(n.y) > 0.5 ? vWorld.xz : vec2(vWorld.x + vWorld.z, vWorld.y);
		float row = floor(uv.y / 0.32);
		vec2 b = vec2(uv.x / 0.55 + 0.5 * mod(row, 2.0), uv.y / 0.32);
		vec2 f = fract(b);
		float edge = min(min(f.x, 1.0 - f.x) * 0.55, min(f.y, 1.0 - f.y) * 0.32);
		float mortar = smoothstep(0.006, 0.02, edge);
		base *= mix(0.25, (0.7 + 0.5 * hash(floor(b))) * (0.75 + 0.5 * fbm(uv * 4.0)), mortar);
	} else if (uMat == 5) { // wood grain
		float grain = fbm(vec2(vWorld.x * 3.0, (vWorld.z + vWorld.y) * 40.0));
		base *= 0.65 + 0.6 * grain;
	} else if (uMat == 6) { // old beige plastic
		base *= 0.92 + 0.12 * noise(vWorld.xy * 300.0 + vWorld.z * 170.0);
	} else if (uMat == 3) { // wrought iron / bronze
		base *= 0.75 + 0.5 * fbm(vWorld.xy * 25.0 + vWorld.z * 13.0);
	}

	vec3 light = uAmbient;
	for (int i = 0; i < 6; i++) {
		vec3 d = uLights[i].xyz - vWorld;
		float dist = length(d);
		float att = uLights[i].w / (1.0 + dist * dist * 2.4);
		float ndl = max(dot(n, d / dist), 0.0) * 0.8 + 0.2;
		light += vec3(1.0, 0.52, 0.18) * att * ndl;
	}
	if (uMat == 3) { // a little specular sheen on metal
		vec3 v = normalize(uEye - vWorld);
		for (int i = 0; i < 6; i++) {
			vec3 l = normalize(uLights[i].xyz - vWorld);
			float s = pow(max(dot(reflect(-l, n), v), 0.0), 24.0);
			light += vec3(1.0, 0.6, 0.25) * s * uLights[i].w * 0.6 / (1.0 + dot(uLights[i].xyz - vWorld, uLights[i].xyz - vWorld));
		}
	}
	vec3 col = base * light * vShade + glow;
	float fd = length(vWorld - uEye);
	col = mix(col, vec3(0.004, 0.002, 0.002), 1.0 - exp(-fd * uFog));
	oColor = vec4(col, 1.0);
}
)";

// Player hands: low-res N64-style texture, cel shading with a rim light and
// an ink outline (inverted hull), in the spirit of Breath of the Wild.
const char *HandVertexShader = R"(#version 300 es
uniform mat4 uMvp;
uniform mat4 uModel;
uniform mat4 uViewProj;
uniform float uOutline; // > 0: push the hull out along the normal (world metres)
layout(location=0) in vec3 aPos;
layout(location=1) in float aShade;
layout(location=2) in vec3 aNormal;
out vec3 vWorld;
out vec3 vNormal;
out vec3 vObj;
void main() {
	vec4 w = uModel * vec4(aPos, 1.0);
	vec3 n = normalize(mat3(uModel) * aNormal);
	vWorld = w.xyz;
	vNormal = n;
	vObj = aPos;
	if (uOutline > 0.0)
		gl_Position = uViewProj * vec4(w.xyz + n * uOutline, 1.0);
	else
		gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char *HandFragmentShader = R"(#version 300 es
precision highp float;
uniform vec4 uColor;
uniform int uMat;       // 0 skin, 1 claw / horn, 2 iron, 3 ember
uniform vec3 uEye;
uniform float uOutline;
uniform sampler2D uTex; // 32x32, bilinear: the N64 look
in vec3 vWorld;
in vec3 vNormal;
in vec3 vObj;
out vec4 oColor;
void main() {
	if (uOutline > 0.0) {
		oColor = vec4(0.03, 0.01, 0.01, 1.0);
		return;
	}
	vec3 n = normalize(vNormal);
	if (!gl_FrontFacing) n = -n;
	vec3 v = normalize(uEye - vWorld);
	// Texture coordinates from the stretched unit mesh (wraps around limbs).
	vec2 uv = vec2(atan(vObj.y, vObj.x) * 0.3183 + 0.5, vObj.z + 0.5) * vec2(2.0, 1.5);
	vec3 tex = texture(uTex, uv).rgb;
	vec3 albedo = uColor.rgb * mix(vec3(1.0), tex * 1.6, uMat == 2 ? 0.5 : 0.9);
	if (uMat == 3) {
		oColor = vec4(uColor.rgb * (0.8 + 0.4 * tex.r), 1.0);
		return;
	}
	vec3 l = normalize(vec3(0.35, 0.85, 0.45));
	float ndl = dot(n, l);
	// Two soft cel bands: shadow, mid, lit.
	float lit = smoothstep(-0.05, 0.05, ndl) * 0.55 + smoothstep(0.45, 0.55, ndl) * 0.2;
	vec3 shadow = albedo * vec3(0.38, 0.30, 0.42); // cool purple shadows
	vec3 c = mix(shadow, albedo * vec3(1.08, 1.0, 0.92), lit / 0.75);
	// Rim light on the edges facing away from the eye.
	float rim = pow(1.0 - max(dot(n, v), 0.0), 3.0);
	c += vec3(1.0, 0.75, 0.55) * smoothstep(0.35, 0.6, rim) * (0.35 + 0.35 * step(0.0, ndl));
	// Toon glint on iron and claws.
	if (uMat == 1 || uMat == 2) {
		float spec = pow(max(dot(reflect(-l, n), v), 0.0), uMat == 2 ? 24.0 : 12.0);
		c += vec3(0.9, 0.85, 0.7) * step(0.6, spec) * 0.5;
	}
	oColor = vec4(c, 1.0);
}
)";

const char *TexVertexShader = R"(#version 300 es
uniform mat4 uMvp;
uniform float uPull; // standees: depth as if this much closer (keeps the picture, settles ties with cards)
uniform mat4 uLocal; // quad -> board-local metres (diorama clip)
layout(location=0) in vec2 aPos;
layout(location=1) in vec2 aUv;
out vec2 vUv;
out vec3 vClipPos;
void main() {
	vUv = aUv;
	vClipPos = (uLocal * vec4(aPos, 0.0, 1.0)).xyz;
	gl_Position = uMvp * vec4(aPos, 0.0, 1.0);
	if (uPull != 0.0) {
		vec4 q = uMvp * vec4(aPos, uPull, 1.0);
		gl_Position.z = q.z / q.w * gl_Position.w;
	}
}
)";

const char *TexFragmentShader = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;  // board (RGBA)
uniform sampler2D uTexA; // standee atlas, pre-filled with 0
uniform sampler2D uTexB; // standee atlas, pre-filled with 255
uniform sampler2D uPal;  // 256 x 1 palette
uniform vec4 uRect;
uniform float uShear;    // wall cards: v offset per unit of u
uniform float uAlpha;    // paper opacity (see-through walls)
uniform float uFade;     // wall cards in the dark: share of pixels kept (ordered dither)
uniform int uKind;       // 0 = board, 1 = paper standee / wall card, 2 = shadow decal
uniform float uCut;      // standees: atlas v below which black (shadow) pixels are dropped
uniform float uDark;     // 1 = near-black pixels are empty space (walls, objects in the dark)
uniform vec2 uClip;      // diorama: half width and depth of the board; paper past its rim is cut off
uniform vec3 uHead;      // diorama: the viewer, board-local metres
uniform vec3 uHeroP;
uniform float uHeroR;
uniform int uSee;        // 1: paper between the viewer and the hero turns to a see-through mesh
in vec2 vUv;
in vec3 vClipPos;
out vec4 oColor;
// Between the viewer's eyes and the hero: a stretch of the line of sight,
// widening from the eyes to the hero's size.
bool HidesHero(vec3 p) {
	vec3 d = uHeroP - uHead;
	float t = dot(p - uHead, d) / max(dot(d, d), 1e-6);
	if (t < 0.02 || t > 0.97) return false;
	return length(p - (uHead + d * t)) < uHeroR * min(1.0, t * 3.0);
}

void main() {
	if (abs(vClipPos.x) > uClip.x || abs(vClipPos.z) > uClip.y) discard; // the invisible wall around the board
	vec2 uv = uRect.xy + vUv * uRect.zw + vec2(0.0, vUv.x * uShear);
	if (uKind == 0) {
		oColor = vec4(texture(uTex, uv).rgb, 1.0);
		return;
	}
	ivec2 size = textureSize(uTexA, 0);
	ivec2 p = clamp(ivec2(floor(uv * vec2(size))), ivec2(0), size - 1);
	float a = texelFetch(uTexA, p, 0).r;
	float b = texelFetch(uTexB, p, 0).r;
	if (abs(a - b) > 0.002) discard;
	int index = int(a * 255.0 + 0.5);
	if (uKind == 2) { // the sprite's baked shadow, printed on the board
		if (index != 0) discard;
		oColor = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}
	if (index == 0 && uv.y > uCut) discard; // shadow stays on the board, not on the paper
	vec3 c = texelFetch(uPal, ivec2(index, 0), 0).rgb;
	if (uDark > 0.5 && max(c.r, max(c.g, c.b)) < 0.006) discard; // darkness is empty space
	if (uFade < 0.999) {
		const float bayer[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
		ivec2 q = ivec2(gl_FragCoord.xy) & 3;
		if ((bayer[q.y * 4 + q.x] + 0.5) / 16.0 > uFade) discard;
	}
	if (!gl_FrontFacing) c *= 0.7; // the back of the paper: the same print, seen through, a little darker
	if (uSee == 1 && HidesHero(vClipPos) && mod(floor(gl_FragCoord.x) + floor(gl_FragCoord.y), 3.0) != 0.0) discard;
	oColor = vec4(c, uAlpha);
}
)";

// Town buildings ("maquette"): the game's own painting of each building on a 3D model.
const char *MaquetteVertexShader = R"(#version 300 es
uniform mat4 uMvp;    // board -> clip
uniform vec4 uGeo;    // view width, view height, board width (m), board depth (m)
uniform float uPx;    // metres per view pixel
uniform vec2 uOrigin; // board position of map point 0,0 this frame
uniform highp int uPress;
uniform vec3 uFold[16]; // per house: fold (1 standing, 0 lying flat), direction it lies towards (board px)
layout(location=0) in vec4 aPos; // map x, map row, height (view pixels), card flag + 2 * house
layout(location=1) in vec2 aUv;  // atlas pixel of this vertex's colour
layout(location=2) in vec2 aOwn; // atlas pixel where the game's camera sees this point
out vec2 vUv;
out vec2 vOwn;
out vec2 vScreen;
out vec2 vBoard;
out float vHeight;
out vec2 vFolded;
out vec3 vLocal;
out float vFold;
flat out float vCard;
flat out float vHouse;
void main() {
	vBoard = aPos.xy + uOrigin;
	vScreen = vec2(vBoard.x, vBoard.y - aPos.z);
	vHeight = aPos.z;
	// Flag: 1 = a face the game's camera sees, + 2 * house, + 64 for a pure
	// card (chimney on the ridge).
	float w = aPos.w > 63.5 ? aPos.w - 64.0 : aPos.w;
	int house = int(w + 0.5) / 2;
	vCard = mod(w + 0.5, 2.0) >= 1.0 ? (aPos.w > 63.5 ? 2.0 : 1.0) : 0.0;
	vUv = aUv;
	vOwn = aOwn;
	// Pop-up book: the house stands up from lying flat (hinged at the ground,
	// lying towards the board's nearest edge) as it comes onto the board.
	// Parallel fold of a pop-up book: each point turns about its own foot, so
	// walls stay parallel and the house collapses flat like a cardboard box;
	// the spring's overshoot leans it just past upright before it settles.
	vec3 fold = uFold[clamp(house, 0, 15)];
	vHouse = float(house);
	float f = max(fold.x, 0.0);
	vFold = f;
	float angle = f * 1.5707963;
	float z = aPos.z * sin(angle) + 3.0 * (1.0 - clamp(f, 0.0, 1.0)); // lying paper rests just above the board
	float lying = aPos.z * cos(angle);
	float rowF = vBoard.y + lying * fold.z;
	float colF = vBoard.x + lying * (fold.y > 1.5 ? fold.y - 2.0 : fold.y);
	// The invisible wall around the board. At the near rim a house is pressed
	// flat against it, keeping its place in the picture (same view row: the
	// height grows by what the row lost), so the game's camera still sees it
	// there; at the other edges it is cut off (fragment shader).
	float row = uPress == 1 ? min(rowF, uGeo.y) : rowF;
	float height = z + (row - rowF);
	vFolded = vec2(colF, rowF);
	vec3 p = vec3((colF / uGeo.x - 0.5) * uGeo.z, height * uPx, (row / uGeo.y - 0.5) * uGeo.w);
	vLocal = p;
	gl_Position = uMvp * vec4(p, 1.0);
}
)";

// The board's rim walls (town): an invisible wall along each edge of the board
// that shows only inside the buildings it cuts, as their cross-section.
const char *RimVertexShader = R"(#version 300 es
uniform mat4 uMvp;  // board -> clip
uniform vec3 uA;    // the wall's ends on the board, board-local metres
uniform vec3 uB;
uniform float uTopM; // the wall's height (metres)
layout(location=0) in vec2 aPos; // along the wall, up
out vec3 vLocal;
void main() {
	vLocal = mix(uA, uB, aPos.x) + vec3(0.0, aPos.y * uTopM, 0.0);
	gl_Position = uMvp * vec4(vLocal, 1.0);
}
)";

// Dungeon pieces: instanced, lit per map tile through the game's own light tables.
const char *DungeonVertexShader = R"(#version 300 es
uniform mat4 uMvp;    // board -> clip
uniform vec4 uGeo;    // view width, view height, board width (m), board depth (m)
uniform float uPx;
uniform vec2 uOrigin; // board position of map point 0,0
layout(location=0) in vec3 aPos; // tiles from the piece's corner, height (view px)
layout(location=1) in vec2 aUv;  // atlas pixel
layout(location=2) in vec2 aAt;  // the piece's corner on the map
out vec2 vUv;
out vec2 vMap;
out vec3 vLocal;
void main() {
	vMap = aAt + aPos.xy;
	vUv = aUv;
	vec2 b = uOrigin + vec2(32.0 * (vMap.x - vMap.y), 16.0 * (vMap.x + vMap.y));
	vLocal = vec3((b.x / uGeo.x - 0.5) * uGeo.z, aPos.z * uPx + 0.0012, (b.y / uGeo.y - 0.5) * uGeo.w);
	gl_Position = uMvp * vec4(vLocal, 1.0);
}
)";

const char *DungeonFragmentShader = R"(#version 300 es
precision highp float;
precision highp usampler2D;
uniform usampler2D uA;     // atlas: palette index
uniform sampler2D uPal;
uniform usampler2D uLight; // light level per map tile (texel = y, x)
uniform usampler2D uTable; // palette index under each light level
uniform vec4 uGeo;
uniform vec3 uHead;
uniform vec3 uHeroP;
uniform float uHeroR;
uniform int uHero;
in vec2 vUv;
in vec2 vMap;
in vec3 vLocal;
out vec4 oColor;
bool HidesHero(vec3 p) {
	vec3 d = uHeroP - uHead;
	float t = dot(p - uHead, d) / max(dot(d, d), 1e-6);
	if (t < 0.02 || t > 0.97) return false;
	return length(p - (uHead + d * t)) < uHeroR * min(1.0, t * 3.0);
}
float LevelAt(ivec2 t) { return float(texelFetch(uLight, clamp(t.yx, ivec2(0), ivec2(111)), 0).r); }
float SmoothLevel(vec2 m) {
	vec2 g = m - 0.5;
	ivec2 i = ivec2(floor(g));
	vec2 f = g - vec2(i);
	return mix(mix(LevelAt(i), LevelAt(i + ivec2(1, 0)), f.x), mix(LevelAt(i + ivec2(0, 1)), LevelAt(i + ivec2(1, 1)), f.x), f.y);
}
// Where the light runs out the tiles flicker between dark and none: a wider
// average keeps the edge of the dark rock in one piece.
float EdgeLevel(vec2 m, float level) {
	if (level < 12.5) return level;
	float wide = 0.25 * (SmoothLevel(m + vec2(1.0, 1.0)) + SmoothLevel(m + vec2(-1.0, 1.0)) + SmoothLevel(m + vec2(1.0, -1.0)) + SmoothLevel(m - 1.0));
	return max(12.5, 0.75 * wide + 0.25 * level);
}
vec3 Shade(uint index, int level) {
	uint c = texelFetch(uTable, ivec2(int(index), level), 0).r;
	return texelFetch(uPal, ivec2(int(c), 0), 0).rgb;
}
void main() {
	// Cut at the board's four rims.
	if (abs(vLocal.x) > uGeo.z * 0.5 || abs(vLocal.z) > uGeo.w * 0.5) discard;
	// Between the viewer and the hero: see-through mesh.
	if (uHero == 1 && HidesHero(vLocal) && mod(floor(gl_FragCoord.x) + floor(gl_FragCoord.y), 3.0) != 0.0) discard;
	// Light blends between tile centres. A dark neighbour (the void behind a
	// wall) does not pull a lit wall into the dark.
	vec2 g = vMap - 0.5;
	ivec2 i = ivec2(floor(g));
	vec2 f = g - vec2(i);
	float a = LevelAt(i), b = LevelAt(i + ivec2(1, 0)), c = LevelAt(i + ivec2(0, 1)), d = LevelAt(i + ivec2(1, 1));
	float own = LevelAt(ivec2(floor(vMap)));
	float level = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
	level = clamp(level, own - 3.0, own + 3.0);
	float fade = clamp((15.0 - EdgeLevel(vMap, level)) * 1.2, 0.0, 1.0);
	if (fade < 1.0) {
		ivec2 q = ivec2(gl_FragCoord.xy) & 3;
		int m = ((q.x ^ q.y) & 1) * 8 + (q.y & 1) * 4 + (((q.x ^ q.y) >> 1) & 1) * 2 + ((q.y >> 1) & 1);
		if (fade <= (float(m) + 0.5) / 16.0) discard;
	}
	ivec2 size = textureSize(uA, 0);
	level = clamp(level, 0.0, 15.0);
	int l0 = int(floor(level));
	// Four samples across the pixel's footprint: no sparkle from afar.
	vec2 dx = clamp(dFdx(vUv), -4.0, 4.0) * 0.25, dy = clamp(dFdy(vUv), -4.0, 4.0) * 0.25;
	vec3 sum = vec3(0.0);
	for (int n = 0; n < 4; n++) {
		vec2 at = vUv + ((n & 1) == 0 ? -dx : dx) + ((n & 2) == 0 ? -dy : dy);
		uint index = texelFetch(uA, clamp(ivec2(floor(at)), ivec2(0), size - 1), 0).r;
		sum += mix(Shade(index, l0), Shade(index, min(15, l0 + 1)), level - float(l0));
	}
	oColor = vec4(sum * 0.25, 1.0);
}
)";

const char *RimFragmentShader = R"(#version 300 es
precision highp float;
precision highp usampler2D;
uniform usampler2D uLight; // dungeons: light level per map tile
uniform int uDark;         // 1: leave out what lies in the dark
uniform vec4 uGeo;   // view width, view height (px), board width, depth (m)
uniform float uPx;   // metres per view pixel
uniform vec2 uOrigin; // board position of map point 0,0
uniform usampler2D uTop; // buildings' top height (view px) per map sample
uniform float uRes;  // samples per tile
uniform vec3 uA;
uniform vec3 uB;
in vec3 vLocal;
out vec4 oColor;
float LevelAt(ivec2 t) { return float(texelFetch(uLight, clamp(t.yx, ivec2(0), ivec2(111)), 0).r); }
float SmoothLevel(vec2 m) {
	vec2 g = m - 0.5;
	ivec2 i = ivec2(floor(g));
	vec2 f = g - vec2(i);
	return mix(mix(LevelAt(i), LevelAt(i + ivec2(1, 0)), f.x), mix(LevelAt(i + ivec2(0, 1)), LevelAt(i + ivec2(1, 1)), f.x), f.y);
}
// Where the light runs out the tiles flicker between dark and none: a wider
// average keeps the edge of the dark rock in one piece.
float EdgeLevel(vec2 m, float level) {
	if (level < 12.5) return level;
	float wide = 0.25 * (SmoothLevel(m + vec2(1.0, 1.0)) + SmoothLevel(m + vec2(-1.0, 1.0)) + SmoothLevel(m + vec2(1.0, -1.0)) + SmoothLevel(m - 1.0));
	return max(12.5, 0.75 * wide + 0.25 * level);
}
void main() {
	vec2 b = vec2((vLocal.x / uGeo.z + 0.5) * uGeo.x, (vLocal.z / uGeo.w + 0.5) * uGeo.y);
	float h = vLocal.y / uPx;
	vec2 m = b - uOrigin; // map column, row
	vec2 tile = vec2(m.x / 32.0 + m.y / 16.0, m.y / 16.0 - m.x / 32.0) * 0.5;
	ivec2 s = ivec2(floor(tile * uRes));
	ivec2 size = textureSize(uTop, 0);
	if (s.x < 0 || s.y < 0 || s.x >= size.x || s.y >= size.y) discard;
	uvec2 span = texelFetch(uTop, s, 0).rg;
	float top = float(span.r);
	if (uDark == 1) {
		// Dungeons: slopes between the samples instead of steps.
		vec2 gs = tile * uRes - 0.5;
		ivec2 c = clamp(ivec2(floor(gs)), ivec2(0), size - 2);
		vec2 w = clamp(gs - vec2(c), 0.0, 1.0);
		vec4 n = vec4(float(texelFetch(uTop, c, 0).r), float(texelFetch(uTop, c + ivec2(1, 0), 0).r), float(texelFetch(uTop, c + ivec2(0, 1), 0).r), float(texelFetch(uTop, c + ivec2(1, 1), 0).r));
		float lo = min(min(n.x, n.y), min(n.z, n.w)), hi = max(max(n.x, n.y), max(n.z, n.w));
		if (lo > 0.0 && hi - lo < 40.0) top = mix(mix(n.x, n.y, w.x), mix(n.z, n.w, w.x), w.y);
	}
	if (h > top || h < float(span.g)) discard;
	if (uDark == 1) {
		// Dungeons: the cut fades out with the light, like the walls it closes.
		vec2 g = tile - 0.5;
		ivec2 i = ivec2(floor(g));
		vec2 f = g - vec2(i);
		float own = LevelAt(ivec2(floor(tile)));
		float level = mix(mix(LevelAt(i), LevelAt(i + ivec2(1, 0)), f.x), mix(LevelAt(i + ivec2(0, 1)), LevelAt(i + ivec2(1, 1)), f.x), f.y);
		level = clamp(level, own - 3.0, own + 3.0);
		float fade = clamp((15.0 - EdgeLevel(tile, level)) * 1.2, 0.0, 1.0);
		ivec2 q = ivec2(gl_FragCoord.xy) & 3;
		int o = ((q.x ^ q.y) & 1) * 8 + (q.y & 1) * 4 + (((q.x ^ q.y) >> 1) & 1) * 2 + ((q.y >> 1) & 1);
		if (fade <= (float(o) + 0.5) / 16.0) discard;
		// The stone around it is darker than the town: a darker cut.
		oColor = vec4(0.0055, 0.0050, 0.0065, 1.0);
		return;
	}
	// The cut: almost black.
	vec3 c = vec3(0.018, 0.016, 0.020);
	oColor = vec4(c, 1.0);
}
)";

const char *MaquetteFragmentShader = R"(#version 300 es
precision highp float;
uniform sampler2D uA;   // atlas: palette index, real art
uniform sampler2D uPal;
uniform vec4 uGeo;
uniform vec4 uHeroBox;
uniform float uHeroY;
uniform int uHero;
in vec2 vUv;
in vec2 vScreen;
in vec2 vBoard;
in float vHeight;
in vec2 vFolded;
in vec2 vOwn;
in vec3 vLocal;
in float vFold;
flat in float vHouse;
uniform highp mat4 uMvp;
uniform float uPx;
uniform vec4 uCutBox[16];  // per house: board px x0, row0, x1, row1 of its footprint
uniform vec2 uCutInfo[16]; // per house: rim edges cutting it (1 left, 2 right, 4 far, 8 near), top height (px)
uniform vec3 uHead; // the viewer, board-local metres
uniform vec3 uHeroP; // the hero's middle, board-local metres
uniform float uHeroR;
uniform highp int uPress;  // 1: the near rim presses houses flat (board seen from the front)
flat in float vCard;
out vec4 oColor;
// Between the viewer's eyes and the hero: a stretch of the line of sight,
// widening from the eyes to the hero's size.
bool HidesHero(vec3 p) {
	vec3 d = uHeroP - uHead;
	float t = dot(p - uHead, d) / max(dot(d, d), 1e-6);
	if (t < 0.02 || t > 0.97) return false;
	return length(p - (uHead + d * t)) < uHeroR * min(1.0, t * 3.0);
}

void main() {

	ivec2 size = textureSize(uA, 0);
	vec2 t = texelFetch(uA, clamp(ivec2(floor(vUv)), ivec2(0), size - 1), 0).rg;
	// Cards and folded houses show only what stands on the house's art as the
	// game's camera sees it.
	// Faces it never sees (the back of a folded house) close the house; seen
	// from close to the game's own angle they keep inside its outline, so the
	// picture there stays the original one.
	float own = texelFetch(uA, clamp(ivec2(floor(vOwn)), ivec2(0), size - 1), 0).g;
	gl_FragDepth = gl_FragCoord.z;
	// Close to the game's own angle the picture is the original one: faces are
	// cut to the house's art (back faces keep inside its outline). From other
	// angles the houses are whole solid boxes.
	bool gameView = dot(normalize(uHead - vLocal), vec3(0.0, 0.4472136, 0.8944272)) > 0.94;
	// A house cut open at the rim: a solid box, so the inside of a face seen on
	// the board means the line of sight came in through the cut; it is covered
	// by a cap on the rim's plane (a clean cross-section, like a model sawn
	// through).
	int hi = int(vHouse + 0.5);
	bool onBoard = vFolded.x >= 0.0 && vFolded.x <= uGeo.x && vFolded.y >= 0.0 && vFolded.y <= uGeo.y;
	if (!gl_FrontFacing && !gameView && onBoard && vCard < 1.5 && hi < 16 && uCutInfo[hi].x > 0.5) {
		int mask = int(uCutInfo[hi].x + 0.5);
		// Board px: x, row, height.
		vec3 h = vec3((uHead.x / uGeo.z + 0.5) * uGeo.x, (uHead.z / uGeo.w + 0.5) * uGeo.y, uHead.y / uPx);
		vec3 f = vec3((vLocal.x / uGeo.z + 0.5) * uGeo.x, (vLocal.z / uGeo.w + 0.5) * uGeo.y, vLocal.y / uPx);
		vec3 d = f - h;
		float best = -1.0;
		for (int e = 0; e < 4; e++) {
			if ((mask & (1 << e)) == 0) continue;
			float plane = e == 0 ? 0.0 : e == 1 ? uGeo.x : e == 2 ? 0.0 : uGeo.y;
			float hp = e < 2 ? h.x : h.y, dp = e < 2 ? d.x : d.y;
			bool outside = e == 0 || e == 2 ? hp < plane : hp > plane;
			if (!outside || abs(dp) < 1e-4) continue;
			float t = (plane - hp) / dp;
			if (t > 0.0 && t < 1.0) best = max(best, t);
		}
		if (best > 0.0) {
			vec3 c = h + d * best;
			if (c.z >= 0.0 && c.x >= -0.5 && c.x <= uGeo.x + 0.5 && c.y >= -0.5 && c.y <= uGeo.y + 0.5) {
				vec4 q = uMvp * vec4((c.x / uGeo.x - 0.5) * uGeo.z, c.z * uPx, (c.y / uGeo.y - 0.5) * uGeo.w, 1.0);
				gl_FragDepth = clamp(q.z / q.w * 0.5 + 0.5, 0.0, 1.0);
				// The cut face: dark masonry (courses of stones in the rim's plane).
				float u = abs(c.x) < 0.6 || abs(c.x - uGeo.x) < 0.6 ? c.y * 2.0 : c.x;
				float course = floor(c.z / 9.0);
				bool mortar = mod(c.z, 9.0) < 1.2 || mod(u + mod(course, 2.0) * 9.0, 18.0) < 1.2;
				float shade = 0.85 + 0.15 * fract(sin(dot(vec2(floor((u + mod(course, 2.0) * 9.0) / 18.0), course), vec2(12.9898, 78.233))) * 43758.5453);
				oColor = vec4(mortar ? vec3(0.010, 0.010, 0.013) : vec3(0.040, 0.040, 0.058) * shade, 1.0);
				if (!(abs(c.x) < 0.6 || abs(c.x - uGeo.x) < 0.6)) {
					// Near or far rim: the cut shows the house's own picture there (as
					// the game's camera sees that spot), a little darker.
					vec2 ac = vec2(c.x, c.y - c.z) + (vOwn - vScreen);
					vec2 at = texelFetch(uA, clamp(ivec2(floor(ac)), ivec2(0), size - 1), 0).rg;
					if (at.g > 0.9)
						oColor = vec4(texelFetch(uPal, ivec2(int(at.r * 255.0 + 0.5), 0), 0).rgb * 0.75, 1.0);
				}
				return;
			}
		}
	}
	// Pressed against the near rim only the faces the game's camera sees stay
	// (on one plane, back faces would print over them).
	if (uPress == 1 && vFolded.y > uGeo.y + 0.5 && vCard < 0.5) discard;
	if (uPress == 0 && vFolded.y > uGeo.y) discard;
	// Cut off at the far rim and the sides (and at the near rim on a turned
	// board).
	if (vFolded.x < 0.0 || vFolded.x > uGeo.x || vFolded.y < 0.0) discard;
	if (vCard > 1.5 || (vCard > 0.5 && gameView)) {
		if (own < 0.75) discard;
	} else if (vCard < 0.5 && own < 0.25 && gameView) {
		discard;
	}
	// Between the viewer and the hero: see-through mesh.
	if (uHero == 1 && HidesHero(vLocal)) {
		if (mod(floor(gl_FragCoord.x) + floor(gl_FragCoord.y), 3.0) != 0.0) discard;
	}
	oColor = vec4(texelFetch(uPal, ivec2(int(t.r * 255.0 + 0.5), 0), 0).rgb, 1.0);
	// Paper folding down turns away from the light a little.
	oColor.rgb *= mix(0.7, 1.0, clamp(vFold, 0.0, 1.0));
}
)";

enum Material : int {
	MatPlain = 0,
	MatFloor = 1,
	MatStone = 2,
	MatMetal = 3,
	MatFlame = 4,
	MatWood = 5,
	MatPlastic = 6,
};

struct Scene {
	GLuint program = 0;
	GLint uMvp = -1, uModel = -1, uColor = -1, uMat = -1, uEye = -1, uLights = -1, uTime = -1, uFog = -1, uAmbient = -1;
	// Textured quads (diorama board and paper standees).
	GLuint texProgram = 0;
	GLint tMvp = -1, tTex = -1, tRect = -1, tKind = -1, tTexA = -1, tTexB = -1, tPal = -1, tShear = -1, tCut = -1, tDark = -1, tPull = -1, tAlpha = -1;
	GLint tLocal = -1, tClip = -1, tHead = -1, tHeroP = -1, tHeroR = -1, tSee = -1, tFade = -1;
	// Town buildings: 3D models painted with the game's own picture of them.
	GLuint maqProgram = 0;
	GLint mMvp = -1, mGeo = -1, mPx = -1, mA = -1, mPal = -1, mHeroBox = -1, mHeroY = -1, mHero = -1, mHeroP = -1, mHeroR = -1,
	      mPress = -1, mCutBox = -1, mCutInfo = -1, mOrigin = -1, mFold = -1, mHead = -1;
	// The board's rim walls: where a building runs past the rim it is cut there
	// and the wall closes the cut (a cross-section, no hollow inside).
	GLuint rimProgram = 0, rimVao = 0, rimVbo = 0;
	GLint rMvp = -1, rA = -1, rB = -1, rTopM = -1, rGeo = -1, rPx = -1, rOrigin = -1, rTop = -1, rRes = -1, rLight = -1, rDark = -1;
	// Dungeon pieces.
	GLuint dunProgram = 0;
	GLint dMvp = -1, dGeo = -1, dPx = -1, dOrigin = -1, dA = -1, dPal = -1, dLight = -1, dTable = -1, dHead = -1, dHeroP = -1, dHeroR = -1, dHero = -1;
	GLuint quadVao = 0, quadVbo = 0;
	GLuint cubeVao = 0, cubeVbo = 0;
	// Hands: cel shader with an N64-style texture.
	GLuint handProgram = 0, handTex = 0;
	GLint hMvp = -1, hModel = -1, hViewProj = -1, hOutline = -1, hColor = -1, hMat = -1, hEye = -1, hTex = -1;
	// Smooth meshes (unit size, centred): sphere, cone (apex at -Z), cylinder along Z.
	GLuint meshVao[3] = {}, meshVbo[3] = {};
	int meshCount[3] = {};
	GLuint fbo = 0;
	GLuint depth = 0;
	int depthW = 0, depthH = 0;
	PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fbTexMs = nullptr;
	PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC rbStorageMs = nullptr;
	Mat4 viewProj {};
};

GLuint Compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, nullptr);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetShaderInfoLog(s, sizeof(log), nullptr, log);
		LOGE("shader: %s", log);
	}
	return s;
}

void InitScene(Scene &sc)
{
	sc.program = glCreateProgram();
	glAttachShader(sc.program, Compile(GL_VERTEX_SHADER, VertexShader));
	glAttachShader(sc.program, Compile(GL_FRAGMENT_SHADER, FragmentShader));
	glLinkProgram(sc.program);
	GLint linked = 0;
	glGetProgramiv(sc.program, GL_LINK_STATUS, &linked);
	if (!linked) {
		char log[1024];
		glGetProgramInfoLog(sc.program, sizeof(log), nullptr, log);
		LOGE("program: %s", log);
	}
	sc.uMvp = glGetUniformLocation(sc.program, "uMvp");
	sc.uModel = glGetUniformLocation(sc.program, "uModel");
	sc.uColor = glGetUniformLocation(sc.program, "uColor");
	sc.uMat = glGetUniformLocation(sc.program, "uMat");
	sc.uEye = glGetUniformLocation(sc.program, "uEye");
	sc.uLights = glGetUniformLocation(sc.program, "uLights");
	sc.uTime = glGetUniformLocation(sc.program, "uTime");
	sc.uFog = glGetUniformLocation(sc.program, "uFog");
	sc.uAmbient = glGetUniformLocation(sc.program, "uAmbient");

	sc.handProgram = glCreateProgram();
	glAttachShader(sc.handProgram, Compile(GL_VERTEX_SHADER, HandVertexShader));
	glAttachShader(sc.handProgram, Compile(GL_FRAGMENT_SHADER, HandFragmentShader));
	glLinkProgram(sc.handProgram);
	{
		GLint ok = 0;
		glGetProgramiv(sc.handProgram, GL_LINK_STATUS, &ok);
		if (!ok) {
			char log[512] = {};
			glGetProgramInfoLog(sc.handProgram, sizeof(log), nullptr, log);
			LOGE("hand shader link: %s", log);
		}
	}
	sc.hMvp = glGetUniformLocation(sc.handProgram, "uMvp");
	sc.hModel = glGetUniformLocation(sc.handProgram, "uModel");
	sc.hViewProj = glGetUniformLocation(sc.handProgram, "uViewProj");
	sc.hOutline = glGetUniformLocation(sc.handProgram, "uOutline");
	sc.hColor = glGetUniformLocation(sc.handProgram, "uColor");
	sc.hMat = glGetUniformLocation(sc.handProgram, "uMat");
	sc.hEye = glGetUniformLocation(sc.handProgram, "uEye");
	sc.hTex = glGetUniformLocation(sc.handProgram, "uTex");
	{
		// 32x32 hide: mottled red with darker scale cells (sRGB-ish values, the
		// shader brightens it); bilinear and no mipmaps, like the N64.
		constexpr int T = 32;
		std::vector<uint8_t> px(T * T * 4);
		auto hash = [](int x, int y) {
			uint32_t h = static_cast<uint32_t>(x * 374761393 + y * 668265263);
			h = (h ^ (h >> 13)) * 1274126177u;
			return ((h ^ (h >> 16)) & 255) / 255.0f;
		};
		for (int y = 0; y < T; y++) {
			for (int x = 0; x < T; x++) {
				// Scale cells: offset rows of 8x6 ovals with dark seams.
				const int row = y / 6;
				const float cx = (x + (row % 2) * 4) % 8 - 3.5f, cy = y % 6 - 2.5f;
				const float d = (cx * cx) / 16.0f + (cy * cy) / 9.0f;
				const float seam = d > 0.75f ? 0.55f : 1.0f;
				const float noise = 0.8f + 0.35f * hash(x / 2, y / 2) + 0.1f * hash(x, y);
				const float v = std::min(1.0f, seam * noise * (1.0f - 0.25f * d));
				px[(y * T + x) * 4 + 0] = static_cast<uint8_t>(v * 160);
				px[(y * T + x) * 4 + 1] = static_cast<uint8_t>(v * 140);
				px[(y * T + x) * 4 + 2] = static_cast<uint8_t>(v * 130);
				px[(y * T + x) * 4 + 3] = 255;
			}
		}
		glGenTextures(1, &sc.handTex);
		glBindTexture(GL_TEXTURE_2D, sc.handTex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, T, T, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		glBindTexture(GL_TEXTURE_2D, 0);
	}

	sc.texProgram = glCreateProgram();
	glAttachShader(sc.texProgram, Compile(GL_VERTEX_SHADER, TexVertexShader));
	glAttachShader(sc.texProgram, Compile(GL_FRAGMENT_SHADER, TexFragmentShader));
	glLinkProgram(sc.texProgram);
	sc.tMvp = glGetUniformLocation(sc.texProgram, "uMvp");
	sc.tLocal = glGetUniformLocation(sc.texProgram, "uLocal");
	sc.tClip = glGetUniformLocation(sc.texProgram, "uClip");
	sc.tHead = glGetUniformLocation(sc.texProgram, "uHead");
	sc.tHeroP = glGetUniformLocation(sc.texProgram, "uHeroP");
	sc.tHeroR = glGetUniformLocation(sc.texProgram, "uHeroR");
	sc.tSee = glGetUniformLocation(sc.texProgram, "uSee");
	glUseProgram(sc.texProgram);
	glUniform2f(sc.tClip, 1e9f, 1e9f); // no rim outside the diorama
	glUniform1i(sc.tSee, 0);
	glUseProgram(0);
	sc.tTex = glGetUniformLocation(sc.texProgram, "uTex");
	sc.tRect = glGetUniformLocation(sc.texProgram, "uRect");
	sc.tKind = glGetUniformLocation(sc.texProgram, "uKind");
	sc.tTexA = glGetUniformLocation(sc.texProgram, "uTexA");
	sc.tTexB = glGetUniformLocation(sc.texProgram, "uTexB");
	sc.tPal = glGetUniformLocation(sc.texProgram, "uPal");
	sc.tShear = glGetUniformLocation(sc.texProgram, "uShear");
	sc.tCut = glGetUniformLocation(sc.texProgram, "uCut");
	sc.tDark = glGetUniformLocation(sc.texProgram, "uDark");
	sc.tPull = glGetUniformLocation(sc.texProgram, "uPull");
	sc.tAlpha = glGetUniformLocation(sc.texProgram, "uAlpha");
	sc.tFade = glGetUniformLocation(sc.texProgram, "uFade");

	sc.maqProgram = glCreateProgram();
	glAttachShader(sc.maqProgram, Compile(GL_VERTEX_SHADER, MaquetteVertexShader));
	glAttachShader(sc.maqProgram, Compile(GL_FRAGMENT_SHADER, MaquetteFragmentShader));
	glLinkProgram(sc.maqProgram);
	{
		GLint ok = 0;
		glGetProgramiv(sc.maqProgram, GL_LINK_STATUS, &ok);
		if (!ok) {
			char log[512] = {};
			glGetProgramInfoLog(sc.maqProgram, sizeof(log), nullptr, log);
			LOGE("maquette shader link: %s", log);
		}
	}
	sc.mMvp = glGetUniformLocation(sc.maqProgram, "uMvp");
	sc.mGeo = glGetUniformLocation(sc.maqProgram, "uGeo");
	sc.mPx = glGetUniformLocation(sc.maqProgram, "uPx");
	sc.mA = glGetUniformLocation(sc.maqProgram, "uA");
	sc.mPal = glGetUniformLocation(sc.maqProgram, "uPal");
	sc.mHeroBox = glGetUniformLocation(sc.maqProgram, "uHeroBox");
	sc.mHeroY = glGetUniformLocation(sc.maqProgram, "uHeroY");
	sc.mHero = glGetUniformLocation(sc.maqProgram, "uHero");
	sc.mHeroP = glGetUniformLocation(sc.maqProgram, "uHeroP");
	sc.mHeroR = glGetUniformLocation(sc.maqProgram, "uHeroR");
	sc.mPress = glGetUniformLocation(sc.maqProgram, "uPress");
	sc.mCutBox = glGetUniformLocation(sc.maqProgram, "uCutBox[0]");
	sc.mCutInfo = glGetUniformLocation(sc.maqProgram, "uCutInfo[0]");
	sc.mOrigin = glGetUniformLocation(sc.maqProgram, "uOrigin");
	sc.mFold = glGetUniformLocation(sc.maqProgram, "uFold[0]");
	sc.mHead = glGetUniformLocation(sc.maqProgram, "uHead");

	sc.rimProgram = glCreateProgram();
	glAttachShader(sc.rimProgram, Compile(GL_VERTEX_SHADER, RimVertexShader));
	glAttachShader(sc.rimProgram, Compile(GL_FRAGMENT_SHADER, RimFragmentShader));
	glLinkProgram(sc.rimProgram);
	{
		GLint ok = 0;
		glGetProgramiv(sc.rimProgram, GL_LINK_STATUS, &ok);
		if (!ok) {
			char log[512] = {};
			glGetProgramInfoLog(sc.rimProgram, sizeof(log), nullptr, log);
			LOGE("rim shader link: %s", log);
		}
	}
	sc.rMvp = glGetUniformLocation(sc.rimProgram, "uMvp");
	sc.rA = glGetUniformLocation(sc.rimProgram, "uA");
	sc.rB = glGetUniformLocation(sc.rimProgram, "uB");
	sc.rTopM = glGetUniformLocation(sc.rimProgram, "uTopM");
	sc.rGeo = glGetUniformLocation(sc.rimProgram, "uGeo");
	sc.rPx = glGetUniformLocation(sc.rimProgram, "uPx");
	sc.rOrigin = glGetUniformLocation(sc.rimProgram, "uOrigin");
	sc.rTop = glGetUniformLocation(sc.rimProgram, "uTop");
	sc.rRes = glGetUniformLocation(sc.rimProgram, "uRes");
	sc.rLight = glGetUniformLocation(sc.rimProgram, "uLight");
	sc.rDark = glGetUniformLocation(sc.rimProgram, "uDark");
	sc.dunProgram = glCreateProgram();
	glAttachShader(sc.dunProgram, Compile(GL_VERTEX_SHADER, DungeonVertexShader));
	glAttachShader(sc.dunProgram, Compile(GL_FRAGMENT_SHADER, DungeonFragmentShader));
	glLinkProgram(sc.dunProgram);
	{
		GLint ok = 0;
		glGetProgramiv(sc.dunProgram, GL_LINK_STATUS, &ok);
		if (!ok) {
			char log[512] = {};
			glGetProgramInfoLog(sc.dunProgram, sizeof(log), nullptr, log);
			LOGE("dungeon shader link: %s", log);
		}
	}
	sc.dMvp = glGetUniformLocation(sc.dunProgram, "uMvp");
	sc.dGeo = glGetUniformLocation(sc.dunProgram, "uGeo");
	sc.dPx = glGetUniformLocation(sc.dunProgram, "uPx");
	sc.dOrigin = glGetUniformLocation(sc.dunProgram, "uOrigin");
	sc.dA = glGetUniformLocation(sc.dunProgram, "uA");
	sc.dPal = glGetUniformLocation(sc.dunProgram, "uPal");
	sc.dLight = glGetUniformLocation(sc.dunProgram, "uLight");
	sc.dTable = glGetUniformLocation(sc.dunProgram, "uTable");
	sc.dHead = glGetUniformLocation(sc.dunProgram, "uHead");
	sc.dHeroP = glGetUniformLocation(sc.dunProgram, "uHeroP");
	sc.dHeroR = glGetUniformLocation(sc.dunProgram, "uHeroR");
	sc.dHero = glGetUniformLocation(sc.dunProgram, "uHero");
	{
		static const float rimQuad[] = { 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1 };
		glGenVertexArrays(1, &sc.rimVao);
		glGenBuffers(1, &sc.rimVbo);
		glBindVertexArray(sc.rimVao);
		glBindBuffer(GL_ARRAY_BUFFER, sc.rimVbo);
		glBufferData(GL_ARRAY_BUFFER, sizeof(rimQuad), rimQuad, GL_STATIC_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
		glBindVertexArray(0);
	}
	static const float quad[] = {
		-0.5f, -0.5f, 0.0f, 1.0f, 0.5f, -0.5f, 1.0f, 1.0f, 0.5f, 0.5f, 1.0f, 0.0f,
		-0.5f, -0.5f, 0.0f, 1.0f, 0.5f, 0.5f, 1.0f, 0.0f, -0.5f, 0.5f, 0.0f, 0.0f,
	};
	glGenVertexArrays(1, &sc.quadVao);
	glBindVertexArray(sc.quadVao);
	glGenBuffers(1, &sc.quadVbo);
	glBindBuffer(GL_ARRAY_BUFFER, sc.quadVbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, nullptr);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<void *>(8));
	glBindVertexArray(0);

	// Unit cube centred at origin: position, ambient shade, normal.
	static const float faces[6][4][3] = {
		{ { -.5f, -.5f, .5f }, { .5f, -.5f, .5f }, { .5f, .5f, .5f }, { -.5f, .5f, .5f } },
		{ { .5f, -.5f, -.5f }, { -.5f, -.5f, -.5f }, { -.5f, .5f, -.5f }, { .5f, .5f, -.5f } },
		{ { -.5f, .5f, .5f }, { .5f, .5f, .5f }, { .5f, .5f, -.5f }, { -.5f, .5f, -.5f } },
		{ { -.5f, -.5f, -.5f }, { .5f, -.5f, -.5f }, { .5f, -.5f, .5f }, { -.5f, -.5f, .5f } },
		{ { .5f, -.5f, .5f }, { .5f, -.5f, -.5f }, { .5f, .5f, -.5f }, { .5f, .5f, .5f } },
		{ { -.5f, -.5f, -.5f }, { -.5f, -.5f, .5f }, { -.5f, .5f, .5f }, { -.5f, .5f, -.5f } },
	};
	static const float normals[6][3] = { { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0 }, { 0, -1, 0 }, { 1, 0, 0 }, { -1, 0, 0 } };
	static const float shades[6] = { 1.0f, 0.9f, 1.0f, 0.7f, 0.95f, 0.85f };
	std::vector<float> verts;
	for (int f = 0; f < 6; f++) {
		const int idx[6] = { 0, 1, 2, 0, 2, 3 };
		for (int i : idx)
			verts.insert(verts.end(), { faces[f][i][0], faces[f][i][1], faces[f][i][2], shades[f], normals[f][0], normals[f][1], normals[f][2] });
	}
	glGenVertexArrays(1, &sc.cubeVao);
	glBindVertexArray(sc.cubeVao);
	glGenBuffers(1, &sc.cubeVbo);
	glBindBuffer(GL_ARRAY_BUFFER, sc.cubeVbo);
	glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 28, nullptr);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(12));
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(16));
	glBindVertexArray(0);

	// Smooth meshes for the hands: position, shade, normal (same layout as the cube).
	{
		constexpr int Seg = 20, Rings = 14;
		constexpr float Pi = 3.14159265f;
		std::vector<float> mesh[3];
		auto push = [](std::vector<float> &v, float x, float y, float z, float nx, float ny, float nz) {
			v.insert(v.end(), { x, y, z, 0.8f + 0.2f * ny, nx, ny, nz });
		};
		for (int r = 0; r < Rings; r++) {
			for (int k = 0; k < Seg; k++) {
				float p[4][3];
				const int rr[4] = { r, r + 1, r + 1, r }, kk[4] = { k, k, k + 1, k + 1 };
				for (int c = 0; c < 4; c++) {
					const float th = Pi * rr[c] / Rings, ph = 2 * Pi * kk[c] / Seg;
					p[c][0] = std::sin(th) * std::cos(ph);
					p[c][1] = std::sin(th) * std::sin(ph);
					p[c][2] = std::cos(th);
				}
				const int idx[6] = { 0, 1, 2, 0, 2, 3 };
				for (int i : idx)
					push(mesh[0], p[i][0] * 0.5f, p[i][1] * 0.5f, p[i][2] * 0.5f, p[i][0], p[i][1], p[i][2]);
			}
		}
		for (int k = 0; k < Seg; k++) {
			const float a0 = 2 * Pi * k / Seg, a1 = 2 * Pi * (k + 1) / Seg;
			const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
			// Cone: base radius 0.5 at z = +0.5, apex at z = -0.5.
			const float nz = 0.447f, nr = 0.894f;
			push(mesh[1], c0 * 0.5f, s0 * 0.5f, 0.5f, c0 * nr, s0 * nr, -nz);
			push(mesh[1], 0, 0, -0.5f, std::cos((a0 + a1) / 2) * nr, std::sin((a0 + a1) / 2) * nr, -nz);
			push(mesh[1], c1 * 0.5f, s1 * 0.5f, 0.5f, c1 * nr, s1 * nr, -nz);
			push(mesh[1], c0 * 0.5f, s0 * 0.5f, 0.5f, 0, 0, 1);
			push(mesh[1], c1 * 0.5f, s1 * 0.5f, 0.5f, 0, 0, 1);
			push(mesh[1], 0, 0, 0.5f, 0, 0, 1);
			// Cylinder: radius 0.5, z from -0.5 to +0.5, with caps.
			push(mesh[2], c0 * 0.5f, s0 * 0.5f, -0.5f, c0, s0, 0);
			push(mesh[2], c1 * 0.5f, s1 * 0.5f, -0.5f, c1, s1, 0);
			push(mesh[2], c1 * 0.5f, s1 * 0.5f, 0.5f, c1, s1, 0);
			push(mesh[2], c0 * 0.5f, s0 * 0.5f, -0.5f, c0, s0, 0);
			push(mesh[2], c1 * 0.5f, s1 * 0.5f, 0.5f, c1, s1, 0);
			push(mesh[2], c0 * 0.5f, s0 * 0.5f, 0.5f, c0, s0, 0);
			for (float z : { -0.5f, 0.5f }) {
				push(mesh[2], 0, 0, z, 0, 0, z * 2);
				push(mesh[2], c0 * 0.5f, s0 * 0.5f, z, 0, 0, z * 2);
				push(mesh[2], c1 * 0.5f, s1 * 0.5f, z, 0, 0, z * 2);
			}
		}
		for (int m = 0; m < 3; m++) {
			glGenVertexArrays(1, &sc.meshVao[m]);
			glBindVertexArray(sc.meshVao[m]);
			glGenBuffers(1, &sc.meshVbo[m]);
			glBindBuffer(GL_ARRAY_BUFFER, sc.meshVbo[m]);
			glBufferData(GL_ARRAY_BUFFER, mesh[m].size() * sizeof(float), mesh[m].data(), GL_STATIC_DRAW);
			glEnableVertexAttribArray(0);
			glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 28, nullptr);
			glEnableVertexAttribArray(1);
			glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(12));
			glEnableVertexAttribArray(2);
			glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(16));
			sc.meshCount[m] = static_cast<int>(mesh[m].size() / 7);
		}
		glBindVertexArray(0);
	}

	glGenFramebuffers(1, &sc.fbo);
	glGenRenderbuffers(1, &sc.depth);
	const char *ext = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
	if (ext != nullptr && std::strstr(ext, "GL_EXT_multisampled_render_to_texture") != nullptr) {
		sc.fbTexMs = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC>(eglGetProcAddress("glFramebufferTexture2DMultisampleEXT"));
		sc.rbStorageMs = reinterpret_cast<PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC>(eglGetProcAddress("glRenderbufferStorageMultisampleEXT"));
		if (sc.fbTexMs == nullptr || sc.rbStorageMs == nullptr) {
			sc.fbTexMs = nullptr;
			sc.rbStorageMs = nullptr;
		}
	}
}

void EnsureDepth(Scene &sc, int w, int h)
{
	if (sc.depthW == w && sc.depthH == h)
		return;
	glBindRenderbuffer(GL_RENDERBUFFER, sc.depth);
	if (sc.rbStorageMs != nullptr)
		sc.rbStorageMs(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, w, h);
	else
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
	glBindRenderbuffer(GL_RENDERBUFFER, 0);
	sc.depthW = w;
	sc.depthH = h;
}

void DrawBox(const Scene &sc, const Mat4 &model, int material, float r, float g, float b)
{
	const Mat4 mvp = Mul(sc.viewProj, model);
	glUniformMatrix4fv(sc.uMvp, 1, GL_FALSE, mvp.m);
	glUniformMatrix4fv(sc.uModel, 1, GL_FALSE, model.m);
	glUniform4f(sc.uColor, r, g, b, 1.0f);
	glUniform1i(sc.uMat, material);
	glBindVertexArray(sc.cubeVao);
	glDrawArrays(GL_TRIANGLES, 0, 36);
}

Mat4 RotY(float a)
{
	Mat4 r = Identity();
	r.m[0] = std::cos(a);
	r.m[2] = -std::sin(a);
	r.m[8] = std::sin(a);
	r.m[10] = std::cos(a);
	return r;
}

Mat4 RotX(float a)
{
	Mat4 r = Identity();
	r.m[5] = std::cos(a);
	r.m[6] = std::sin(a);
	r.m[9] = -std::sin(a);
	r.m[10] = std::cos(a);
	return r;
}

Mat4 RotZ(float a)
{
	Mat4 r = Identity();
	r.m[0] = std::cos(a);
	r.m[1] = std::sin(a);
	r.m[4] = -std::sin(a);
	r.m[5] = std::cos(a);
	return r;
}

Mat4 Translate(Vec3 t) { return TranslateScale(t, { 1, 1, 1 }); }
Mat4 Scale(Vec3 s) { return TranslateScale({ 0, 0, 0 }, s); }

/** Screen frame: eye pivot at (0, height, 0) turned by yaw, then pitch. */
Mat4 ScreenFrame(const ScreenParams &sp)
{
	return Mul(Translate({ 0, sp.height, 0 }), Mul(RotY(sp.yaw), RotX(sp.pitch)));
}

XrQuaternionf QuatMul(const XrQuaternionf &a, const XrQuaternionf &b)
{
	return {
		a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
		a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
		a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
	};
}

/** Pose of a point given in screen-frame coordinates (orientation = frame). */
XrPosef ScreenFramePose(const ScreenParams &sp, Vec3 local)
{
	const XrQuaternionf qy { 0, std::sin(sp.yaw * 0.5f), 0, std::cos(sp.yaw * 0.5f) };
	const XrQuaternionf qx { std::sin(sp.pitch * 0.5f), 0, 0, std::cos(sp.pitch * 0.5f) };
	XrPosef p;
	p.orientation = QuatMul(qy, qx);
	const Vec3 w = Rotate(p.orientation, local);
	p.position = { w.x, w.y + sp.height, w.z };
	return p;
}

Vec3 gDeskCandle { 0, 0, 0 };
bool gDeskCandleOn = false;

struct Candle {
	Vec3 base; // floor position of the candelabrum
	float phase;
};

const Candle Candles[] = {
	{ { -2.35f, FloorY, -1.55f }, 0.0f },
	{ { 2.35f, FloorY, -1.55f }, 1.7f },
	{ { -2.1f, FloorY, 2.0f }, 3.1f },
	{ { 2.1f, FloorY, 2.0f }, 4.4f },
};

/** Wall sconces on two pillars, plus the four candelabra = 6 lights. */
const Vec3 Sconces[] = { { -4.84f, FloorY + 2.2f, 0.0f }, { 4.84f, FloorY + 2.2f, 0.0f } };

void SetLights(const Scene &sc, float t)
{
	float lights[24];
	for (int i = 0; i < 4; i++) {
		const Candle &c = Candles[i];
		const float flicker = 0.82f + 0.12f * std::sin(t * 7.3f + c.phase) + 0.06f * std::sin(t * 23.1f + c.phase * 2.0f);
		lights[i * 4 + 0] = c.base.x;
		lights[i * 4 + 1] = c.base.y + 1.42f;
		lights[i * 4 + 2] = c.base.z;
		lights[i * 4 + 3] = 2.2f * flicker;
	}
	for (int i = 0; i < 2; i++) {
		const float flicker = 0.8f + 0.15f * std::sin(t * 5.1f + i * 2.3f) + 0.05f * std::sin(t * 19.0f + i);
		lights[16 + i * 4 + 0] = Sconces[i].x * 0.92f;
		lights[16 + i * 4 + 1] = Sconces[i].y + 0.3f;
		lights[16 + i * 4 + 2] = Sconces[i].z;
		lights[16 + i * 4 + 3] = 1.6f * flicker;
	}
	if (gDeskCandleOn) {
		const float flicker = 0.85f + 0.1f * std::sin(t * 8.1f) + 0.05f * std::sin(t * 21.0f);
		lights[20] = gDeskCandle.x;
		lights[21] = gDeskCandle.y;
		lights[22] = gDeskCandle.z;
		lights[23] = 0.5f * flicker;
	}
	glUniform4fv(sc.uLights, 6, lights);
	glUniform1f(sc.uTime, t);
	glUniform1f(sc.uFog, 0.21f);
	glUniform3f(sc.uAmbient, 0.010f, 0.008f, 0.012f);
}

void DrawRoom(const Scene &sc, float t)
{
	// Floor, ceiling.
	DrawBox(sc, TranslateScale({ 0, FloorY - 0.05f, 0 }, { 16, 0.1f, 16 }), MatFloor, 0.30f, 0.27f, 0.24f);
	DrawBox(sc, TranslateScale({ 0, FloorY + 5.6f, 0 }, { 16, 0.2f, 16 }), MatStone, 0.12f, 0.10f, 0.09f);

	// Ring of pillars with walls between them.
	constexpr int Pillars = 10;
	constexpr float PillarRadius = 5.2f;
	for (int i = 0; i < Pillars; i++) {
		const float a = (i + 0.5f) * 6.2831853f / Pillars;
		const Vec3 p { PillarRadius * std::sin(a), FloorY, -PillarRadius * std::cos(a) };
		const Mat4 at = Mul(Translate(p), RotY(-a));
		DrawBox(sc, Mul(at, TranslateScale({ 0, 2.8f, 0 }, { 0.62f, 5.6f, 0.62f })), MatStone, 0.36f, 0.32f, 0.28f);
		DrawBox(sc, Mul(at, TranslateScale({ 0, 0.15f, 0 }, { 0.9f, 0.3f, 0.9f })), MatStone, 0.30f, 0.27f, 0.24f);
		DrawBox(sc, Mul(at, TranslateScale({ 0, 5.35f, 0 }, { 0.85f, 0.3f, 0.85f })), MatStone, 0.30f, 0.27f, 0.24f);
		// Wall segment behind the gap to the next pillar.
		const float b = (i + 1.0f) * 6.2831853f / Pillars;
		const float wr = PillarRadius + 0.9f;
		const float chord = 2.0f * wr * std::sin(3.14159265f / Pillars) + 0.1f;
		const Vec3 wp { wr * std::sin(b), FloorY, -wr * std::cos(b) };
		DrawBox(sc, Mul(Mul(Translate(wp), RotY(-b)), TranslateScale({ 0, 2.8f, 0 }, { chord, 5.6f, 0.4f })), MatStone, 0.22f, 0.19f, 0.17f);
	}

	// Candelabra: iron stand, dish, three candles with flames.
	for (const Candle &c : Candles) {
		const Mat4 at = Translate(c.base);
		DrawBox(sc, Mul(at, TranslateScale({ 0, 0.02f, 0 }, { 0.34f, 0.04f, 0.34f })), MatMetal, 0.10f, 0.08f, 0.06f);
		DrawBox(sc, Mul(at, TranslateScale({ 0, 0.62f, 0 }, { 0.045f, 1.2f, 0.045f })), MatMetal, 0.12f, 0.09f, 0.06f);
		DrawBox(sc, Mul(at, TranslateScale({ 0, 1.23f, 0 }, { 0.36f, 0.03f, 0.08f })), MatMetal, 0.14f, 0.10f, 0.06f);
		for (int k = -1; k <= 1; k++) {
			const float h = k == 0 ? 0.16f : 0.11f;
			DrawBox(sc, Mul(at, TranslateScale({ k * 0.14f, 1.245f + h / 2, 0 }, { 0.045f, h, 0.045f })), MatPlain, 0.36f, 0.30f, 0.20f);
			const float flick = 1.0f + 0.25f * std::sin(t * 13.0f + c.phase + k * 1.3f);
			DrawBox(sc, Mul(at, Mul(TranslateScale({ k * 0.14f, 1.245f + h + 0.03f * flick, 0 }, { 1, 1, 1 }), Mul(RotY(0.785f), Scale({ 0.034f, 0.085f * flick, 0.034f })))), MatFlame, 1.0f, 0.42f, 0.07f);
		}
	}

	// Wall sconces with a torch flame.
	for (const Vec3 &s : Sconces) {
		const float a = std::atan2(s.x, -s.z);
		const Mat4 at = Mul(Translate(s), RotY(-a));
		DrawBox(sc, Mul(at, TranslateScale({ 0, 0, 0.15f }, { 0.12f, 0.35f, 0.12f })), MatMetal, 0.12f, 0.09f, 0.06f);
		const float flick = 1.0f + 0.2f * std::sin(t * 11.0f + s.x);
		DrawBox(sc, Mul(at, Mul(Translate({ 0, 0.25f, 0.1f }), Mul(RotY(0.785f), Scale({ 0.10f, 0.22f * flick, 0.10f })))), MatFlame, 1.0f, 0.38f, 0.05f);
	}
}


/** A beige 90s PC on a wooden desk; the game shows on its CRT. */
void DrawRetroPC(const Scene &sc, const ScreenParams &sp, float aspect, float t)
{
	const float W = sp.width;
	const float h = W / aspect;
	const float k = W / 0.30f; // everything scales with the screen
	const Mat4 F = Mul(ScreenFrame(sp), Mul(Translate({ 0, 0, -sp.distance }), Scale({ k, k, k })));
	const float w0 = 0.30f, h0 = h / k; // screen size in model units
	auto box = [&](Vec3 c, Vec3 size, int mat, float r, float g, float b) {
		DrawBox(sc, Mul(F, TranslateScale(c, size)), mat, r, g, b);
	};
	const float beige[3] = { 0.55f, 0.50f, 0.40f };
	const float beigeDark[3] = { 0.42f, 0.38f, 0.30f };

	// Black glass border, then the beige bezel (thicker at the bottom).
	const float g = 0.010f, side = 0.040f, top = 0.035f, bottom = 0.060f;
	box({ 0, h0 / 2 + g / 2, -0.004f }, { w0 + 2 * g, g, 0.01f }, MatPlain, 0.02f, 0.02f, 0.02f);
	box({ 0, -h0 / 2 - g / 2, -0.004f }, { w0 + 2 * g, g, 0.01f }, MatPlain, 0.02f, 0.02f, 0.02f);
	box({ -w0 / 2 - g / 2, 0, -0.004f }, { g, h0, 0.01f }, MatPlain, 0.02f, 0.02f, 0.02f);
	box({ w0 / 2 + g / 2, 0, -0.004f }, { g, h0, 0.01f }, MatPlain, 0.02f, 0.02f, 0.02f);
	const float outerW = w0 + 2 * g + 2 * side;
	const float yTop = h0 / 2 + g, yBottom = -h0 / 2 - g;
	box({ 0, yTop + top / 2, -0.012f }, { outerW, top, 0.035f }, MatPlastic, beige[0], beige[1], beige[2]);
	box({ 0, yBottom - bottom / 2, -0.012f }, { outerW, bottom, 0.035f }, MatPlastic, beige[0], beige[1], beige[2]);
	box({ -(w0 / 2 + g + side / 2), 0, -0.012f }, { side, yTop - yBottom, 0.035f }, MatPlastic, beige[0], beige[1], beige[2]);
	box({ w0 / 2 + g + side / 2, 0, -0.012f }, { side, yTop - yBottom, 0.035f }, MatPlastic, beige[0], beige[1], beige[2]);
	// Controls on the lower bezel: power button, LED, badge.
	const float yb = yBottom - bottom / 2;
	box({ w0 / 2 - 0.02f, yb, 0.007f }, { 0.022f, 0.016f, 0.008f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]);
	box({ w0 / 2 - 0.055f, yb, 0.006f }, { 0.006f, 0.006f, 0.004f }, MatFlame, 0.05f, 0.9f, 0.1f);
	box({ -w0 / 2 + 0.04f, yb, 0.006f }, { 0.05f, 0.012f, 0.003f }, MatMetal, 0.35f, 0.33f, 0.30f);
	// Tube housing behind the bezel.
	const float outerH = yTop + top - (yBottom - bottom);
	const float yMid = (yTop + top + yBottom - bottom) / 2;
	box({ 0, yMid, -0.03f - 0.14f }, { outerW * 0.96f, outerH * 0.96f, 0.28f }, MatPlastic, beige[0] * 0.95f, beige[1] * 0.95f, beige[2] * 0.95f);
	box({ 0, yMid - 0.01f, -0.31f - 0.07f }, { outerW * 0.62f, outerH * 0.62f, 0.14f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]);
	for (int i = 0; i < 6; i++) // vent slots on top
		box({ -0.08f + i * 0.032f, yTop + top + 0.001f, -0.20f }, { 0.018f, 0.002f, 0.12f }, MatPlain, 0.08f, 0.07f, 0.06f);
	// Swivel stand.
	const float yMonBottom = yBottom - bottom;
	box({ 0, yMonBottom - 0.015f, -0.15f }, { 0.12f, 0.03f, 0.12f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]);
	box({ 0, yMonBottom - 0.035f, -0.15f }, { 0.24f, 0.012f, 0.22f }, MatPlastic, beige[0], beige[1], beige[2]);

	// Desk.
	const float deskTop = yMonBottom - 0.041f;
	box({ 0.05f, deskTop - 0.015f, 0.02f }, { 1.25f, 0.03f, 0.70f }, MatWood, 0.32f, 0.17f, 0.08f);
	const float deskWorldY = sp.height + deskTop * k;
	const float legLen = (deskWorldY - FloorY) / k - 0.03f;
	if (legLen > 0.05f) {
		for (int sx = -1; sx <= 1; sx += 2)
			for (int sz = -1; sz <= 1; sz += 2)
				box({ 0.05f + sx * 0.58f, deskTop - 0.03f - legLen / 2, 0.02f + sz * 0.31f }, { 0.05f, legLen, 0.05f }, MatWood, 0.22f, 0.11f, 0.05f);
	}

	// Keyboard with key rows.
	const Vec3 kb { -0.02f, deskTop + 0.012f, 0.30f };
	box(kb, { 0.46f, 0.024f, 0.16f }, MatPlastic, beige[0], beige[1], beige[2]);
	for (int row = 0; row < 5; row++) {
		for (int col = 0; col < 15; col++) {
			const float kx = kb.x - 0.20f + col * 0.0275f;
			const float kz = kb.z - 0.055f + row * 0.0275f;
			box({ kx, kb.y + 0.016f, kz }, { 0.022f, 0.01f, 0.022f }, MatPlastic, beigeDark[0] * 1.1f, beigeDark[1] * 1.1f, beigeDark[2] * 1.1f);
		}
	}
	box({ kb.x - 0.02f, kb.y + 0.016f, kb.z + 0.0825f }, { 0.16f, 0.01f, 0.022f }, MatPlastic, beigeDark[0] * 1.1f, beigeDark[1] * 1.1f, beigeDark[2] * 1.1f);
	// Mouse and a floppy disk.
	box({ 0.31f, deskTop + 0.014f, 0.30f }, { 0.06f, 0.028f, 0.10f }, MatPlastic, beige[0], beige[1], beige[2]);
	box({ 0.31f, deskTop + 0.029f, 0.27f }, { 0.004f, 0.003f, 0.04f }, MatPlain, 0.1f, 0.1f, 0.1f);
	DrawBox(sc, Mul(F, Mul(Translate({ -0.40f, deskTop + 0.002f, 0.22f }), Mul(RotY(0.35f), Scale({ 0.09f, 0.004f, 0.094f })))), MatPlain, 0.03f, 0.04f, 0.12f);
	DrawBox(sc, Mul(F, Mul(Translate({ -0.40f, deskTop + 0.0045f, 0.22f }), Mul(RotY(0.35f), Mul(Translate({ 0, 0, -0.03f }), Scale({ 0.05f, 0.002f, 0.03f }))))), MatMetal, 0.45f, 0.45f, 0.45f);

	// Tower case on the right.
	const Vec3 tw { 0.50f, deskTop + 0.21f, -0.10f };
	box(tw, { 0.18f, 0.40f, 0.42f }, MatPlastic, beige[0], beige[1], beige[2]);
	const float fz = tw.z + 0.211f;
	box({ tw.x, tw.y + 0.14f, fz }, { 0.15f, 0.042f, 0.004f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]); // CD-ROM
	box({ tw.x, tw.y + 0.14f, fz + 0.002f }, { 0.10f, 0.004f, 0.003f }, MatPlain, 0.05f, 0.05f, 0.05f);
	box({ tw.x, tw.y + 0.085f, fz }, { 0.15f, 0.042f, 0.004f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]);
	box({ tw.x - 0.02f, tw.y + 0.03f, fz }, { 0.10f, 0.028f, 0.004f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]); // floppy
	box({ tw.x - 0.02f, tw.y + 0.03f, fz + 0.002f }, { 0.07f, 0.003f, 0.003f }, MatPlain, 0.03f, 0.03f, 0.03f);
	box({ tw.x, tw.y - 0.12f, fz }, { 0.03f, 0.03f, 0.006f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]); // power
	box({ tw.x - 0.045f, tw.y - 0.07f, fz }, { 0.02f, 0.012f, 0.006f }, MatPlastic, beigeDark[0], beigeDark[1], beigeDark[2]); // turbo
	const float hdd = std::sin(t * 9.0f) * std::sin(t * 3.7f) > 0.3f ? 1.0f : 0.15f;
	box({ tw.x + 0.04f, tw.y - 0.07f, fz }, { 0.008f, 0.008f, 0.004f }, MatFlame, 0.05f, 0.9f, 0.1f);
	box({ tw.x + 0.06f, tw.y - 0.07f, fz }, { 0.008f, 0.008f, 0.004f }, MatFlame, 0.9f * hdd, 0.5f * hdd, 0.05f * hdd);

	// A candle on the desk (it is still Tristram).
	const Vec3 cp { -0.52f, deskTop, -0.05f };
	box({ cp.x, cp.y + 0.006f, cp.z }, { 0.09f, 0.012f, 0.09f }, MatMetal, 0.25f, 0.17f, 0.07f);
	box({ cp.x, cp.y + 0.062f, cp.z }, { 0.035f, 0.10f, 0.035f }, MatPlain, 0.36f, 0.30f, 0.20f);
	const float flick = 1.0f + 0.25f * std::sin(t * 13.0f);
	DrawBox(sc, Mul(F, Mul(Translate({ cp.x, cp.y + 0.13f, cp.z }), Mul(RotY(0.785f), Scale({ 0.026f, 0.065f * flick, 0.026f })))), MatFlame, 1.0f, 0.42f, 0.07f);
}

/** World position of the desk candle flame (light source) in PC mode. */
Vec3 DeskCandleWorld(const ScreenParams &sp, float aspect)
{
	const float W = sp.width;
	const float h = W / aspect;
	const float k = W / 0.30f;
	const float h0 = h / k;
	const float deskTop = -h0 / 2 - 0.010f - 0.060f - 0.041f;
	const Mat4 F = Mul(ScreenFrame(sp), Mul(Translate({ 0, 0, -sp.distance }), Scale({ k, k, k })));
	const Vec3 l { -0.52f, deskTop + 0.15f, -0.05f };
	return { F.m[0] * l.x + F.m[4] * l.y + F.m[8] * l.z + F.m[12], F.m[1] * l.x + F.m[5] * l.y + F.m[9] * l.z + F.m[13], F.m[2] * l.x + F.m[6] * l.y + F.m[10] * l.z + F.m[14] };
}

/** Gothic iron frame that follows the curved screen. */
void DrawScreenFrame(const Scene &sc, const ScreenParams &sp, float aspect)
{
	const float D = sp.distance;
	const float R = D * sp.curve;
	const float theta = sp.width / R;
	const float h = sp.width / aspect;
	const Mat4 F = Mul(ScreenFrame(sp), Translate({ 0, 0, R - D })); // cylinder centre
	constexpr float Thick = 0.09f;
	constexpr float Depth = 0.07f;
	const float rr = R + 0.012f;

	const int segments = std::max(6, static_cast<int>(theta / 0.05f));
	const float step = theta / segments;
	const float chord = 2.0f * rr * std::sin(step * 0.5f) * 1.04f;
	for (int i = 0; i < segments; i++) {
		const float phi = -theta / 2 + (i + 0.5f) * step;
		const Mat4 at = Mul(F, Mul(Translate({ rr * std::sin(phi), 0, -rr * std::cos(phi) }), RotY(-phi)));
		for (int side = -1; side <= 1; side += 2) {
			const float y = side * (h / 2 + Thick / 2);
			DrawBox(sc, Mul(at, TranslateScale({ 0, y, 0 }, { chord, Thick, Depth })), MatMetal, 0.08f, 0.065f, 0.05f);
			// Bronze trim along the inner edge.
			DrawBox(sc, Mul(at, TranslateScale({ 0, side * (h / 2 + 0.012f), -0.02f }, { chord, 0.022f, Depth * 0.6f })), MatMetal, 0.42f, 0.27f, 0.10f);
		}
	}
	const float halfEdge = theta / 2 + Thick / (2 * rr);
	for (int side = -1; side <= 1; side += 2) {
		const float phi = side * halfEdge;
		const Mat4 at = Mul(F, Mul(Translate({ rr * std::sin(phi), 0, -rr * std::cos(phi) }), RotY(-phi)));
		DrawBox(sc, Mul(at, Scale({ Thick, h + 2 * Thick, Depth })), MatMetal, 0.08f, 0.065f, 0.05f);
		DrawBox(sc, Mul(at, TranslateScale({ -side * (Thick / 2 - 0.011f), 0, -0.02f }, { 0.022f, h, Depth * 0.6f })), MatMetal, 0.42f, 0.27f, 0.10f);
		// Corner studs and spikes.
		for (int v = -1; v <= 1; v += 2) {
			const float y = v * (h / 2 + Thick / 2);
			DrawBox(sc, Mul(at, Mul(Translate({ 0, y, -0.03f }), Mul(RotZ(0.785f), Scale({ 0.13f, 0.13f, 0.09f })))), MatMetal, 0.45f, 0.29f, 0.11f);
			DrawBox(sc, Mul(at, Mul(Translate({ 0, y + v * 0.12f, 0 }), Mul(RotY(0.785f), Scale({ 0.035f, 0.16f, 0.035f })))), MatMetal, 0.10f, 0.08f, 0.06f);
		}
	}
	// Crest at the top centre and a small medallion at the bottom.
	const Mat4 top = Mul(F, Translate({ 0, 0, -rr }));
	DrawBox(sc, Mul(top, Mul(Translate({ 0, h / 2 + Thick + 0.06f, -0.01f }), Mul(RotZ(0.785f), Scale({ 0.16f, 0.16f, 0.06f })))), MatMetal, 0.45f, 0.29f, 0.11f);
	DrawBox(sc, Mul(top, Mul(Translate({ 0, h / 2 + Thick + 0.22f, 0 }), Mul(RotY(0.785f), Scale({ 0.03f, 0.22f, 0.03f })))), MatMetal, 0.10f, 0.08f, 0.06f);
	DrawBox(sc, Mul(top, Mul(Translate({ 0, h / 2 + Thick + 0.06f, -0.04f }), Mul(RotZ(0.785f), Scale({ 0.06f, 0.06f, 0.02f })))), MatFlame, 0.55f, 0.04f, 0.02f);
	DrawBox(sc, Mul(top, Mul(Translate({ 0, -(h / 2 + Thick / 2), -0.03f }), Mul(RotZ(0.785f), Scale({ 0.11f, 0.11f, 0.08f })))), MatMetal, 0.45f, 0.29f, 0.11f);
}


// ---------------------------------------------------------------------------
// Diorama: the dungeon as a printed board with paper standees
// ---------------------------------------------------------------------------
/** Distance from the aim pose to the tip of the stylus the right hand holds. */
constexpr float StylusTip = 0.125f;
// The demon hands around the controllers (v8 to v30); off since v31: the
// right controller shows only the stylus.
constexpr bool ShowDemonHands = false;

enum MeshId : int { MeshSphere = 0, MeshCone = 1, MeshCylinder = 2 };

enum HandMaterial : int { HandSkin = 0, HandClaw = 1, HandIron = 2, HandEmber = 3 };

/** One hand part: the cel-shaded mesh, then its ink outline (back faces pushed out). */
void DrawHandMesh(const Scene &sc, int mesh, const Mat4 &model, int material, float r, float g, float b)
{
	const Mat4 mvp = Mul(sc.viewProj, model);
	glUniformMatrix4fv(sc.hMvp, 1, GL_FALSE, mvp.m);
	glUniformMatrix4fv(sc.hModel, 1, GL_FALSE, model.m);
	glUniform4f(sc.hColor, r, g, b, 1.0f);
	glUniform1i(sc.hMat, material);
	glBindVertexArray(sc.meshVao[mesh]);
	glUniform1f(sc.hOutline, 0.0f);
	glDrawArrays(GL_TRIANGLES, 0, sc.meshCount[mesh]);
	if (material != HandEmber) {
		glCullFace(GL_FRONT);
		glUniform1f(sc.hOutline, 0.0012f);
		glDrawArrays(GL_TRIANGLES, 0, sc.meshCount[mesh]);
		glCullFace(GL_BACK);
	}
}

/** Unit mesh (centred, along Z) stretched from a to b, with the given width and height across. */
Mat4 Along(Vec3 a, Vec3 b, float w, float h)
{
	Vec3 z { b.x - a.x, b.y - a.y, b.z - a.z };
	const float len = std::sqrt(z.x * z.x + z.y * z.y + z.z * z.z);
	z = z * (1.0f / std::max(len, 1e-6f));
	Vec3 up = std::fabs(z.y) < 0.9f ? Vec3 { 0, 1, 0 } : Vec3 { 1, 0, 0 };
	Vec3 x { up.y * z.z - up.z * z.y, up.z * z.x - up.x * z.z, up.x * z.y - up.y * z.x };
	const float xl = std::sqrt(x.x * x.x + x.y * x.y + x.z * x.z);
	x = x * (1.0f / xl);
	const Vec3 y { z.y * x.z - z.z * x.y, z.z * x.x - z.x * x.z, z.x * x.y - z.y * x.x };
	Mat4 m = Identity();
	m.m[0] = x.x * w; m.m[1] = x.y * w; m.m[2] = x.z * w;
	m.m[4] = y.x * h; m.m[5] = y.y * h; m.m[6] = y.z * h;
	m.m[8] = z.x * len; m.m[9] = z.y * len; m.m[10] = z.z * len;
	m.m[12] = (a.x + b.x) * 0.5f; m.m[13] = (a.y + b.y) * 0.5f; m.m[14] = (a.z + b.z) * 0.5f;
	return m;
}

/**
 * A clawed, demon-red hand in the controller's aim space (-Z forward). The
 * right one holds a stylus along -Z; its tip (StylusTip ahead) touches menus.
 */
void DrawDemonHand(const Scene &sc, const Mat4 &aim, bool right, float tipGlow, Vec3 eye)
{
	glUseProgram(sc.handProgram);
	glUniformMatrix4fv(sc.hViewProj, 1, GL_FALSE, sc.viewProj.m);
	glUniform3f(sc.hEye, eye.x, eye.y, eye.z);
	glUniform1i(sc.hTex, 0);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, sc.handTex);
	glEnable(GL_CULL_FACE);
	const float sx = right ? 1.0f : -1.0f; // mirror for the left hand
	const float skinR = 0.42f, skinG = 0.075f, skinB = 0.05f;
	const float clawR = 0.07f, clawG = 0.045f, clawB = 0.035f;
	auto P = [&](float x, float y, float z) { return Vec3 { x * sx, y, z }; };
	auto blob = [&](Vec3 c, Vec3 size, int mat, float r, float g, float b) {
		DrawHandMesh(sc, MeshSphere, Mul(aim, TranslateScale(c, size)), mat, r, g, b);
	};
	auto bone = [&](Vec3 a, Vec3 b, float t, int mesh, int mat, float r, float g, float bl) {
		DrawHandMesh(sc, mesh, Mul(aim, Along(a, b, t, t)), mat, r, g, bl);
	};
	// A finger: segments through the given joints, rounded knuckles, a hooked claw.
	auto finger = [&](std::initializer_list<Vec3> joints, float thick) {
		const Vec3 *prev = nullptr;
		float t = thick;
		for (const Vec3 &j : joints) {
			if (prev != nullptr) {
				bone(*prev, j, t, MeshSphere, HandSkin, skinR, skinG, skinB);
				blob(j, { t * 0.8f, t * 0.8f, t * 0.8f }, HandSkin, skinR * 0.9f, skinG * 0.9f, skinB * 0.9f);
				t *= 0.85f;
			}
			prev = &j;
		}
		// Claw: continues the last segment and hooks down.
		const Vec3 *a = nullptr, *b = nullptr;
		for (const Vec3 &j : joints) {
			a = b;
			b = &j;
		}
		const Vec3 d { b->x - a->x, b->y - a->y, b->z - a->z };
		const float dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		const Vec3 u = d * (1.0f / dl);
		const Vec3 mid = *b + u * 0.012f + Vec3 { 0, -0.002f, 0 };
		const Vec3 tip = mid + u * 0.012f + Vec3 { 0, -0.008f, 0 };
		bone(*b, mid, t * 0.85f, MeshCylinder, HandClaw, clawR, clawG, clawB);
		blob(mid, { t * 0.8f, t * 0.8f, t * 0.8f }, HandClaw, clawR, clawG, clawB);
		bone(tip, mid, t * 0.85f, MeshCone, HandClaw, clawR, clawG, clawB);
	};
	// Cone meshes point their apex at -Z of Along(a, b): the apex is at a.
	if (!ShowDemonHands) {
		// Only the stylus, in the right controller.
		if (right) {
			bone(P(0, 0.0f, 0.05f), P(0, 0.0f, -0.098f), 0.009f, MeshCylinder, HandIron, 0.22f, 0.19f, 0.17f);
			bone(P(0, 0.0f, -0.07f), P(0, 0.0f, -0.078f), 0.012f, MeshCylinder, HandIron, 0.55f, 0.42f, 0.18f);
			bone(P(0, 0.0f, -StylusTip), P(0, 0.0f, -0.098f), 0.009f, MeshCone, HandEmber, 0.95f * tipGlow, 0.30f * tipGlow, 0.06f * tipGlow);
		}
		glBindVertexArray(0);
		glBindTexture(GL_TEXTURE_2D, 0);
		glUseProgram(sc.program);
		return;
	}
	// Forearm, wrist and palm.
	bone(P(0, -0.03f, 0.20f), P(0, -0.024f, 0.10f), 0.046f, MeshCylinder, HandSkin, skinR * 0.75f, skinG * 0.75f, skinB * 0.75f);
	blob(P(0, -0.022f, 0.10f), { 0.05f, 0.042f, 0.05f }, HandSkin, skinR * 0.8f, skinG * 0.8f, skinB * 0.8f);
	blob(P(0, -0.016f, 0.048f), { 0.064f, 0.034f, 0.085f }, HandSkin, skinR, skinG, skinB);
	// Horned knuckles.
	for (int i = 0; i < 4; i++) {
		const float x = -0.02f + 0.0135f * i;
		blob(P(x, -0.004f, 0.012f), { 0.016f, 0.015f, 0.016f }, HandSkin, skinR, skinG, skinB);
		bone(P(x, 0.016f, 0.026f), P(x, 0.004f, 0.014f), 0.006f, MeshCone, HandClaw, clawR * 1.6f, clawG * 1.6f, clawB * 1.6f);
	}
	// Spines along the back of the hand.
	bone(P(0.004f, 0.012f, 0.085f), P(0.004f, 0.0f, 0.06f), 0.008f, MeshCone, HandClaw, clawR * 1.4f, clawG * 1.4f, clawB * 1.4f);
	if (right) {
		// Stylus: dark iron shaft, a ring, a glowing ember point.
		bone(P(0, 0.0f, 0.05f), P(0, 0.0f, -0.098f), 0.009f, MeshCylinder, HandIron, 0.22f, 0.19f, 0.17f);
		bone(P(0, 0.0f, -0.07f), P(0, 0.0f, -0.078f), 0.012f, MeshCylinder, HandIron, 0.55f, 0.42f, 0.18f);
		bone(P(0, 0.0f, -StylusTip), P(0, 0.0f, -0.098f), 0.009f, MeshCone, HandEmber, 0.95f * tipGlow, 0.30f * tipGlow, 0.06f * tipGlow);
		// Index finger along the top of the stylus.
		finger({ P(0.006f, 0.0f, 0.012f), P(0.004f, 0.009f, -0.014f), P(0.002f, 0.009f, -0.036f), P(0.001f, 0.006f, -0.052f) }, 0.012f);
		// Thumb pressing from the side.
		finger({ P(-0.026f, -0.01f, 0.035f), P(-0.02f, -0.002f, 0.005f), P(-0.01f, 0.002f, -0.018f), P(-0.006f, 0.002f, -0.034f) }, 0.014f);
		// Three fingers curled under the stylus.
		for (int i = 0; i < 3; i++) {
			const float x = 0.016f - 0.0125f * i;
			finger({ P(x, -0.012f, 0.012f), P(x, -0.024f, -0.008f), P(x * 0.6f, -0.018f, -0.024f), P(x * 0.3f, -0.006f, -0.022f) }, 0.0115f - 0.001f * i);
		}
	} else {
		// Open claw, fingers half bent.
		for (int i = 0; i < 4; i++) {
			const float x = 0.021f - 0.0135f * i;
			finger({ P(x, -0.006f, 0.012f), P(x * 1.1f, -0.012f, -0.016f), P(x * 1.2f, -0.026f, -0.036f), P(x * 1.2f, -0.044f, -0.046f) }, 0.012f);
		}
		finger({ P(-0.03f, -0.012f, 0.04f), P(-0.042f, -0.012f, 0.014f), P(-0.048f, -0.018f, -0.008f), P(-0.046f, -0.028f, -0.022f) }, 0.014f);
	}
	glBindVertexArray(0);
	glBindTexture(GL_TEXTURE_2D, 0);
	glUseProgram(sc.program);
}

struct DioramaStandeeDraw {
	int kind;            // 0 billboard, 1 wall card on the NW edge, 2 on the NE edge
	float footX, footY;  // board pixels (wall: column bottom-left)
	int ax, ay, aw, ah;  // atlas rectangle
	float inX, inY;      // the foot / column bottom-left inside the rectangle
	int height;          // wall column height (pixels)
	int roofStart = 0;   // pixels above the base where the card leans back (0 = upright)
	int flags = 0;       // 1 = see-through (it would hide the hero)
	int roofShift = 0;   // town roofs: the lean starts at the front card of the same column
	int light = 0;       // wall cards: the game's light level of the tile (0 bright .. 15 dark)
	int lift = 0;        // billboards: height of the step it stands on (pixels)
};

struct DioramaTextures {
	GLuint board = 0;
	GLuint atlasA = 0, atlasB = 0;
	int atlasW = 2048, atlasH = 2048;
	GLuint palette = 0;
};

/** Town buildings on the GPU (3D models painted with the game's picture). */
struct DioramaTown {
	GLuint vao = 0, vbo = 0, ibo = 0;
	GLuint atlas = 0; // RG8: palette index, art mask
	GLuint top = 0;   // R16UI: buildings' top height (view px) over the map
	int topRes = 8;
	int indexCount = 0;
	int version = -1;
	std::vector<float> houses; // per house: footprint x0, row0, x1, row1 (map px), top height
	float originX = 0, originY = 0;
	bool active = false;
};

/** Dungeon pieces: the kit on the GPU and this frame's instances, grouped by triangle range. */
struct DioramaDungeon {
	struct Batch {
		int first, count; // vertices
		int from, instances;
	};
	GLuint vao = 0, vbo = 0, instanceVbo = 0;
	GLuint atlas = 0, top = 0, light = 0, table = 0;
	int version = -1;
	std::vector<Batch> batches;
	float originX = 0, originY = 0;
	bool active = false;
};

/** The player's hero this frame (board pixels). */
struct DioramaHero {
	bool valid = false;
	float box[4] = {};
	float footY = 0;
	float lift = 0; // standing on a 3D step this high (pixels)
};

struct BoardGeom {
	Mat4 board;  // board centre, y up, -z = far edge (top of the image)
	float W, D;  // metres
	float px;    // metres per game pixel
	int bw, bh;
	float spin = 0.0f; // the board turned about its centre (radians)
};

BoardGeom ComputeBoard(const ScreenParams &sp, int boardW, int boardH)
{
	BoardGeom g;
	g.board = Mul(Mul(ScreenFrame(sp), Translate({ 0, 0, -sp.distance })), RotY(sp.spin));
	g.spin = sp.spin;
	g.bw = std::max(1, boardW);
	g.bh = std::max(1, boardH);
	g.W = sp.width;
	g.px = g.W / g.bw;
	g.D = 2.0f * g.px * g.bh; // isometric 2:1 -> top-down
	return g;
}

Vec3 BoardLocalFromPixel(const BoardGeom &g, float x, float y)
{
	return { (x / g.bw - 0.5f) * g.W, 0.0f, (y / g.bh - 0.5f) * g.D };
}

Vec3 TransformPoint(const Mat4 &m, Vec3 p)
{
	return { m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12], m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13], m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14] };
}

Vec3 TransformDir(const Mat4 &m, Vec3 d)
{
	return { m.m[0] * d.x + m.m[4] * d.y + m.m[8] * d.z, m.m[1] * d.x + m.m[5] * d.y + m.m[9] * d.z, m.m[2] * d.x + m.m[6] * d.y + m.m[10] * d.z };
}

// Diorama: board-local metres from world (InvertRigid of the board); quads past the board's rim are cut.
Mat4 gClipInv = Identity();

void DrawTexQuad(const Scene &sc, const Mat4 &model, float u, float v, float uw, float vh, float shear, int kind)
{
	const Mat4 mvp = Mul(sc.viewProj, model);
	glUniformMatrix4fv(sc.tMvp, 1, GL_FALSE, mvp.m);
	const Mat4 local = Mul(gClipInv, model);
	glUniformMatrix4fv(sc.tLocal, 1, GL_FALSE, local.m);
	glUniform4f(sc.tRect, u, v, uw, vh);
	glUniform1f(sc.tShear, shear);
	glUniform1i(sc.tKind, kind);
	glBindVertexArray(sc.quadVao);
	glDrawArrays(GL_TRIANGLES, 0, 6);
}

/** Model matrix mapping the unit quad onto the parallelogram origin + s*sAxis + t*tAxis (s,t in 0..1). */
Mat4 QuadBasis(Vec3 origin, Vec3 sAxis, Vec3 tAxis)
{
	Vec3 n { sAxis.y * tAxis.z - sAxis.z * tAxis.y, sAxis.z * tAxis.x - sAxis.x * tAxis.z, sAxis.x * tAxis.y - sAxis.y * tAxis.x };
	const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
	if (len > 1e-6f)
		n = n * (1.0f / len);
	Mat4 m = Identity();
	m.m[0] = sAxis.x;
	m.m[1] = sAxis.y;
	m.m[2] = sAxis.z;
	m.m[4] = tAxis.x;
	m.m[5] = tAxis.y;
	m.m[6] = tAxis.z;
	m.m[8] = n.x;
	m.m[9] = n.y;
	m.m[10] = n.z;
	const Vec3 c = origin + sAxis * 0.5f + tAxis * 0.5f;
	m.m[12] = c.x;
	m.m[13] = c.y;
	m.m[14] = c.z;
	return m;
}

/**
 * Draws the board, its wooden tray, the town's buildings, the standees and
 * the wall cards. headWorld: the viewer.
 */
void DrawDiorama(const Scene &sc, const BoardGeom &g, const DioramaTextures &tex,
    const std::vector<DioramaStandeeDraw> &standees, Vec3 headWorld, float t, const DioramaTown &town, const DioramaHero &hero, const DioramaDungeon &dungeon)
{
	const Mat4 boardInv = InvertRigid(g.board);
	const Vec3 head = TransformPoint(boardInv, headWorld);
	const float k = g.W / 0.9f;
	// Seen from the front (the table turned less than ~17 degrees): the near rim
	// presses houses flat and units inside a building's ground stay in view.
	const bool frontView = std::abs(g.spin) < 0.3f;

	glUseProgram(sc.program);
	DrawBox(sc, Mul(g.board, TranslateScale({ 0, -0.011f, 0 }, { g.W + 0.05f * k, 0.02f, g.D + 0.05f * k })), MatWood, 0.30f, 0.16f, 0.07f);

	// The hero's middle and size in board-local metres (see-through mesh between it and the viewer).
	Vec3 heroP { 0, -100.0f, 0 };
	float heroR = 0.0f;
	if (hero.valid) {
		const float hgt = std::max(1.0f, hero.footY - hero.box[1]) * g.px;
		const Vec3 foot = BoardLocalFromPixel(g, (hero.box[0] + hero.box[2]) * 0.5f, hero.footY + hero.lift);
		heroP = { foot.x, hgt * 0.5f + hero.lift * g.px, foot.z };
		heroR = 0.42f * hgt;
	}

	glUseProgram(sc.texProgram);
	gClipInv = boardInv;
	glUniform2f(sc.tClip, g.W * 0.5f + 0.0001f, g.D * 0.5f + 0.0001f);
	glUniform3f(sc.tHead, head.x, head.y, head.z);
	glUniform3f(sc.tHeroP, heroP.x, heroP.y, heroP.z);
	glUniform1f(sc.tHeroR, heroR);
	glUniform1i(sc.tTex, 0);
	glUniform1i(sc.tTexA, 1);
	glUniform1i(sc.tTexB, 2);
	glUniform1i(sc.tPal, 3);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex.board);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, tex.atlasA);
	glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D, tex.atlasB);
	glActiveTexture(GL_TEXTURE3);
	glBindTexture(GL_TEXTURE_2D, tex.palette);
	glActiveTexture(GL_TEXTURE0);

	glUniform1f(sc.tCut, 2.0f);
	glUniform1f(sc.tDark, 0.0f);
	glUniform1f(sc.tAlpha, 1.0f);
	glUniform1f(sc.tFade, 1.0f);
	DrawTexQuad(sc, Mul(g.board, Mul(Translate({ 0, 0.001f, 0 }), Mul(RotX(-1.5707963f), Scale({ g.W, g.D, 1 })))), 0, 0, 1, 1, 0, 0);

	// Where a model runs past the rim it is cut there and an almost black wall
	// closes the cut.
	auto drawRim = [&](const Mat4 &mvp, GLuint top, int res, float originX, float originY, bool dark) {
		glUseProgram(sc.rimProgram);
		glUniformMatrix4fv(sc.rMvp, 1, GL_FALSE, mvp.m);
		glUniform4f(sc.rGeo, static_cast<float>(g.bw), static_cast<float>(g.bh), g.W, g.D);
		glUniform1f(sc.rPx, g.px);
		glUniform2f(sc.rOrigin, originX, originY);
		glUniform1i(sc.rTop, 4);
		glUniform1i(sc.rLight, 5);
		glUniform1i(sc.rDark, dark ? 1 : 0);
		glUniform1f(sc.rRes, static_cast<float>(res));
		glUniform1f(sc.rTopM, (dark ? 130.0f : 800.0f) * g.px);
		glActiveTexture(GL_TEXTURE4);
		glBindTexture(GL_TEXTURE_2D, top);
		glActiveTexture(GL_TEXTURE0);
		const float hw = g.W * 0.5f, hd = g.D * 0.5f;
		const float rim[4][4] = { { -hw, -hd, hw, -hd }, { hw, -hd, hw, hd }, { hw, hd, -hw, hd }, { -hw, hd, -hw, -hd } };
		glBindVertexArray(sc.rimVao);
		for (const auto &r : rim) {
			glUniform3f(sc.rA, r[0], 0.0f, r[1]);
			glUniform3f(sc.rB, r[2], 0.0f, r[3]);
			glDrawArrays(GL_TRIANGLES, 0, 6);
		}
		glBindVertexArray(0);
	};

	// Dungeon walls, pillars and rock.
	if (dungeon.active && !dungeon.batches.empty()) {
		const Mat4 mvp = Mul(sc.viewProj, g.board);
		glUseProgram(sc.dunProgram);
		glUniformMatrix4fv(sc.dMvp, 1, GL_FALSE, mvp.m);
		glUniform4f(sc.dGeo, static_cast<float>(g.bw), static_cast<float>(g.bh), g.W, g.D);
		glUniform1f(sc.dPx, g.px);
		glUniform2f(sc.dOrigin, dungeon.originX, dungeon.originY);
		glUniform1i(sc.dA, 1);
		glUniform1i(sc.dPal, 3);
		glUniform1i(sc.dLight, 5);
		glUniform1i(sc.dTable, 6);
		glUniform3f(sc.dHead, head.x, head.y, head.z);
		glUniform3f(sc.dHeroP, heroP.x, heroP.y, heroP.z);
		glUniform1f(sc.dHeroR, heroR);
		glUniform1i(sc.dHero, hero.valid ? 1 : 0);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, dungeon.atlas);
		glActiveTexture(GL_TEXTURE5);
		glBindTexture(GL_TEXTURE_2D, dungeon.light);
		glActiveTexture(GL_TEXTURE6);
		glBindTexture(GL_TEXTURE_2D, dungeon.table);
		glActiveTexture(GL_TEXTURE0);
		glDisable(GL_CULL_FACE);
		glBindVertexArray(dungeon.vao);
		glBindBuffer(GL_ARRAY_BUFFER, dungeon.instanceVbo);
		for (const DioramaDungeon::Batch &b : dungeon.batches) {
			glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 8, reinterpret_cast<void *>(static_cast<intptr_t>(b.from) * 8));
			glDrawArraysInstanced(GL_TRIANGLES, b.first, b.count, b.instances);
		}
		glBindVertexArray(0);
		if (dungeon.top != 0)
			drawRim(mvp, dungeon.top, DungeonMesh::topRes, dungeon.originX, dungeon.originY, true);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, tex.atlasA);
		glActiveTexture(GL_TEXTURE0);
		glUseProgram(sc.texProgram);
	}

	// Town buildings.
	if (town.active && town.indexCount > 0) {
		glUseProgram(sc.maqProgram);
		const Mat4 mvp = Mul(sc.viewProj, g.board);
		glUniformMatrix4fv(sc.mMvp, 1, GL_FALSE, mvp.m);
		glUniform4f(sc.mGeo, static_cast<float>(g.bw), static_cast<float>(g.bh), g.W, g.D);
		glUniform1f(sc.mPx, g.px);
		glUniform1i(sc.mA, 1);
		glUniform1i(sc.mPal, 3);
		glUniform4f(sc.mHeroBox, hero.box[0], hero.box[1], hero.box[2], hero.box[3]);
		glUniform1f(sc.mHeroY, hero.footY);
		glUniform1i(sc.mHero, hero.valid ? 1 : 0);
		glUniform2f(sc.mOrigin, town.originX, town.originY);
		glUniform3f(sc.mHead, head.x, head.y, head.z);
		glUniform3f(sc.mHeroP, heroP.x, heroP.y, heroP.z);
		glUniform1f(sc.mHeroR, heroR);
		// Cut at all four rims: no pressing at the near rim;
		// the rim walls below close the cuts.
		glUniform1i(sc.mPress, 0);
		float cutBox[16 * 4] = {}, cutInfo[16 * 2] = {}, fold[16 * 3] = {};
		const size_t houses = std::min<size_t>(16, town.houses.size() / 5);
		for (size_t h = 0; h < 16; h++) {
			fold[h * 3] = 1.0f; // standing (the pop-up book animation stays off)
			if (h >= houses)
				continue;
			const float *f = &town.houses[h * 5];
			const float x0 = f[0] + town.originX, r0 = f[1] + town.originY, x1 = f[2] + town.originX, r1 = f[3] + town.originY;
			cutBox[h * 4 + 0] = x0;
			cutBox[h * 4 + 1] = r0;
			cutBox[h * 4 + 2] = x1;
			cutBox[h * 4 + 3] = r1;
			int mask = 0;
			if (x0 < 0)
				mask |= 1;
			if (x1 > g.bw)
				mask |= 2;
			if (r0 < 0)
				mask |= 4;
			if (r1 > g.bh && !frontView)
				mask |= 8;
			(void)mask; // the old caps (seen through the cut) gave way to the rim walls
			cutInfo[h * 2] = 0.0f;
			cutInfo[h * 2 + 1] = f[4];
		}
		glUniform4fv(sc.mCutBox, 16, cutBox);
		glUniform2fv(sc.mCutInfo, 16, cutInfo);
		glUniform3fv(sc.mFold, 16, fold);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, town.atlas);
		glActiveTexture(GL_TEXTURE0);
		glDisable(GL_CULL_FACE);
		glBindVertexArray(town.vao);
		glDrawElements(GL_TRIANGLES, town.indexCount, GL_UNSIGNED_INT, nullptr);
		glBindVertexArray(0);
		if (town.top != 0)
			drawRim(mvp, town.top, town.topRes, town.originX, town.originY, false);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, tex.atlasA);
		glActiveTexture(GL_TEXTURE2);
		glBindTexture(GL_TEXTURE_2D, tex.atlasB);
		glActiveTexture(GL_TEXTURE0);
		glUseProgram(sc.texProgram);
	}
	glDisable(GL_CULL_FACE);
	const float aw = static_cast<float>(tex.atlasW), ah = static_cast<float>(tex.atlasH);
	auto drawStandee = [&](const DioramaStandeeDraw &s) {
		glUniform1f(sc.tFade, 1.0f);
		// The renderer draws a margin of tiles beyond the view; the shader cuts
		// paper at the board's rim (uClip), so only skip what lies far outside.
		const bool flat = s.kind == 6 || s.kind == 7;
		if (!flat && (s.footX < -160 || s.footY < -160 || s.footX > g.bw + 160 || s.footY > g.bh + 400))
			return;
		if (s.kind == 0 || s.kind == 3 || s.kind == 4 || s.kind == 5 || s.kind == 15) {
			glUniform1f(sc.tDark, 0.0f);
			const Vec3 foot = BoardLocalFromPixel(g, s.footX, s.footY + s.lift);
			const float step = s.lift * g.px;
			// Standees keep facing the board's front (the game's camera); turning the
			// table turns them with it, and the sprite shows the matching direction.
			const float yaw = -g.spin;
			const float wm = s.aw * g.px, hm = s.ah * g.px;
			const float dx = (s.aw * 0.5f - s.inX) * g.px;
			const float dy = hm * 0.5f - (s.ah - s.inY) * g.px;
			// Items lie back on the floor like little raised tokens; the rest stands up.
			const float lean = s.kind == 4 ? -0.75f : 0.0f;
			const Mat4 m = Mul(g.board, Mul(Translate({ foot.x, step + (s.kind == 4 ? 0.004f : 0.0f), foot.z }), Mul(RotY(yaw), Mul(RotX(lean), TranslateScale({ dx, dy, 0 }, { wm, hm, 1 })))));
			// Black pixels below the knees are the sprite's ground shadow.
			const float cutRow = s.ay + s.inY - 20.0f;
			glUniform1f(sc.tCut, (s.kind == 4 || s.kind == 5 || s.kind == 15) ? 2.0f : cutRow / ah);
			// The game draws a unit after the walls of its own and earlier rows: a
			// little depth pull keeps wide sprites in front of the diagonal card
			// behind them while a wall half a tile in front still hides them.
			glUniform1f(sc.tPull, s.kind == 4 || s.kind == 15 ? 0.0f : 24.0f * g.px);
			DrawTexQuad(sc, m, s.ax / aw, s.ay / ah, s.aw / aw, s.ah / ah, 0, 1);
			glUniform1f(sc.tPull, 0.0f);
			if (s.kind == 4 || s.kind == 5 || s.kind == 15)
				return;
			// ...printed flat on the board where the game would have drawn it.
			const float r0 = s.inY - 20.0f;
			const float bx0 = s.footX - s.inX, by0 = s.footY + s.lift - s.inY + r0;
			const Vec3 c0 = BoardLocalFromPixel(g, bx0, by0);
			const Vec3 c1 = BoardLocalFromPixel(g, bx0 + s.aw, s.footY + s.lift - s.inY + s.ah);
			const Mat4 decal = Mul(g.board, QuadBasis({ c0.x, 0.0015f + step, c1.z }, { c1.x - c0.x, 0, 0 }, { 0, 0, c0.z - c1.z }));
			DrawTexQuad(sc, decal, s.ax / aw, (s.ay + r0) / ah, s.aw / aw, (s.ah - r0) / ah, 0, 2);
			return;
		}
		if (flat) {
			// Flat rock top: lies at its height, pushed back by the same amount so
			// the game's camera sees it where the game drew it.
			const float hgt = static_cast<float>(s.height);
			const float bx0 = s.footX - s.inX, by0 = s.footY - s.inY + hgt;
			// Keep tops the game showed on screen, even if their slab reaches past the rim.
			if (s.footX < 0 || s.footX + 32 > g.bw || s.footY - 32 < 0 || s.footY - s.height > g.bh)
				return;
			const Vec3 c0 = BoardLocalFromPixel(g, bx0, by0);
			const Vec3 c1 = BoardLocalFromPixel(g, bx0 + s.aw, by0 + s.ah);
			glUniform1f(sc.tCut, 2.0f);
			glUniform1f(sc.tDark, 0.0f);
			const Mat4 slab = Mul(g.board, QuadBasis({ c0.x, hgt * g.px, c1.z }, { c1.x - c0.x, 0, 0 }, { 0, 0, c0.z - c1.z }));
			DrawTexQuad(sc, slab, s.ax / aw, s.ay / ah, s.aw / aw, s.ah / ah, 0, 1);
			return;
		}
		// Wall card standing on a tile edge. Left column: NW edge rises from the
		// left vertex (16 px up) to the top vertex (32 px up); right: falls.
		// 1, 2: back edges; 8, 9: front edges; 11, 12: the next tile's back edges
		// below the column (town cards); 13, 14: back edges of a straight wall line,
		// moved to the line of the neighbouring column (half a pixel in front).
		float y0, y1;
		switch (s.kind) {
		case 1: y0 = s.footY - 16; y1 = s.footY - 32; break;
		case 2: y0 = s.footY - 32; y1 = s.footY - 16; break;
		case 8: y0 = s.footY - 16; y1 = s.footY; break;
		case 9: y0 = s.footY; y1 = s.footY - 16; break;
		case 11: y0 = s.footY + 16; y1 = s.footY; break;
		case 12: y0 = s.footY; y1 = s.footY + 16; break;
		case 13: y0 = s.footY - 47.5f; y1 = s.footY - 31.5f; break;
		case 14: y0 = s.footY - 31.5f; y1 = s.footY - 47.5f; break;
		default: y0 = s.footY; y1 = s.footY + 16; break;
		}
		// Cards entirely past the rim are skipped; the rest is cut by the shader.
		if (std::max(y0, y1) < 0 || std::min(y0, y1) > g.bh || s.footX + 32 < 0 || s.footX > g.bw)
			return;
		// One extra pixel on each side (the atlas pads repeat the edge columns)
		// closes the hairline seams between neighbouring cards.
		const float slope = (y1 - y0) / 32.0f;
		const float xl = s.footX - 1, yl = y0 - slope, xr = s.footX + 33, yr = y1 + slope;
		const Vec3 a = BoardLocalFromPixel(g, xl, yl);
		const Vec3 b = BoardLocalFromPixel(g, xr, yr);
		// Atlas row of the edge at the card's left side; the shear follows the edge slope.
		const float baseRow = s.ay + s.inY - (s.footY - yl);
		const float u = (s.ax + s.inX - 1) / aw;
		const float uw = 34.0f / aw;
		const float shear = (yr - yl) / ah;
		glUniform1f(sc.tCut, 2.0f);  // shaded stone keeps its black pixels
		glUniform1f(sc.tDark, 0.0f);
		// In the dark the card thins out (ordered dither) instead of standing as a black slab.
		glUniform1f(sc.tFade, std::max(0.0f, std::min(1.0f, (15 - s.light) * 0.25f)));
		const int upright = s.roofStart > 0 ? std::min(s.roofStart, s.height) : s.height;
		// Town houses: the front cards stand up to the lid height; inner cards
		// (behind the front wall of their column) skip what the wall hides.
		const bool house = (s.flags & 2) != 0;
		const int behind = house ? s.roofShift : 0;
		const int lowRows = house ? std::min(s.height, std::max(0, s.roofStart - behind)) : upright;
		const int standRows = house ? lowRows : upright;
		if (standRows > 0)
			DrawTexQuad(sc, Mul(g.board, QuadBasis(a, b - a, { 0, standRows * g.px, 0 })), u, (baseRow - standRows) / ah, uw, standRows / ah, shear, 1);
		if (s.roofStart > 0 && lowRows < s.height) {
			// Roof: a flat lid at the eaves height. A roof pixel on screen row ys
			// lies at board row ys + lid, so the game's camera sees it where the
			// game drew it, and all columns of a house meet on one plane.
			const float lid = static_cast<float>(s.roofStart);
			const float rows = static_cast<float>(s.height - lowRows);
			auto onLid = [&](float x, float ys) {
				const Vec3 p = BoardLocalFromPixel(g, x, ys + lid);
				return Vec3 { p.x, lid * g.px, p.z };
			};
			const Vec3 r0 = onLid(xl, yl - lowRows);
			const Vec3 r1 = onLid(xr, yr - lowRows);
			const Vec3 r2 = onLid(xl, yl - lowRows - rows);
			DrawTexQuad(sc, Mul(g.board, QuadBasis(r0, r1 - r0, r2 - r0)), u, (baseRow - s.height) / ah, uw, rows / ah, shear, 1);
		}
	};
	// Paper: walls and rock between the viewer and the hero turn into a see-through mesh.
	static const int SeeByKind[6] = { 0, 1, 1, 0, 0, 0 };
	for (const DioramaStandeeDraw &s : standees) {
		if (s.kind == 10 || (frontView && (s.flags & 4) != 0))
			continue;
		glUniform1i(sc.tSee, s.kind < 6 ? SeeByKind[s.kind] : 1);
		drawStandee(s);
	}
	glUniform1i(sc.tSee, 0);
	// From the front, units on a building's ground are drawn over its model.
	glDepthFunc(GL_ALWAYS);
	for (const DioramaStandeeDraw &s : standees)
		if ((s.flags & 4) != 0 && frontView && s.kind != 10)
			drawStandee(s);
	glDepthFunc(GL_LESS);
	glDisable(GL_DEPTH_TEST);
	for (const DioramaStandeeDraw &s : standees) {
		if (s.kind != 10)
			continue;
		// The game's hand: lies on the board at the pointed spot (top-left = hot spot).
		const float bx0 = s.footX - s.inX, by0 = s.footY - s.inY;
		const Vec3 c0 = BoardLocalFromPixel(g, bx0, by0);
		const Vec3 c1 = BoardLocalFromPixel(g, bx0 + s.aw, by0 + s.ah);
		glUniform1f(sc.tCut, 2.0f);
		const Mat4 m = Mul(g.board, QuadBasis({ c0.x, 0.003f, c1.z }, { c1.x - c0.x, 0, 0 }, { 0, 0, c0.z - c1.z }));
		DrawTexQuad(sc, m, s.ax / aw, s.ay / ah, s.aw / aw, s.ah / ah, 0, 1);
	}
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glEnable(GL_CULL_FACE);
	glUniform2f(sc.tClip, 1e9f, 1e9f);
	gClipInv = Identity();
	glUseProgram(sc.program);
}
