// Meta Quest OpenXR front-end for DevilutionX.
// The game keeps rendering its classic 2D frame; this module shows it on a
// curved virtual screen (OpenXR cylinder layer) inside a dark room and turns
// the Touch controllers into a virtual gamepad (grips = modifier layers).

#include "platform/android/quest_vr.h"
#include "platform/android/quest_vr_bindings.h"
#include "platform/android/quest_vr_diorama.h"
#include "platform/android/quest_vr_guide.h"
#include "gamemenu.h"
#include "utils/paths.h"

namespace devilution {
bool QuestVrMenuTakesButtons();                              // controls/plrctrls.cpp
bool QuestVrConfirmIsB();                                    // controls/plrctrls.cpp
extern bool gbRunGame;                                       // diablo.cpp
bool QuestVrTriggerPadAction(const char *key, bool pressed); // options.cpp
void QuestVrDisableZoom();                                   // options.cpp
void QuestVrCheat(const char *what);                         // diablo.cpp
} // namespace devilution

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

#include <android/log.h>
#include <jni.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#define LOG_TAG "DiabloVR"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace devilution {
namespace questvr {
namespace {

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
#include "platform/android/quest_vr_scene.inc"

/** SDL_aaudio.c (patched). */
extern "C" void DiabloVrAudioTestFail();

enum ScreenMode : int {
	ModeBigScreen = 0, // curved cinema screen with a gothic frame
	ModeRetroPC = 1,   // small CRT on a 90s PC, on a desk
	ModeDiorama = 2,   // AR tabletop: printed board + paper standees
	ModeCount
};
// For the diorama: distance = board centre ahead, width = board width, height = table height.
const ScreenParams DefaultScreens[ModeCount] = {
	{ 2.6f, 3.25f, 1.0f, -0.12f, 0.0f, 0.0f },
	{ 0.62f, 0.27f, 8.0f, -0.22f, 0.0f, 0.0f },
	{ 0.80f, 0.90f, 1.0f, -0.62f, 0.0f, 0.0f },
};
ScreenParams gScreens[ModeCount] = { DefaultScreens[0], DefaultScreens[1], DefaultScreens[2] };
int gScreenMode = ModeBigScreen;
inline ScreenParams &CurrentScreen() { return gScreens[gScreenMode]; }
bool GuideVisible = true;
std::string gConfigPath;
std::vector<unsigned char> gFontRegular;
std::vector<unsigned char> gFontBold;

// ---------------------------------------------------------------------------
// Shared state between the game thread and the XR thread
// ---------------------------------------------------------------------------
struct InputState {
	float axis[SDL_CONTROLLER_AXIS_MAX] = {};
	bool button[SDL_CONTROLLER_BUTTON_MAX] = {};
	bool pointerMode = false; // right controller drives the mouse cursor
	int pointerX = 0;
	int pointerY = 0;
	bool mouseLeft = false;
	bool mouseRight = false;
};

std::mutex gInputMutex;
InputState gInput;
struct ActionEvent {
	const char *key;
	bool pressed;
};
std::vector<ActionEvent> gActionQueue; // guarded by gInputMutex
std::atomic<bool> gInGame { false };
std::atomic<bool> gInMenu { false }; // one of the game's own menus is up
std::atomic<bool> gConfirmIsB { false }; // which pad button the menus take as "yes" (depends on the pad layout)
// Wishes of the VR menu, carried out by the XR thread.
std::atomic<int> gWantedMode { -1 };
// Buttons held down by a test command (bit per PhysicalInput).
std::atomic<uint32_t> gTestHeld { 0 };
std::atomic<uint32_t> gTestHeldUntil { 0 };
std::atomic<int> gWantedGuide { -1 };
std::atomic<bool> gWantedReset { false };
std::atomic<bool> gButtonsChanged { false };

std::mutex gDioMutex;
DioramaFrame gDioShared; // guarded by gDioMutex
uint64_t gDioSeq = 0;

std::mutex gFrameMutex;
std::vector<uint32_t> gFrame;
int gFrameW = 0;
int gFrameH = 0;
uint64_t gFrameSeq = 0;
std::atomic<int> gGameW { 640 };
std::atomic<int> gGameH { 480 };

std::atomic<bool> gStarted { false };
std::atomic<bool> gActive { false };
std::atomic<bool> gQuit { false };

JavaVM *gVm = nullptr;
jobject gActivity = nullptr;

// ---------------------------------------------------------------------------
// OpenXR
// ---------------------------------------------------------------------------
#define XR_CHECK(call)                                              \
	do {                                                            \
		XrResult _r = (call);                                       \
		if (XR_FAILED(_r)) {                                        \
			LOGE("%s failed: %d (line %d)", #call, _r, __LINE__);   \
			return false;                                           \
		}                                                           \
	} while (0)

struct Swapchain {
	XrSwapchain handle = XR_NULL_HANDLE;
	int32_t width = 0;
	int32_t height = 0;
	std::vector<XrSwapchainImageOpenGLESKHR> images;
	std::vector<GLuint> fbos; // eye swapchains: one framebuffer per image
	GLuint depth = 0;         // eye swapchains: own multisampled depth
};

struct Hand {
	XrPath path = XR_NULL_PATH;
	XrSpace aimSpace = XR_NULL_HANDLE;
	XrPosef aim {};
	bool aimValid = false;
};

struct Xr {
	EGLDisplay display = EGL_NO_DISPLAY;
	EGLConfig config = nullptr;
	EGLContext context = EGL_NO_CONTEXT;
	EGLSurface surface = EGL_NO_SURFACE;

	XrInstance instance = XR_NULL_HANDLE;
	XrSystemId system = XR_NULL_SYSTEM_ID;
	XrSession session = XR_NULL_HANDLE;
	XrSpace local = XR_NULL_HANDLE;
	XrSpace view = XR_NULL_HANDLE;
	XrSessionState state = XR_SESSION_STATE_UNKNOWN;
	bool running = false;
	bool hasCylinder = false;

	XrViewConfigurationView viewConfig[2] {};
	Swapchain eyeBg[2];
	Swapchain eyeFg[2];
	Swapchain game;
	bool gameHasImage = false;
	Swapchain guide;
	GuideAtlas guideAtlas;
	bool guideReady = false;

	// Diorama (XR thread copies of the last game capture).
	DioramaTextures dioTex;
	int boardTexW = 0, boardTexH = 0;
	uint64_t dioSeq = 0;
	bool dioValid = false;
	bool dioTown = false;

	int boardW = 0, boardH = 0;
	PanelRect dioMain, dioSheet, dioLeft, dioRight, dioMap;
	int dioMainShift = 0; // the main panel's copy lies this many rows below its place in the game's picture
	std::vector<uint8_t> sheetMask; // boardW x boardH, 1 = menu pixel
	std::vector<DioramaStandeeDraw> standees;
	DioramaTown town;
	DioramaDungeon dungeon;
	DioramaHero hero;

	// Passthrough (XR_FB_passthrough).
	bool hasPassthrough = false;
	XrPassthroughFB passthrough = XR_NULL_HANDLE;
	XrPassthroughLayerFB passthroughLayer = XR_NULL_HANDLE;
	bool passthroughRunning = false;
	PFN_xrPassthroughStartFB ptStart = nullptr;
	PFN_xrPassthroughPauseFB ptPause = nullptr;
	PFN_xrPassthroughLayerResumeFB ptLayerResume = nullptr;
	PFN_xrPassthroughLayerPauseFB ptLayerPause = nullptr;

	Vec3 head { 0, 0, 0 };
	bool headOk = false;
	uint64_t uploadedSeq = 0;

	XrActionSet actionSet = XR_NULL_HANDLE;
	XrAction aimPose = XR_NULL_HANDLE;
	XrAction leftStick = XR_NULL_HANDLE, rightStick = XR_NULL_HANDLE;
	XrAction leftTrigger = XR_NULL_HANDLE, rightTrigger = XR_NULL_HANDLE;
	XrAction leftGrip = XR_NULL_HANDLE, rightGrip = XR_NULL_HANDLE;
	XrAction btnA = XR_NULL_HANDLE, btnB = XR_NULL_HANDLE, btnX = XR_NULL_HANDLE, btnY = XR_NULL_HANDLE;
	XrAction btnMenu = XR_NULL_HANDLE, leftStickClick = XR_NULL_HANDLE, rightStickClick = XR_NULL_HANDLE;
	XrAction haptic = XR_NULL_HANDLE;
	Hand hands[2];

	Scene scene;
};

XrPath Path(XrInstance inst, const char *s)
{
	XrPath p = XR_NULL_PATH;
	xrStringToPath(inst, s, &p);
	return p;
}

bool InitEgl(Xr &xr)
{
	xr.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(xr.display, nullptr, nullptr);
	const EGLint attribs[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_SAMPLES, 0,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE };
	EGLint num = 0;
	if (!eglChooseConfig(xr.display, attribs, &xr.config, 1, &num) || num == 0) {
		LOGE("eglChooseConfig failed");
		return false;
	}
	const EGLint ctxAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	xr.context = eglCreateContext(xr.display, xr.config, EGL_NO_CONTEXT, ctxAttribs);
	const EGLint pbAttribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	xr.surface = eglCreatePbufferSurface(xr.display, xr.config, pbAttribs);
	if (xr.context == EGL_NO_CONTEXT || !eglMakeCurrent(xr.display, xr.surface, xr.surface, xr.context)) {
		LOGE("EGL context failed");
		return false;
	}
	return true;
}

bool CreateSwapchain(Xr &xr, Swapchain &sc, int32_t w, int32_t h)
{
	XrSwapchainCreateInfo info { XR_TYPE_SWAPCHAIN_CREATE_INFO };
	info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
	info.format = GL_SRGB8_ALPHA8;
	info.sampleCount = 1;
	info.width = w;
	info.height = h;
	info.faceCount = 1;
	info.arraySize = 1;
	info.mipCount = 1;
	XR_CHECK(xrCreateSwapchain(xr.session, &info, &sc.handle));
	uint32_t count = 0;
	XR_CHECK(xrEnumerateSwapchainImages(sc.handle, 0, &count, nullptr));
	sc.images.assign(count, { XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR });
	XR_CHECK(xrEnumerateSwapchainImages(sc.handle, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader *>(sc.images.data())));
	sc.width = w;
	sc.height = h;
	return true;
}

void DestroySwapchain(Swapchain &sc)
{
	if (!sc.fbos.empty())
		glDeleteFramebuffers(static_cast<GLsizei>(sc.fbos.size()), sc.fbos.data());
	sc.fbos.clear();
	if (sc.depth != 0)
		glDeleteRenderbuffers(1, &sc.depth);
	sc.depth = 0;
	if (sc.handle != XR_NULL_HANDLE)
		xrDestroySwapchain(sc.handle);
	sc = {};
}

XrAction MakeAction(Xr &xr, XrActionType type, const char *name, const char *loc, bool bothHands)
{
	XrActionCreateInfo info { XR_TYPE_ACTION_CREATE_INFO };
	info.actionType = type;
	std::strncpy(info.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
	std::strncpy(info.localizedActionName, loc, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
	XrPath subPaths[2] = { xr.hands[0].path, xr.hands[1].path };
	if (bothHands) {
		info.countSubactionPaths = 2;
		info.subactionPaths = subPaths;
	}
	XrAction action = XR_NULL_HANDLE;
	xrCreateAction(xr.actionSet, &info, &action);
	return action;
}

bool InitActions(Xr &xr)
{
	XrActionSetCreateInfo setInfo { XR_TYPE_ACTION_SET_CREATE_INFO };
	std::strcpy(setInfo.actionSetName, "gameplay");
	std::strcpy(setInfo.localizedActionSetName, "Gameplay");
	XR_CHECK(xrCreateActionSet(xr.instance, &setInfo, &xr.actionSet));

	xr.hands[0].path = Path(xr.instance, "/user/hand/left");
	xr.hands[1].path = Path(xr.instance, "/user/hand/right");

	xr.aimPose = MakeAction(xr, XR_ACTION_TYPE_POSE_INPUT, "aim", "Aim", true);
	xr.haptic = MakeAction(xr, XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Haptic", true);
	xr.leftStick = MakeAction(xr, XR_ACTION_TYPE_VECTOR2F_INPUT, "left_stick", "Left stick", false);
	xr.rightStick = MakeAction(xr, XR_ACTION_TYPE_VECTOR2F_INPUT, "right_stick", "Right stick", false);
	xr.leftTrigger = MakeAction(xr, XR_ACTION_TYPE_FLOAT_INPUT, "left_trigger", "Left trigger", false);
	xr.rightTrigger = MakeAction(xr, XR_ACTION_TYPE_FLOAT_INPUT, "right_trigger", "Right trigger", false);
	xr.leftGrip = MakeAction(xr, XR_ACTION_TYPE_FLOAT_INPUT, "left_grip", "Left grip", false);
	xr.rightGrip = MakeAction(xr, XR_ACTION_TYPE_FLOAT_INPUT, "right_grip", "Right grip", false);
	xr.btnA = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_a", "A", false);
	xr.btnB = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_b", "B", false);
	xr.btnX = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_x", "X", false);
	xr.btnY = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_y", "Y", false);
	xr.btnMenu = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu", "Menu", false);
	xr.leftStickClick = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "left_stick_click", "Left stick click", false);
	xr.rightStickClick = MakeAction(xr, XR_ACTION_TYPE_BOOLEAN_INPUT, "right_stick_click", "Right stick click", false);

	const XrActionSuggestedBinding bindings[] = {
		{ xr.aimPose, Path(xr.instance, "/user/hand/left/input/aim/pose") },
		{ xr.aimPose, Path(xr.instance, "/user/hand/right/input/aim/pose") },
		{ xr.haptic, Path(xr.instance, "/user/hand/left/output/haptic") },
		{ xr.haptic, Path(xr.instance, "/user/hand/right/output/haptic") },
		{ xr.leftStick, Path(xr.instance, "/user/hand/left/input/thumbstick") },
		{ xr.rightStick, Path(xr.instance, "/user/hand/right/input/thumbstick") },
		{ xr.leftTrigger, Path(xr.instance, "/user/hand/left/input/trigger/value") },
		{ xr.rightTrigger, Path(xr.instance, "/user/hand/right/input/trigger/value") },
		{ xr.leftGrip, Path(xr.instance, "/user/hand/left/input/squeeze/value") },
		{ xr.rightGrip, Path(xr.instance, "/user/hand/right/input/squeeze/value") },
		{ xr.btnA, Path(xr.instance, "/user/hand/right/input/a/click") },
		{ xr.btnB, Path(xr.instance, "/user/hand/right/input/b/click") },
		{ xr.btnX, Path(xr.instance, "/user/hand/left/input/x/click") },
		{ xr.btnY, Path(xr.instance, "/user/hand/left/input/y/click") },
		{ xr.btnMenu, Path(xr.instance, "/user/hand/left/input/menu/click") },
		{ xr.leftStickClick, Path(xr.instance, "/user/hand/left/input/thumbstick/click") },
		{ xr.rightStickClick, Path(xr.instance, "/user/hand/right/input/thumbstick/click") },
	};
	XrInteractionProfileSuggestedBinding suggested { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
	suggested.interactionProfile = Path(xr.instance, "/interaction_profiles/oculus/touch_controller");
	suggested.suggestedBindings = bindings;
	suggested.countSuggestedBindings = sizeof(bindings) / sizeof(bindings[0]);
	XR_CHECK(xrSuggestInteractionProfileBindings(xr.instance, &suggested));

	for (int h = 0; h < 2; h++) {
		XrActionSpaceCreateInfo spaceInfo { XR_TYPE_ACTION_SPACE_CREATE_INFO };
		spaceInfo.action = xr.aimPose;
		spaceInfo.subactionPath = xr.hands[h].path;
		spaceInfo.poseInActionSpace.orientation.w = 1.0f;
		XR_CHECK(xrCreateActionSpace(xr.session, &spaceInfo, &xr.hands[h].aimSpace));
	}

	XrSessionActionSetsAttachInfo attach { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
	attach.countActionSets = 1;
	attach.actionSets = &xr.actionSet;
	XR_CHECK(xrAttachSessionActionSets(xr.session, &attach));
	return true;
}

void InitPassthrough(Xr &xr)
{
	if (!xr.hasPassthrough)
		return;
	PFN_xrCreatePassthroughFB create = nullptr;
	PFN_xrCreatePassthroughLayerFB createLayer = nullptr;
	xrGetInstanceProcAddr(xr.instance, "xrCreatePassthroughFB", reinterpret_cast<PFN_xrVoidFunction *>(&create));
	xrGetInstanceProcAddr(xr.instance, "xrCreatePassthroughLayerFB", reinterpret_cast<PFN_xrVoidFunction *>(&createLayer));
	xrGetInstanceProcAddr(xr.instance, "xrPassthroughStartFB", reinterpret_cast<PFN_xrVoidFunction *>(&xr.ptStart));
	xrGetInstanceProcAddr(xr.instance, "xrPassthroughPauseFB", reinterpret_cast<PFN_xrVoidFunction *>(&xr.ptPause));
	xrGetInstanceProcAddr(xr.instance, "xrPassthroughLayerResumeFB", reinterpret_cast<PFN_xrVoidFunction *>(&xr.ptLayerResume));
	xrGetInstanceProcAddr(xr.instance, "xrPassthroughLayerPauseFB", reinterpret_cast<PFN_xrVoidFunction *>(&xr.ptLayerPause));
	if (create == nullptr || createLayer == nullptr || xr.ptStart == nullptr || xr.ptPause == nullptr || xr.ptLayerResume == nullptr || xr.ptLayerPause == nullptr) {
		xr.hasPassthrough = false;
		return;
	}
	XrPassthroughCreateInfoFB info { XR_TYPE_PASSTHROUGH_CREATE_INFO_FB };
	if (XR_FAILED(create(xr.session, &info, &xr.passthrough))) {
		xr.hasPassthrough = false;
		return;
	}
	XrPassthroughLayerCreateInfoFB layerInfo { XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB };
	layerInfo.passthrough = xr.passthrough;
	layerInfo.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
	if (XR_FAILED(createLayer(xr.session, &layerInfo, &xr.passthroughLayer))) {
		xr.hasPassthrough = false;
		return;
	}
	LOGI("passthrough ready");
}

void SetPassthrough(Xr &xr, bool on)
{
	if (!xr.hasPassthrough || on == xr.passthroughRunning)
		return;
	if (on) {
		xr.ptStart(xr.passthrough);
		xr.ptLayerResume(xr.passthroughLayer);
	} else {
		xr.ptLayerPause(xr.passthroughLayer);
		xr.ptPause(xr.passthrough);
	}
	xr.passthroughRunning = on;
}

bool InitXr(Xr &xr)
{
	PFN_xrInitializeLoaderKHR initLoader = nullptr;
	if (XR_SUCCEEDED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction *>(&initLoader))) && initLoader != nullptr) {
		XrLoaderInitInfoAndroidKHR loaderInfo { XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
		loaderInfo.applicationVM = gVm;
		loaderInfo.applicationContext = gActivity;
		initLoader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR *>(&loaderInfo));
	}

	uint32_t extCount = 0;
	xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr);
	std::vector<XrExtensionProperties> exts(extCount, { XR_TYPE_EXTENSION_PROPERTIES });
	xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data());
	for (auto &e : exts) {
		if (std::strcmp(e.extensionName, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME) == 0)
			xr.hasCylinder = true;
		if (std::strcmp(e.extensionName, XR_FB_PASSTHROUGH_EXTENSION_NAME) == 0)
			xr.hasPassthrough = true;
	}

	std::vector<const char *> enabled = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME };
	if (xr.hasCylinder)
		enabled.push_back(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
	if (xr.hasPassthrough)
		enabled.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);

	XrInstanceCreateInfoAndroidKHR androidInfo { XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
	androidInfo.applicationVM = gVm;
	androidInfo.applicationActivity = gActivity;

	XrInstanceCreateInfo createInfo { XR_TYPE_INSTANCE_CREATE_INFO };
	createInfo.next = &androidInfo;
	std::strcpy(createInfo.applicationInfo.applicationName, "DevilutionX Quest");
	createInfo.applicationInfo.applicationVersion = 1;
	std::strcpy(createInfo.applicationInfo.engineName, "DevilutionX");
	createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
	createInfo.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
	createInfo.enabledExtensionNames = enabled.data();
	XR_CHECK(xrCreateInstance(&createInfo, &xr.instance));

	XrSystemGetInfo sysInfo { XR_TYPE_SYSTEM_GET_INFO };
	sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	XR_CHECK(xrGetSystem(xr.instance, &sysInfo, &xr.system));

	PFN_xrGetOpenGLESGraphicsRequirementsKHR getReq = nullptr;
	XR_CHECK(xrGetInstanceProcAddr(xr.instance, "xrGetOpenGLESGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction *>(&getReq)));
	XrGraphicsRequirementsOpenGLESKHR req { XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
	XR_CHECK(getReq(xr.instance, xr.system, &req));

	if (!InitEgl(xr))
		return false;

	XrGraphicsBindingOpenGLESAndroidKHR binding { XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
	binding.display = xr.display;
	binding.config = xr.config;
	binding.context = xr.context;
	XrSessionCreateInfo sessionInfo { XR_TYPE_SESSION_CREATE_INFO };
	sessionInfo.next = &binding;
	sessionInfo.systemId = xr.system;
	XR_CHECK(xrCreateSession(xr.instance, &sessionInfo, &xr.session));

	XrReferenceSpaceCreateInfo spaceInfo { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
	spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
	XR_CHECK(xrCreateReferenceSpace(xr.session, &spaceInfo, &xr.local));
	spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
	XR_CHECK(xrCreateReferenceSpace(xr.session, &spaceInfo, &xr.view));

	uint32_t viewCount = 2;
	xr.viewConfig[0] = { XR_TYPE_VIEW_CONFIGURATION_VIEW };
	xr.viewConfig[1] = { XR_TYPE_VIEW_CONFIGURATION_VIEW };
	XR_CHECK(xrEnumerateViewConfigurationViews(xr.instance, xr.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &viewCount, xr.viewConfig));
	for (int eye = 0; eye < 2; eye++) {
		// The room is simple geometry; a slightly reduced resolution is plenty.
		const int32_t w = static_cast<int32_t>(xr.viewConfig[eye].recommendedImageRectWidth * 0.8f);
		const int32_t h = static_cast<int32_t>(xr.viewConfig[eye].recommendedImageRectHeight * 0.8f);
		if (!CreateSwapchain(xr, xr.eyeBg[eye], w, h) || !CreateSwapchain(xr, xr.eyeFg[eye], w, h))
			return false;
	}

	if (!InitActions(xr))
		return false;
	InitPassthrough(xr);
	InitScene(xr.scene);
	LOGI("OpenXR ready (cylinder layer: %s)", xr.hasCylinder ? "yes" : "no");
	return true;
}

void PollEvents(Xr &xr)
{
	XrEventDataBuffer ev { XR_TYPE_EVENT_DATA_BUFFER };
	while (xrPollEvent(xr.instance, &ev) == XR_SUCCESS) {
		if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			auto *s = reinterpret_cast<XrEventDataSessionStateChanged *>(&ev);
			xr.state = s->state;
			LOGI("session state %d", xr.state);
			if (xr.state == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo begin { XR_TYPE_SESSION_BEGIN_INFO };
				begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				const XrResult br = xrBeginSession(xr.session, &begin);
				if (XR_SUCCEEDED(br))
					xr.running = true;
				else
					LOGE("xrBeginSession failed: %d", br);
			} else if (xr.state == XR_SESSION_STATE_STOPPING) {
				xrEndSession(xr.session);
				xr.running = false;
			} else if (xr.state == XR_SESSION_STATE_EXITING || xr.state == XR_SESSION_STATE_LOSS_PENDING) {
				gQuit = true;
			}
		} else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			gQuit = true;
		}
		ev = { XR_TYPE_EVENT_DATA_BUFFER };
	}
}

float GetFloat(Xr &xr, XrAction a)
{
	XrActionStateGetInfo gi { XR_TYPE_ACTION_STATE_GET_INFO };
	gi.action = a;
	XrActionStateFloat st { XR_TYPE_ACTION_STATE_FLOAT };
	xrGetActionStateFloat(xr.session, &gi, &st);
	return st.isActive ? st.currentState : 0.0f;
}

bool GetBool(Xr &xr, XrAction a)
{
	XrActionStateGetInfo gi { XR_TYPE_ACTION_STATE_GET_INFO };
	gi.action = a;
	XrActionStateBoolean st { XR_TYPE_ACTION_STATE_BOOLEAN };
	xrGetActionStateBoolean(xr.session, &gi, &st);
	return st.isActive && st.currentState;
}

XrVector2f GetVec2(Xr &xr, XrAction a)
{
	XrActionStateGetInfo gi { XR_TYPE_ACTION_STATE_GET_INFO };
	gi.action = a;
	XrActionStateVector2f st { XR_TYPE_ACTION_STATE_VECTOR2F };
	xrGetActionStateVector2f(xr.session, &gi, &st);
	return st.isActive ? st.currentState : XrVector2f { 0, 0 };
}

void Pulse(Xr &xr, int hand, float amplitude, int64_t durationNs)
{
	XrHapticVibration vib { XR_TYPE_HAPTIC_VIBRATION };
	vib.amplitude = amplitude;
	vib.duration = durationNs;
	vib.frequency = XR_FREQUENCY_UNSPECIFIED;
	XrHapticActionInfo info { XR_TYPE_HAPTIC_ACTION_INFO };
	info.action = xr.haptic;
	info.subactionPath = xr.hands[hand].path;
	xrApplyHapticFeedback(xr.session, &info, reinterpret_cast<XrHapticBaseHeader *>(&vib));
}

struct Resolved {
	BindKind kind = BindKind::None;
	int value = 0;
	const char *action = nullptr;
	int mouse = 0; // 1 = left click, 2 = right click
};

/** Where the right controller points on the screen (no ray is drawn). */
bool PointOnScreen(const XrPosef &aim, float &u, float &v, float &dist)
{
	const ScreenParams &sp = CurrentScreen();
	const float aspect = static_cast<float>(gGameW.load()) / static_cast<float>(gGameH.load());
	const float h = sp.width / aspect;
	const Mat4 inv = InvertRigid(ScreenFrame(sp));
	auto xformPoint = [&](Vec3 p) { return Vec3 { inv.m[0] * p.x + inv.m[4] * p.y + inv.m[8] * p.z + inv.m[12], inv.m[1] * p.x + inv.m[5] * p.y + inv.m[9] * p.z + inv.m[13], inv.m[2] * p.x + inv.m[6] * p.y + inv.m[10] * p.z + inv.m[14] }; };
	auto xformDir = [&](Vec3 d) { return Vec3 { inv.m[0] * d.x + inv.m[4] * d.y + inv.m[8] * d.z, inv.m[1] * d.x + inv.m[5] * d.y + inv.m[9] * d.z, inv.m[2] * d.x + inv.m[6] * d.y + inv.m[10] * d.z }; };
	Vec3 o = xformPoint({ aim.position.x, aim.position.y, aim.position.z });
	const Vec3 d = xformDir(Rotate(aim.orientation, { 0, 0, -1 }));
	if (gScreenMode == ModeRetroPC) {
		if (d.z > -1e-4f)
			return false;
		const float t = (-sp.distance - o.z) / d.z;
		if (t <= 0)
			return false;
		const Vec3 p = o + d * t;
		dist = t;
		u = 0.5f + p.x / sp.width;
		v = 0.5f - p.y / h;
	} else {
		const float R = sp.distance * sp.curve;
		o.z -= R - sp.distance; // relative to the cylinder axis
		const float a = d.x * d.x + d.z * d.z;
		if (a < 1e-6f)
			return false;
		const float b = 2.0f * (o.x * d.x + o.z * d.z);
		const float c = o.x * o.x + o.z * o.z - R * R;
		const float disc = b * b - 4 * a * c;
		if (disc < 0)
			return false;
		const float t = (-b + std::sqrt(disc)) / (2 * a);
		if (t <= 0)
			return false;
		const Vec3 p = o + d * t;
		dist = t;
		u = 0.5f + std::atan2(p.x, -p.z) / (sp.width / R);
		v = 0.5f - p.y / h;
	}
	return u >= 0 && u <= 1 && v >= 0 && v <= 1;
}

struct PointerTracker {
	float histX[16] = {}, histY[16] = {};
	XrTime histT[16] = {};
	int count = 0;
	bool mode = false;
	float lastX = 0, lastY = 0;

	void Push(float x, float y, XrTime t)
	{
		for (int i = 15; i > 0; i--) {
			histX[i] = histX[i - 1];
			histY[i] = histY[i - 1];
			histT[i] = histT[i - 1];
		}
		histX[0] = x;
		histY[0] = y;
		histT[0] = t;
		count = std::min(count + 1, 16);
	}

	/** Deliberate pointing: the cursor travelled far enough within 250 ms. */
	bool MovedRecently(float threshold) const
	{
		for (int i = 1; i < count; i++) {
			if (histT[0] - histT[i] > 250000000)
				break;
			const float dx = histX[0] - histX[i], dy = histY[0] - histY[i];
			if (dx * dx + dy * dy > threshold * threshold)
				return true;
		}
		return false;
	}
};
PointerTracker gPointer;
// Ray shown together with the control guide (XR thread).
bool gRayHit = false;
float gRayLength = 0.6f;
bool gRayPointing = false;

struct Mapper {
	bool down[InputCount] = {};
	Resolved held[InputCount] = {};
	int layer = LayerBase;
	bool screenDirty = false;
	float dt = 0.0f;
	// Double tap on a grip toggles the guide.
	XrTime gripTapTime[2] = {};
	XrTime gripPressTime[2] = {};
	bool gripUsedAsModifier[2] = {};
};
Mapper gMapper;

Resolved Resolve(int layer, int input, bool inGame, bool pointing)
{
	const Binding &b = BindingAt(layer, input);
	Resolved r { b.kind, b.value, b.action, 0 };
	if (layer == LayerBase && pointing) {
		if (input == InRightTrigger)
			return { BindKind::None, 0, nullptr, 1 }; // mouse left click
		if (input == InLeftTrigger)
			return { BindKind::None, 0, nullptr, 2 }; // mouse right click
	}
	if (layer == LayerBase && (!inGame || gInMenu.load())) {
		// Menus: A / right trigger confirm, B goes back.
		if (input == InA || input == InRightTrigger)
			return { BindKind::PadButton, gConfirmIsB.load() ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A, nullptr };
		if (input == InB)
			return { BindKind::PadButton, gConfirmIsB.load() ? SDL_CONTROLLER_BUTTON_A : SDL_CONTROLLER_BUTTON_B, nullptr };
		if (input == InMenu) // closes them
			return { BindKind::PadButton, SDL_CONTROLLER_BUTTON_START, nullptr };
	}
	if (r.kind == BindKind::Action && !inGame)
		r.kind = BindKind::None; // padmapper actions only make sense in game
	return r;
}

// Diorama panels the player moved by hand (board-local poses).
constexpr int PanelCount = 6; // DioQuadId
bool gPanelCustom[PanelCount] = {};
XrPosef gPanelPose[PanelCount] = {};
// Moved panels are kept per layout: 2 = main panel with the windows as wings (v33).
constexpr int PanelLayout = 2;
/** Size of the floating map (1 = as delivered). */
float gMapSize = 1.0f;

void SaveConfig()
{
	if (gConfigPath.empty())
		return;
	if (FILE *f = std::fopen(gConfigPath.c_str(), "w")) {
		std::fprintf(f, "mode=%d\nguide=%d\nlayout=%d\nmapsize=%f\nlang=%s\n", gScreenMode, GuideVisible ? 1 : 0, PanelLayout, gMapSize, TextsInEnglish() ? "en" : "pt");
		for (int m = 0; m < ModeCount; m++) {
			const ScreenParams &s = gScreens[m];
			std::fprintf(f, "%d.distance=%f\n%d.width=%f\n%d.curve=%f\n%d.height=%f\n%d.yaw=%f\n%d.pitch=%f\n%d.spin=%f\n",
			    m, s.distance, m, s.width, m, s.curve, m, s.height, m, s.yaw, m, s.pitch, m, s.spin);
		}
		for (int i = 0; i < PanelCount; i++) {
			if (!gPanelCustom[i])
				continue;
			const XrPosef &p = gPanelPose[i];
			std::fprintf(f, "panel%d=%f %f %f %f %f %f %f\n", i, p.position.x, p.position.y, p.position.z,
			    p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
		}
		for (int l = 0; l < LayerCount; l++)
			for (int i = 0; i < InputCount; i++)
				if (CanRebind(l, i) && FunctionAt(l, i) != DefaultFunction(l, i))
					std::fprintf(f, "button%d.%d=%s\n", l, i, ButtonFunctions[FunctionAt(l, i)].id);
		std::fclose(f);
	}
	gMapper.screenDirty = false;
}

void ClampScreen(ScreenParams &s)
{
	s.distance = std::max(0.3f, std::min(6.0f, s.distance));
	s.width = std::max(0.12f, std::min(9.0f, s.width));
	s.curve = std::max(1.0f, std::min(8.0f, s.curve));
	s.height = std::max(-1.4f, std::min(1.2f, s.height));
	s.pitch = std::max(-1.05f, std::min(1.05f, s.pitch));
	// Keep the arc below a full half circle.
	s.width = std::min(s.width, s.distance * s.curve * 2.8f);
	while (s.yaw > 3.14159265f)
		s.yaw -= 6.2831853f;
	while (s.yaw < -3.14159265f)
		s.yaw += 6.2831853f;
	while (s.spin > 3.14159265f)
		s.spin -= 6.2831853f;
	while (s.spin < -3.14159265f)
		s.spin += 6.2831853f;
}

void LoadConfig()
{
	if (gConfigPath.empty())
		return;
	FILE *f = std::fopen(gConfigPath.c_str(), "r");
	if (f == nullptr) { // first run: the headset's language
		bool portuguese = false;
		if (SDL_Locale *locales = SDL_GetPreferredLocales(); locales != nullptr) {
			portuguese = locales[0].language != nullptr && std::strcmp(locales[0].language, "pt") == 0;
			SDL_free(locales);
		}
		SetTextsInEnglish(!portuguese);
		return;
	}
	char line[128];
	int layout = 1;
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		float v;
		int g, m;
		char key[32];
		XrPosef pp;
		if (std::sscanf(line, "panel%d=%f %f %f %f %f %f %f", &g, &pp.position.x, &pp.position.y, &pp.position.z,
		        &pp.orientation.x, &pp.orientation.y, &pp.orientation.z, &pp.orientation.w)
		        == 8
		    && g >= 0 && g < PanelCount) {
			if (layout != PanelLayout && g != 1)
				continue; // the old menu sheet's place does not fit the new arrangement
			gPanelCustom[g] = true;
			gPanelPose[g] = pp;
		} else if (std::sscanf(line, "button%d.%d=%31s", &g, &m, key) == 3) {
			SetFunction(g, m, key);
		} else if (std::sscanf(line, "mode=%d", &g) == 1) {
			gScreenMode = (g >= 0 && g < ModeCount) ? g : ModeBigScreen;
		} else if (std::sscanf(line, "mapsize=%f", &v) == 1) {
			gMapSize = std::max(0.4f, std::min(3.0f, v));
		} else if (std::sscanf(line, "lang=%31s", key) == 1) {
			SetTextsInEnglish(std::strcmp(key, "en") == 0);
		} else if (std::sscanf(line, "layout=%d", &g) == 1) {
			layout = g;
		} else if (std::sscanf(line, "guide=%d", &g) == 1) {
			GuideVisible = g != 0;
		} else if (std::sscanf(line, "%d.%31[a-z]=%f", &m, key, &v) == 3 && m >= 0 && m < ModeCount) {
			ScreenParams &s = gScreens[m];
			const std::string k = key;
			if (k == "distance")
				s.distance = v;
			else if (k == "width")
				s.width = v;
			else if (k == "curve")
				s.curve = v;
			else if (k == "height")
				s.height = v;
			else if (k == "yaw")
				s.yaw = v;
			else if (k == "pitch")
				s.pitch = v;
			else if (k == "spin")
				s.spin = v;
		}
	}
	std::fclose(f);
	for (ScreenParams &sp : gScreens)
		ClampScreen(sp);
	SetDioramaActive(gScreenMode == ModeDiorama);
}

/** Returns true when the settings changed. */
bool RunInternal(int action, bool pressed)
{
	if (!pressed)
		return false;
	switch (action) {
	case InternalToggleGuide:
		GuideVisible = !GuideVisible;
		return true;
	case InternalResetScreen:
		CurrentScreen() = DefaultScreens[gScreenMode];
		if (gScreenMode == ModeDiorama) {
			for (bool &c : gPanelCustom)
				c = false;
			gMapSize = 1.0f;
		}
		return true;
	default:
		return false;
	}
}

/** What was chosen in the VR menu since the last frame. */
void RunMenuRequests()
{
	bool changed = gButtonsChanged.exchange(false);
	if (const int mode = gWantedMode.exchange(-1); mode >= 0 && mode < ModeCount && mode != gScreenMode) {
		gScreenMode = mode;
		SetDioramaActive(gScreenMode == ModeDiorama);
		changed = true;
	}
	if (const int guide = gWantedGuide.exchange(-1); guide >= 0) {
		GuideVisible = guide != 0;
		changed = true;
	}
	if (gWantedReset.exchange(false))
		changed |= RunInternal(InternalResetScreen, true);
	if (changed)
		SaveConfig();
}

float Deadzone(float v)
{
	constexpr float Dz = 0.15f;
	if (std::fabs(v) < Dz)
		return 0.0f;
	return (v - std::copysign(Dz, v)) / (1.0f - Dz);
}

/** Right stick: moves the screen; the grips change what it adjusts. */
void MoveScreen(int layer, XrVector2f stick, float dt)
{
	const float x = Deadzone(stick.x), y = Deadzone(stick.y);
	ScreenParams &s = CurrentScreen();
	if (x == 0.0f && y == 0.0f) {
		// Let go close to the front: the board turns back into its notch.
		if (s.spin != 0.0f && std::abs(s.spin) < 0.12f) {
			s.spin = 0.0f;
			gMapper.screenDirty = true;
		}
		return;
	}
	const float sizeRate = gScreenMode == ModeRetroPC ? 0.4f : gScreenMode == ModeDiorama ? 0.5f : 1.0f; // finer moves for the small PC
	switch (layer) {
	case LayerBase: // orbit around the player, raise / lower
		s.yaw -= x * dt * 0.9f;
		s.height += y * dt * 0.6f * sizeRate;
		break;
	case LayerLeftGrip: // push away / pull closer, resize
		s.distance += y * dt * 1.2f * sizeRate;
		s.width *= 1.0f + x * dt * 0.8f;
		break;
	case LayerRightGrip: // tilt; curvature (screens) or turning the table (diorama)
		s.pitch += y * dt * 0.7f;
		if (gScreenMode == ModeDiorama)
			s.spin -= x * dt * 1.4f;
		else
			s.curve *= 1.0f + x * dt * 1.2f;
		break;
	default:
		return;
	}
	ClampScreen(s);
	gMapper.screenDirty = true;
}

// ---------------------------------------------------------------------------
// Diorama layout: board on the table, menus floating around it
// ---------------------------------------------------------------------------
enum DioQuadId { QuadFull = 0, QuadMain, QuadSheet, QuadLeft, QuadRight, QuadMap, QuadCount };
static_assert(QuadCount == PanelCount);
/** How far each window has swung open (0..1). */
float gWingOpen[2] = {};
float gMapOpen = 0;

void UpdateWings(const Xr &xr, float time)
{
	static float last = 0;
	const float dt = std::max(0.0f, std::min(0.05f, time - last));
	last = time;
	for (int i = 0; i < 2; i++) {
		const bool open = xr.dioValid && (i == 0 ? xr.dioLeft : xr.dioRight).w > 0;
		gWingOpen[i] = open ? std::min(1.0f, gWingOpen[i] + dt / 0.22f) : 0.0f;
	}
	gMapOpen = xr.dioValid && xr.dioMap.w > 0 ? std::min(1.0f, gMapOpen + dt / 0.18f) : 0.0f;
}

struct DioQuad {
	bool active = false;
	XrPosef pose {};
	float w = 0, h = 0;
	PanelRect src;
};

XrPosef PoseMul(const XrPosef &a, const XrPosef &b)
{
	XrPosef r;
	r.orientation = QuatMul(a.orientation, b.orientation);
	const Vec3 p = Rotate(a.orientation, { b.position.x, b.position.y, b.position.z });
	r.position = { a.position.x + p.x, a.position.y + p.y, a.position.z + p.z };
	return r;
}

BoardGeom CurrentBoard(const Xr &xr)
{
	const int bw = xr.boardW > 0 ? xr.boardW : std::max(1, xr.game.width);
	const int bh = xr.boardH > 0 ? xr.boardH : std::max(1, xr.game.height * 3 / 4);
	return ComputeBoard(gScreens[ModeDiorama], bw, bh);
}

/** A panel moved by hand hangs straight: it keeps where it looks, without the hand's tilt. */
XrPosef Straight(XrPosef p)
{
	const Vec3 f = Rotate(p.orientation, { 0, 0, 1 });
	const float yaw = std::atan2(f.x, f.z), pitch = -std::asin(std::max(-1.0f, std::min(1.0f, f.y)));
	const XrQuaternionf qy { 0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f) };
	const XrQuaternionf qx { std::sin(pitch * 0.5f), 0, 0, std::cos(pitch * 0.5f) };
	p.orientation = QuatMul(qy, qx);
	return p;
}

void DioramaQuads(const Xr &xr, DioQuad q[QuadCount])
{
	for (int i = 0; i < QuadCount; i++)
		q[i] = DioQuad {};
	if (!xr.gameHasImage)
		return;
	const ScreenParams &sp = gScreens[ModeDiorama];
	const BoardGeom g = CurrentBoard(xr);
	const float k = g.W / 0.9f;
	const XrPosef boardPose = ScreenFramePose(sp, { 0, 0, -sp.distance });
	auto place = [&](DioQuad &d, const PanelRect &src, Vec3 local, float yaw, float pitch, float metresPerPixel) {
		PanelRect r = src;
		const int x1 = std::min(r.x + r.w, xr.game.width), y1 = std::min(r.y + r.h, xr.game.height);
		r.x = std::max(0, r.x);
		r.y = std::max(0, r.y);
		r.w = x1 - r.x;
		r.h = y1 - r.y;
		if (r.w <= 0 || r.h <= 0)
			return;
		const XrQuaternionf qy { 0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f) };
		const XrQuaternionf qx { std::sin(pitch * 0.5f), 0, 0, std::cos(pitch * 0.5f) };
		XrPosef lp;
		lp.orientation = QuatMul(qy, qx);
		lp.position = { local.x, local.y, local.z };
		d.active = true;
		d.pose = PoseMul(boardPose, lp);
		d.src = r;
		d.w = r.w * metresPerPixel;
		d.h = r.h * metresPerPixel;
	};
	if (!xr.dioValid) {
		place(q[QuadFull], PanelRect { 0, 0, xr.game.width, xr.game.height }, { 0, 0.42f * k, -g.D * 0.2f }, 0.0f, -0.12f, 0.0014f * k);
		return;
	}
	// Behind the board: the main panel (life, mana, belt) stands at the far
	// edge and the menu sheet (transparent where nothing is open) above it.
	// Either can be moved by hand (right grip while pointing at it).
	// The board turns on its centre; the panels keep facing the viewer, behind the turned board.
	const float backZ = -0.5f * (std::abs(g.W * std::sin(g.spin)) + std::abs(g.D * std::cos(g.spin)));
	const float mainScale = 0.00095f * k;
	const float mainH = xr.dioMain.h * mainScale;
	place(q[QuadMain], xr.dioMain, { 0, 0.02f * k + mainH * 0.5f, backZ - 0.04f * k }, 0.0f, -0.1f, mainScale);
	if (q[QuadMain].active && gPanelCustom[QuadMain])
		q[QuadMain].pose = PoseMul(boardPose, Straight(gPanelPose[QuadMain]));
	if (!q[QuadMain].active)
		return;
	// Everything else hangs on the main panel: the sheet above it, the open
	// windows as two wings beside it, turned to the viewer like an altarpiece.
	auto attach = [&](DioQuad &d, const PanelRect &src, Vec3 local, float yaw, float scale) {
		if (src.w <= 0 || src.h <= 0)
			return;
		place(d, src, { 0, 0, 0 }, 0.0f, 0.0f, scale);
		XrPosef lp;
		lp.orientation = { 0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f) };
		lp.position = { local.x, local.y, local.z };
		d.pose = PoseMul(q[QuadMain].pose, lp);
	};
	const float sheetScale = 0.00135f * k;
	const float middle = xr.game.width * 0.5f;
	// One pixel in from the rim: the picture's next rows belong to other panels.
	PanelRect sheet = xr.dioSheet;
	if (sheet.w > 2 && sheet.h > 2)
		sheet = { sheet.x + 1, sheet.y + 1, sheet.w - 2, sheet.h - 2 };
	attach(q[QuadSheet], sheet, { (xr.dioSheet.x + xr.dioSheet.w * 0.5f - middle) * sheetScale, mainH * 0.5f + 0.03f * k + xr.dioSheet.h * sheetScale * 0.5f, 0 }, 0.0f, sheetScale);
	for (int i = 0; i < 2; i++) {
		const PanelRect &r = i == 0 ? xr.dioLeft : xr.dioRight;
		const float scale = 0.00118f * k, side = i == 0 ? -1.0f : 1.0f;
		const float ease = 1.0f - (1.0f - gWingOpen[i]) * (1.0f - gWingOpen[i]);
		const float turn = 0.55f + 1.0f * (1.0f - ease);
		const float half = r.w * scale * 0.5f, hinge = xr.dioMain.w * mainScale * 0.5f + 0.035f * k;
		attach(q[QuadLeft + i], r, { side * (hinge + half * std::cos(turn)), r.h * scale * 0.5f - mainH * 0.5f, half * std::sin(turn) }, -side * turn, scale);
	}
	// The automap floats at the left of the table, turned to the viewer; it
	// stays where it is put, apart from the other panels.
	if (xr.dioMap.w > 0) {
		const float ease = 1.0f - (1.0f - gMapOpen) * (1.0f - gMapOpen);
		place(q[QuadMap], xr.dioMap, { -0.80f * k, 0.30f * k, -0.02f * k }, 0.70f, -0.08f, 0.00085f * k * gMapSize * (0.85f + 0.15f * ease));
	}
	for (int i = QuadSheet; i < QuadCount; i++)
		if (q[i].active && gPanelCustom[i])
			q[i].pose = PoseMul(boardPose, Straight(gPanelPose[i]));
}

XrPosef PoseInverse(const XrPosef &p)
{
	XrPosef r;
	r.orientation = { -p.orientation.x, -p.orientation.y, -p.orientation.z, p.orientation.w };
	const Vec3 t = Rotate(r.orientation, { -p.position.x, -p.position.y, -p.position.z });
	r.position = { t.x, t.y, t.z };
	return r;
}

/**
 * Where the right controller points, in game frame pixels.
 * onBoard is set when it lands on the diorama board (not on a floating menu).
 */
bool PointerToFrame(const Xr &xr, const XrPosef &aim, float &px, float &py, float &dist, bool &onBoard, int *hitQuad = nullptr)
{
	onBoard = false;
	if (hitQuad != nullptr)
		*hitQuad = -1;
	const int gw = gGameW.load(), gh = gGameH.load();
	if (gScreenMode != ModeDiorama) {
		float u, v;
		if (!PointOnScreen(aim, u, v, dist))
			return false;
		px = u * gw;
		py = v * gh;
		return true;
	}
	const Vec3 o { aim.position.x, aim.position.y, aim.position.z };
	const Vec3 d = Rotate(aim.orientation, { 0, 0, -1 });
	bool found = false;
	float best = 1e9f;
	DioQuad quads[QuadCount];
	DioramaQuads(xr, quads);
	for (const DioQuad &q : quads) {
		if (!q.active)
			continue;
		const Mat4 inv = InvertRigid(FromPose(q.pose));
		const Vec3 lo = TransformPoint(inv, o), ld = TransformDir(inv, d);
		if (std::fabs(ld.z) < 1e-5f)
			continue;
		const float t = -lo.z / ld.z;
		if (t <= 0 || t >= best)
			continue;
		const Vec3 p = lo + ld * t;
		const float su = p.x / q.w + 0.5f, sv = 0.5f - p.y / q.h;
		if (su < 0 || su > 1 || sv < 0 || sv > 1)
			continue;
		const float qx = q.src.x + su * q.src.w, qy = q.src.y + sv * q.src.h;
		if (&q == &quads[QuadSheet]) {
			// Only menu pixels catch the pointer; the board shows through the rest.
			const int ix = static_cast<int>(qx), iy = static_cast<int>(qy);
			if (ix < 0 || iy < 0 || ix >= xr.boardW || iy >= xr.boardH || xr.sheetMask.empty() || xr.sheetMask[static_cast<size_t>(iy) * xr.boardW + ix] == 0)
				continue;
		}
		best = t;
		px = qx;
		py = &q == &quads[QuadMain] && xr.dioMainShift > 0 ? std::max(qy - xr.dioMainShift, static_cast<float>(q.src.y - xr.dioMainShift + MainStrip::rows)) : qy;
		found = true;
		if (hitQuad != nullptr)
			*hitQuad = static_cast<int>(&q - quads);
	}
	if (xr.dioValid) {
		const BoardGeom g = CurrentBoard(xr);
		const Mat4 inv = InvertRigid(g.board);
		const Vec3 lo = TransformPoint(inv, o), ld = TransformDir(inv, d);
		if (std::fabs(ld.y) > 1e-5f) {
			const float t = -lo.y / ld.y;
			if (t > 0 && t < best) {
				const Vec3 p = lo + ld * t;
				const float u = p.x / g.W + 0.5f, v = p.z / g.D + 0.5f;
				if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
					best = t;
					px = u * g.bw;
					py = v * g.bh;
					onBoard = true;
					found = true;
					if (hitQuad != nullptr)
						*hitQuad = -1;
				}
			}
		}
	}
	if (found) {
		dist = best;
		px = std::max(0.0f, std::min(px, gw - 1.0f));
		py = std::max(0.0f, std::min(py, gh - 1.0f));
	}
	return found;
}

float gCursorBoardX = -1, gCursorBoardY = -1;
float gTipGlow = 1.0f;

void UpdateDiorama(Xr &xr)
{
	std::lock_guard<std::mutex> lock(gDioMutex);
	if (gDioSeq == xr.dioSeq)
		return;
	xr.dioSeq = gDioSeq;
	DioramaFrame &f = gDioShared;
	xr.dioValid = f.valid;
	if (!f.valid || f.boardW <= 0 || f.boardH <= 0) {
		xr.dioValid = false;
		return;
	}
	xr.dioTown = f.town;
	xr.dioMain = f.mainPanel;
	xr.dioSheet = f.sheet;
	xr.dioLeft = f.left;
	xr.dioRight = f.right;
	// ... and the automap below that.
	xr.dioMap = f.map.empty() || f.stripRows == 0 ? PanelRect {} : PanelRect { 0, gGameH.load() + f.mainPanel.h + 1, f.boardW, f.boardH - 2 };
	// SubmitFrame appends the main panel (flask tops included) below the picture.
	xr.dioMainShift = f.stripRows > 0 ? f.mainPanel.h : 0;
	xr.dioMain.y += xr.dioMainShift;
	if (xr.dioMainShift > 0) { // without the row that touches the picture above it
		xr.dioMain.y++;
		xr.dioMain.h--;
	}
	xr.sheetMask.swap(f.sheetMask);
	xr.boardW = f.boardW;
	xr.boardH = f.boardH;
	DioramaTextures &t = xr.dioTex;
	auto makeTex = [](GLuint &id, GLenum format, int w, int h, GLint filter) {
		glGenTextures(1, &id);
		glBindTexture(GL_TEXTURE_2D, id);
		glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == GL_LINEAR_MIPMAP_LINEAR ? GL_LINEAR : filter);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	};
	if (t.board == 0 || xr.boardTexW != f.boardW || xr.boardTexH != f.boardH) {
		if (t.board != 0)
			glDeleteTextures(1, &t.board);
		const int levels = 1 + static_cast<int>(std::floor(std::log2(static_cast<float>(std::max(f.boardW, f.boardH)))));
		glGenTextures(1, &t.board);
		glBindTexture(GL_TEXTURE_2D, t.board);
		glTexStorage2D(GL_TEXTURE_2D, levels, GL_SRGB8_ALPHA8, f.boardW, f.boardH);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		xr.boardTexW = f.boardW;
		xr.boardTexH = f.boardH;
	}
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glBindTexture(GL_TEXTURE_2D, t.board);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.boardW, f.boardH, GL_RGBA, GL_UNSIGNED_BYTE, f.board.data());
	glGenerateMipmap(GL_TEXTURE_2D);
	if (t.atlasA == 0) {
		makeTex(t.atlasA, GL_R8, t.atlasW, t.atlasH, GL_NEAREST);
		makeTex(t.atlasB, GL_R8, t.atlasW, t.atlasH, GL_NEAREST);
		makeTex(t.palette, GL_SRGB8_ALPHA8, 256, 1, GL_NEAREST);
	}
	glBindTexture(GL_TEXTURE_2D, t.palette);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, f.palette);
	if (f.atlasH > 0 && f.atlasW == t.atlasW) {
		const int rows = std::min(f.atlasH, t.atlasH);
		glBindTexture(GL_TEXTURE_2D, t.atlasA);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.atlasW, rows, GL_RED, GL_UNSIGNED_BYTE, f.atlasA.data());
		glBindTexture(GL_TEXTURE_2D, t.atlasB);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.atlasW, rows, GL_RED, GL_UNSIGNED_BYTE, f.atlasB.data());
	}
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glBindTexture(GL_TEXTURE_2D, 0);
	xr.standees.clear();
	for (const Standee &st : f.standees)
		xr.standees.push_back({ st.kind, st.footX, st.footY, st.ax, st.ay, st.aw, st.ah, st.footInRegionX, st.footInRegionY, st.height, st.roofStart, st.flags, st.roofShift, st.light, st.lift });
	xr.hero.valid = f.heroValid;
	for (int i = 0; i < 4; i++)
		xr.hero.box[i] = f.heroBox[i];
	xr.hero.footY = f.heroY;
	xr.hero.lift = f.heroLift;

	// Dungeon pieces: upload the kit when it changes; instances and light every frame.
	DioramaDungeon &dun = xr.dungeon;
	dun.active = f.dungeonMesh != nullptr && f.dungeonLight.size() == 112 * 112 && f.lightTables.size() == 16 * 256;
	if (dun.active) {
		const DungeonMesh &m = *f.dungeonMesh;
		dun.originX = f.originX;
		dun.originY = f.originY;
		auto nearest = [] {
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		};
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		if (dun.vao == 0) {
			glGenVertexArrays(1, &dun.vao);
			glGenBuffers(1, &dun.vbo);
			glGenBuffers(1, &dun.instanceVbo);
			glBindVertexArray(dun.vao);
			glBindBuffer(GL_ARRAY_BUFFER, dun.vbo);
			glEnableVertexAttribArray(0);
			glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, nullptr);
			glEnableVertexAttribArray(1);
			glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, reinterpret_cast<void *>(12));
			glBindBuffer(GL_ARRAY_BUFFER, dun.instanceVbo);
			glEnableVertexAttribArray(2);
			glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
			glVertexAttribDivisor(2, 1);
			glBindVertexArray(0);
			glGenTextures(1, &dun.light);
			glBindTexture(GL_TEXTURE_2D, dun.light);
			glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8UI, 112, 112);
			nearest();
			glGenTextures(1, &dun.table);
			glBindTexture(GL_TEXTURE_2D, dun.table);
			glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8UI, 256, 16);
			nearest();
		}
		if (dun.version != f.dungeonMeshVersion) {
			dun.version = f.dungeonMeshVersion;
			glBindBuffer(GL_ARRAY_BUFFER, dun.vbo);
			glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m.vertices.size() * sizeof(float)), m.vertices.data(), GL_STATIC_DRAW);
			if (dun.atlas != 0)
				glDeleteTextures(1, &dun.atlas);
			glGenTextures(1, &dun.atlas);
			glBindTexture(GL_TEXTURE_2D, dun.atlas);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, m.atlasW, m.atlasH, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, m.atlas.data());
			nearest();
			if (dun.top != 0)
				glDeleteTextures(1, &dun.top);
			glGenTextures(1, &dun.top);
			glBindTexture(GL_TEXTURE_2D, dun.top);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16UI, DungeonMesh::topN, DungeonMesh::topN, 0, GL_RG_INTEGER, GL_UNSIGNED_SHORT, m.top.data());
			nearest();
		}
		glBindTexture(GL_TEXTURE_2D, dun.light);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 112, 112, GL_RED_INTEGER, GL_UNSIGNED_BYTE, f.dungeonLight.data());
		glBindTexture(GL_TEXTURE_2D, dun.table);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 16, GL_RED_INTEGER, GL_UNSIGNED_BYTE, f.lightTables.data());
		glBindTexture(GL_TEXTURE_2D, 0);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		// Group the instances by the triangles they show.
		std::map<int, std::pair<int, std::vector<float>>> groups;
		auto add = [&](const DungeonRange &range, const DungeonInstance &inst) {
			if (range.count == 0)
				return;
			auto &group = groups[range.first];
			group.first = range.count;
			group.second.push_back(static_cast<float>(inst.x));
			group.second.push_back(static_cast<float>(inst.y));
		};
		for (const DungeonInstance &inst : f.dungeon) {
			if (inst.piece >= m.pieces.size())
				continue;
			const DungeonPiece &piece = m.pieces[inst.piece];
			add(piece.fixed, inst);
			for (int k = 0; k < 2; k++)
				if (inst.leaf[k] != LeafNone)
					add(piece.leaf[k][inst.leaf[k] == LeafOpen ? 1 : 0], inst);
		}
		std::vector<float> at;
		dun.batches.clear();
		for (const auto &[first, group] : groups) {
			dun.batches.push_back({ first, group.first, static_cast<int>(at.size() / 2), static_cast<int>(group.second.size() / 2) });
			at.insert(at.end(), group.second.begin(), group.second.end());
		}
		glBindBuffer(GL_ARRAY_BUFFER, dun.instanceVbo);
		glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(at.size() * sizeof(float)), at.data(), GL_STREAM_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	}

	// Town buildings: upload the models and their picture when they change.
	DioramaTown &town = xr.town;
	town.active = f.townMesh != nullptr;
	if (f.townMesh != nullptr) {
		town.originX = f.originX;
		town.originY = f.originY;
		if (town.version != f.townMeshVersion) {
			const TownMesh &m = *f.townMesh;
			town.version = f.townMeshVersion;
			town.houses = m.houses;
			if (town.vao == 0) {
				glGenVertexArrays(1, &town.vao);
				glGenBuffers(1, &town.vbo);
				glGenBuffers(1, &town.ibo);
				glBindVertexArray(town.vao);
				glBindBuffer(GL_ARRAY_BUFFER, town.vbo);
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, town.ibo);
				glEnableVertexAttribArray(0);
				glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, nullptr);
				glEnableVertexAttribArray(1);
				glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<void *>(16));
				glEnableVertexAttribArray(2);
				glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<void *>(24));
				glBindVertexArray(0);
			}
			glBindVertexArray(town.vao);
			glBindBuffer(GL_ARRAY_BUFFER, town.vbo);
			glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m.vertices.size() * sizeof(float)), m.vertices.data(), GL_STATIC_DRAW);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, town.ibo);
			glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(m.indices.size() * sizeof(uint32_t)), m.indices.data(), GL_STATIC_DRAW);
			glBindVertexArray(0);
			town.indexCount = static_cast<int>(m.indices.size());
			if (town.atlas != 0)
				glDeleteTextures(1, &town.atlas);
			glGenTextures(1, &town.atlas);
			glBindTexture(GL_TEXTURE_2D, town.atlas);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, m.atlasW, m.atlasH, 0, GL_RG, GL_UNSIGNED_BYTE, m.atlas.data());
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			glBindTexture(GL_TEXTURE_2D, 0);
			if (town.top != 0)
				glDeleteTextures(1, &town.top);
			town.top = 0;
			if (m.topN > 0) {
				glGenTextures(1, &town.top);
				glBindTexture(GL_TEXTURE_2D, town.top);
				glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_R16UI, m.topN, m.topN, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, m.top.data());
				glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				glBindTexture(GL_TEXTURE_2D, 0);
				town.topRes = TownMesh::topRes;
			}
		}
	}
}

void UpdateInput(Xr &xr, XrTime time)
{
	SetBoardTurn(gScreens[ModeDiorama].spin);
	XrActiveActionSet active { xr.actionSet, XR_NULL_PATH };
	XrActionsSyncInfo sync { XR_TYPE_ACTIONS_SYNC_INFO };
	sync.countActiveActionSets = 1;
	sync.activeActionSets = &active;
	xrSyncActions(xr.session, &sync);

	for (auto &hand : xr.hands) {
		XrSpaceLocation loc { XR_TYPE_SPACE_LOCATION };
		hand.aimValid = XR_SUCCEEDED(xrLocateSpace(hand.aimSpace, xr.local, time, &loc))
		    && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
		if (hand.aimValid)
			hand.aim = loc.pose;
	}

	const XrVector2f ls = GetVec2(xr, xr.leftStick);
	const XrVector2f rs = GetVec2(xr, xr.rightStick);
	Mapper &m = gMapper;
	auto analog = [&](int i, float v) { return m.down[i] ? v > 0.35f : v > 0.6f; };
	bool down[InputCount] = {};
	down[InLeftTrigger] = analog(InLeftTrigger, GetFloat(xr, xr.leftTrigger));
	down[InRightTrigger] = analog(InRightTrigger, GetFloat(xr, xr.rightTrigger));
	down[InLeftGrip] = analog(InLeftGrip, GetFloat(xr, xr.leftGrip));
	down[InRightGrip] = analog(InRightGrip, GetFloat(xr, xr.rightGrip));
	down[InA] = GetBool(xr, xr.btnA);
	down[InB] = GetBool(xr, xr.btnB);
	down[InX] = GetBool(xr, xr.btnX);
	down[InY] = GetBool(xr, xr.btnY);
	down[InMenu] = GetBool(xr, xr.btnMenu);
	down[InLeftStickClick] = GetBool(xr, xr.leftStickClick);
	down[InRightStickClick] = GetBool(xr, xr.rightStickClick);
	if (gTestHeld.load() != 0 && SDL_GetTicks() < gTestHeldUntil.load()) {
		for (int i = 0; i < InputCount; i++)
			down[i] = down[i] || (gTestHeld.load() >> i & 1) != 0;
	}

	// Grip double tap (two short taps without using it as a modifier) toggles the guide.
	const int gripInput[2] = { InLeftGrip, InRightGrip };
	for (int g = 0; g < 2; g++) {
		const int gi = gripInput[g];
		if (down[gi] && !m.down[gi]) {
			m.gripPressTime[g] = time;
			m.gripUsedAsModifier[g] = false;
			Pulse(xr, g, 0.25f, 12000000);
		} else if (!down[gi] && m.down[gi]) {
			const bool shortTap = time - m.gripPressTime[g] < 300000000 && !m.gripUsedAsModifier[g];
			if (shortTap) {
				if (m.gripTapTime[g] != 0 && time - m.gripTapTime[g] < 450000000) {
					GuideVisible = !GuideVisible;
					m.screenDirty = true;
					m.gripTapTime[g] = 0;
					Pulse(xr, g, 0.6f, 40000000);
				} else {
					m.gripTapTime[g] = time;
				}
			} else {
				m.gripTapTime[g] = 0;
			}
		}
	}

	const int layer = (down[InLeftGrip] ? 1 : 0) | (down[InRightGrip] ? 2 : 0);
	if (layer != m.layer) {
		if (m.layer != LayerBase && layer == LayerBase && m.screenDirty)
			SaveConfig();
		m.layer = layer;
	}

	// Mouse cursor follows the right controller (the ray itself is not drawn).
	PointerTracker &ptr = gPointer;
	const int gw = gGameW.load(), gh = gGameH.load();
	const bool rightStickMoving = std::fabs(rs.x) > 0.15f || std::fabs(rs.y) > 0.15f;
	float hx = 0, hy = 0, dist = 0;
	bool onBoard = false;
	int hitQuad = -1;
	bool hit = xr.hands[1].aimValid && PointerToFrame(xr, xr.hands[1].aim, hx, hy, dist, onBoard, &hitQuad);

	// Diorama: the tip of the stylus in the right hand works on the floating
	// panels directly: near a panel it moves the hand cursor there, touching
	// the panel clicks.
	static bool tipTouching = false;
	bool tipNear = false;
	if (gScreenMode == ModeDiorama && xr.hands[1].aimValid && xr.gameHasImage) {
		const Mat4 aimM = FromPose(xr.hands[1].aim);
		const Vec3 tip = TransformPoint(aimM, { 0, 0, -StylusTip });
		DioQuad quads[QuadCount];
		DioramaQuads(xr, quads);
		float bestZ = 1e9f;
		for (int i = QuadMain; i < QuadCount; i++) {
			const DioQuad &q = quads[i];
			if (!q.active || i == QuadMap) // nothing to press on the map
				continue;
			const Vec3 lp = TransformPoint(InvertRigid(FromPose(q.pose)), tip);
			const float su = lp.x / q.w + 0.5f, sv = 0.5f - lp.y / q.h;
			if (lp.z > 0.03f || lp.z < -0.05f || su < 0 || su > 1 || sv < 0 || sv > 1)
				continue;
			const float qx = q.src.x + su * q.src.w, qy = q.src.y + sv * q.src.h;
			if (i == QuadSheet) {
				const int ix = static_cast<int>(qx), iy = static_cast<int>(qy);
				if (ix < 0 || iy < 0 || ix >= xr.boardW || iy >= xr.boardH || xr.sheetMask.empty() || xr.sheetMask[static_cast<size_t>(iy) * xr.boardW + ix] == 0)
					continue;
			}
			if (std::fabs(lp.z) < bestZ) {
				bestZ = std::fabs(lp.z);
				tipNear = true;
				hit = true;
				onBoard = false;
				hitQuad = i;
				hx = qx;
				hy = i == QuadMain && xr.dioMainShift > 0 ? std::max(qy - xr.dioMainShift, static_cast<float>(q.src.y - xr.dioMainShift + MainStrip::rows)) : qy;
				dist = StylusTip;
				const bool touch = tipTouching ? lp.z < 0.012f : lp.z < 0.004f;
				if (touch && !tipTouching)
					Pulse(xr, 1, 0.5f, 20000000);
				tipTouching = touch;
			}
		}
	}
	if (!tipNear)
		tipTouching = false;
	gTipGlow = tipTouching ? 2.0f : tipNear ? 1.4f : 1.0f;

	// Diorama: right grip on a floating panel grabs it; it follows the hand.
	static int grabQuad = -1;
	static XrPosef grabHand {}, grabPanel {};
	if (gScreenMode == ModeDiorama && xr.hands[1].aimValid) {
		if (down[InRightGrip] && !m.down[InRightGrip] && hit && !onBoard && hitQuad >= QuadMain) {
			DioQuad quads[QuadCount];
			DioramaQuads(xr, quads);
			grabQuad = hitQuad;
			grabHand = xr.hands[1].aim;
			grabPanel = quads[hitQuad].pose;
		}
		if (grabQuad >= 0 && down[InRightGrip]) {
			const XrPosef world = PoseMul(xr.hands[1].aim, PoseMul(PoseInverse(grabHand), grabPanel));
			const XrPosef boardPose = ScreenFramePose(gScreens[ModeDiorama], { 0, 0, -gScreens[ModeDiorama].distance });
			gPanelPose[grabQuad] = PoseMul(PoseInverse(boardPose), world);
			gPanelCustom[grabQuad] = true;
			if (grabQuad == QuadMap && std::fabs(rs.y) > 0.2f) { // held: the right stick sizes the map
				gMapSize = std::max(0.4f, std::min(3.0f, gMapSize * std::exp(rs.y * m.dt * 1.2f)));
				m.gripUsedAsModifier[1] = true;
			}
			const float mx = xr.hands[1].aim.position.x - grabHand.position.x, my = xr.hands[1].aim.position.y - grabHand.position.y, mz = xr.hands[1].aim.position.z - grabHand.position.z;
			if (mx * mx + my * my + mz * mz > 0.0001f)
				m.gripUsedAsModifier[1] = true; // a drag, not a tap
		} else if (grabQuad >= 0) {
			grabQuad = -1;
			SaveConfig();
		}
	}
	gRayHit = hit;
	gRayLength = hit ? dist : 0.6f;
	const bool onMap = hit && hitQuad == QuadMap;
	if (onMap)
		hit = false; // the map can be held, it has nothing to click
	if (hit) {
		ptr.lastX = std::min(hx, gw - 1.0f);
		ptr.lastY = std::min(hy, gh - 1.0f);
		if (!rightStickMoving) // moving the screen must not wake the cursor
			ptr.Push(ptr.lastX, ptr.lastY, time);
	}
	const bool mouseHeld = (m.held[InRightTrigger].mouse != 0 && m.down[InRightTrigger]) || (m.held[InLeftTrigger].mouse != 0 && m.down[InLeftTrigger]);
	const bool gamepadUsed = std::fabs(ls.x) > 0.35f || std::fabs(ls.y) > 0.35f
	    || down[InA] || down[InB] || down[InX] || down[InY] || down[InMenu] || down[InLeftStickClick] || down[InRightStickClick];
	if (!mouseHeld) {
		if (gamepadUsed && layer == LayerBase)
			ptr.mode = false;
		else if (hit && !rightStickMoving && ptr.MovedRecently(gw * 0.015f))
			ptr.mode = true;
	}
	if (tipNear)
		ptr.mode = true; // the stylus on a panel always drives the cursor
	const bool pointing = ptr.mode && hit;
	gRayPointing = pointing;
	gCursorBoardX = -1.0f; // the game's own hand is the cursor (drawn on the board)
	gCursorBoardY = ptr.lastY;
	SetPointerTarget(pointing ? (onBoard ? 1 : 2) : 0);

	InputState in;
	in.pointerMode = pointing;
	if (tipTouching)
		in.mouseLeft = true;
	in.pointerX = static_cast<int>(ptr.lastX);
	in.pointerY = static_cast<int>(ptr.lastY);
	std::vector<ActionEvent> events;
	const bool inGame = gInGame.load();
	bool anyPressed = false;
	for (int i = 0; i < InputCount; i++) {
		if (i == InLeftStick || i == InRightStick || i == InLeftGrip || i == InRightGrip)
			continue;
		if (down[i] && !m.down[i]) {
			anyPressed = true;
			Resolved r = Resolve(layer, i, inGame, pointing || onMap);
			if (onMap && r.mouse != 0)
				r = {};
			if (r.mouse != 0)
				Pulse(xr, 1, 0.3f, 15000000);
			m.held[i] = r;
			if (r.kind == BindKind::Action)
				events.push_back({ r.action, true });
			else if (r.kind == BindKind::Internal)
				m.screenDirty |= RunInternal(r.value, true);
		} else if (!down[i] && m.down[i]) {
			if (m.held[i].kind == BindKind::Action)
				events.push_back({ m.held[i].action, false });
			m.held[i] = {};
		}
		if (!down[i])
			continue;
		const Resolved &h = m.held[i];
		if (h.mouse == 1)
			in.mouseLeft = true;
		else if (h.mouse == 2)
			in.mouseRight = true;
		if (h.kind == BindKind::PadButton)
			in.button[h.value] = true;
		else if (h.kind == BindKind::PadAxis)
			in.axis[h.value] = 1.0f;
	}
	const bool rightStickMoved = std::fabs(rs.x) > 0.3f || std::fabs(rs.y) > 0.3f;
	for (int g = 0; g < 2; g++) {
		if (down[gripInput[g]] && (anyPressed || rightStickMoved || down[gripInput[1 - g]]))
			m.gripUsedAsModifier[g] = true;
	}
	for (int i = 0; i < InputCount; i++)
		m.down[i] = down[i];

	if (grabQuad != QuadMap)
		MoveScreen(layer, rs, m.dt);
	if (m.screenDirty && layer == LayerBase && !rightStickMoved)
		SaveConfig();

	// Left stick always walks; the right stick belongs to the screen. On a
	// turned table, pushing forward still walks away from the viewer.
	float lx = ls.x, ly = ls.y;
	if (gScreenMode == ModeDiorama) {
		const float spin = gScreens[ModeDiorama].spin;
		const float c = std::cos(spin), sn = std::sin(spin);
		lx = ls.x * c + ls.y * sn;
		ly = ls.y * c - ls.x * sn;
	}
	in.axis[SDL_CONTROLLER_AXIS_LEFTX] = lx;
	in.axis[SDL_CONTROLLER_AXIS_LEFTY] = -ly;

	std::lock_guard<std::mutex> lock(gInputMutex);
	gInput = in;
	gActionQueue.insert(gActionQueue.end(), events.begin(), events.end());
}

/** Releases every latched binding (focus lost). */
void ReleaseAllInputs()
{
	Mapper &m = gMapper;
	std::lock_guard<std::mutex> lock(gInputMutex);
	for (int i = 0; i < InputCount; i++) {
		if (m.down[i] && m.held[i].kind == BindKind::Action)
			gActionQueue.push_back({ m.held[i].action, false });
		m.down[i] = false;
		m.held[i] = {};
	}
	m.layer = LayerBase;
	gInput = InputState {};
}

void UploadGameFrame(Xr &xr)
{
	std::lock_guard<std::mutex> lock(gFrameMutex);
	if (gFrameSeq == xr.uploadedSeq || gFrameW == 0)
		return;
	if (xr.game.handle == XR_NULL_HANDLE || xr.game.width != gFrameW || xr.game.height != gFrameH) {
		DestroySwapchain(xr.game);
		xr.gameHasImage = false;
		if (!CreateSwapchain(xr, xr.game, gFrameW, gFrameH))
			return;
	}
	uint32_t index = 0;
	XrSwapchainImageAcquireInfo acq { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
	if (XR_FAILED(xrAcquireSwapchainImage(xr.game.handle, &acq, &index)))
		return;
	XrSwapchainImageWaitInfo wait { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
	wait.timeout = XR_INFINITE_DURATION;
	xrWaitSwapchainImage(xr.game.handle, &wait);
	glBindTexture(GL_TEXTURE_2D, xr.game.images[index].image);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, gFrameW, gFrameH, GL_RGBA, GL_UNSIGNED_BYTE, gFrame.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glBindTexture(GL_TEXTURE_2D, 0);
	XrSwapchainImageReleaseInfo rel { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
	xrReleaseSwapchainImage(xr.game.handle, &rel);
	xr.uploadedSeq = gFrameSeq;
	xr.gameHasImage = true;
}

/** Panel floating above the controller, turned towards the head. */
XrPosef GuidePose(const XrPosef &hand, const XrPosef &head, int handIndex)
{
	Vec3 pos { hand.position.x, hand.position.y + 0.13f, hand.position.z };
	// Nudge outwards so the two panels do not overlap when the hands are close.
	const Vec3 side = Rotate(head.orientation, { 1, 0, 0 });
	pos = pos + side * (handIndex == 0 ? -0.03f : 0.03f);
	const Vec3 d = Vec3 { head.position.x, head.position.y, head.position.z } - pos;
	const float yaw = std::atan2(d.x, d.z);
	const float pitch = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
	const XrQuaternionf qy { 0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f) };
	const XrQuaternionf qx { std::sin(-pitch * 0.5f), 0, 0, std::cos(-pitch * 0.5f) };
	XrQuaternionf q {
		qy.w * qx.x + qy.x * qx.w + qy.y * qx.z - qy.z * qx.y,
		qy.w * qx.y - qy.x * qx.z + qy.y * qx.w + qy.z * qx.x,
		qy.w * qx.z + qy.x * qx.y - qy.y * qx.x + qy.z * qx.w,
		qy.w * qx.w - qy.x * qx.x - qy.y * qx.y - qy.z * qx.z,
	};
	XrPosef p;
	p.orientation = q;
	p.position = { pos.x, pos.y, pos.z };
	return p;
}

void UploadGuide(Xr &xr, GuideAtlas &&built)
{
	xr.guideAtlas = std::move(built);
	GuideAtlas &at = xr.guideAtlas;
	std::vector<uint32_t> flipped(at.pixels.size());
	for (int y = 0; y < at.height; y++)
		std::memcpy(&flipped[static_cast<size_t>(at.height - 1 - y) * at.width], &at.pixels[static_cast<size_t>(y) * at.width], at.width * 4);
	if (xr.guide.handle == XR_NULL_HANDLE && !CreateSwapchain(xr, xr.guide, at.width, at.height))
		return;
	uint32_t index = 0;
	XrSwapchainImageAcquireInfo acq { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
	if (XR_FAILED(xrAcquireSwapchainImage(xr.guide.handle, &acq, &index)))
		return;
	XrSwapchainImageWaitInfo wait { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
	wait.timeout = XR_INFINITE_DURATION;
	xrWaitSwapchainImage(xr.guide.handle, &wait);
	glBindTexture(GL_TEXTURE_2D, xr.guide.images[index].image);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, at.width, at.height, GL_RGBA, GL_UNSIGNED_BYTE, flipped.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glBindTexture(GL_TEXTURE_2D, 0);
	XrSwapchainImageReleaseInfo rel { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
	xrReleaseSwapchainImage(xr.guide.handle, &rel);
	xr.guideReady = true;
	at.pixels.clear();
	at.pixels.shrink_to_fit();
	LOGI("guide ready (%dx%d)", at.width, at.height);
}

void InitGuide(Xr &xr)
{
	GuideAtlas atlas;
	if (!BuildGuideAtlas(gFontRegular, gFontBold, atlas)) {
		LOGE("guide: font not available");
		return;
	}
	UploadGuide(xr, std::move(atlas));
}

// The guide is drawn again when the buttons change, away from the XR thread
// (it takes longer than a frame).
std::atomic<bool> gGuideStale { false };
std::mutex gGuideMutex;
std::unique_ptr<GuideAtlas> gGuideNew; // guarded by gGuideMutex
bool gGuideBuilding = false;           // XR thread only

void RefreshGuide(Xr &xr)
{
	if (!xr.guideReady)
		return;
	if (gGuideBuilding) {
		std::unique_ptr<GuideAtlas> built;
		{
			std::lock_guard<std::mutex> lock(gGuideMutex);
			built = std::move(gGuideNew);
		}
		if (built == nullptr)
			return;
		gGuideBuilding = false;
		if (!built->pixels.empty())
			UploadGuide(xr, std::move(*built));
	}
	if (gGuideStale.exchange(false)) {
		gGuideBuilding = true;
		std::thread([] {
			auto atlas = std::make_unique<GuideAtlas>();
			BuildGuideAtlas(gFontRegular, gFontBold, *atlas);
			std::lock_guard<std::mutex> lock(gGuideMutex);
			gGuideNew = std::move(atlas);
		}).detach();
	}
}

// Test hook "view": the diorama seen by a camera of its own, into vr_view.ppm
// (no headset pose, no passthrough picture of the room).
std::atomic<bool> gViewWanted { false };
float gViewYaw = 0, gViewPitch = 0.7f, gViewDistance = 1.6f, gViewAcross = 0, gViewDeep = 0;

/** Iron and bronze around the open windows and under the main panel (the pictures lie over it). */
void DrawPanelFrames(const Xr &xr, const Scene &s)
{
	if (!xr.gameHasImage || !xr.dioValid)
		return;
	DioQuad quads[QuadCount];
	DioramaQuads(xr, quads);
	const float k = CurrentBoard(xr).W / 0.9f;
	glUseProgram(s.program);
	glEnable(GL_CULL_FACE);
	auto bar = [&](const Mat4 &at, float x, float y, float w, float h, float z, float d, bool bronze) {
		if (bronze)
			DrawBox(s, Mul(at, TranslateScale({ x, y, z }, { w, h, d })), MatMetal, 0.42f, 0.27f, 0.10f);
		else
			DrawBox(s, Mul(at, TranslateScale({ x, y, z }, { w, h, d })), MatMetal, 0.08f, 0.065f, 0.05f);
	};
	auto stud = [&](const Mat4 &at, float x, float y, float size) {
		DrawBox(s, Mul(at, Mul(Translate({ x, y, 0.002f * k }), Mul(RotZ(0.785f), Scale({ size, size, 0.014f * k })))), MatMetal, 0.45f, 0.29f, 0.11f);
	};
	const float iron = 0.012f * k, trim = 0.0035f * k, deep = 0.012f * k;
	for (int i = QuadLeft; i <= QuadMap; i++) {
		const DioQuad &q = quads[i];
		if (!q.active)
			continue;
		const Mat4 at = FromPose(q.pose);
		const float hw = q.w * 0.5f, hh = q.h * 0.5f;
		if (i != QuadMap) // the map is drawn on dark glass
			bar(at, 0, 0, q.w, q.h, -0.008f * k, 0.006f * k, false); // back plate
		for (int side = -1; side <= 1; side += 2) {
			bar(at, side * (hw + trim + iron * 0.5f), 0, iron, q.h + 2 * (iron + trim), -0.002f * k, deep, false);
			bar(at, 0, side * (hh + trim + iron * 0.5f), q.w + 2 * (iron + trim), iron, -0.002f * k, deep, false);
			bar(at, side * (hw + trim * 0.5f), 0, trim, q.h + 2 * trim, 0, deep, true);
			bar(at, 0, side * (hh + trim * 0.5f), q.w + 2 * trim, trim, 0, deep, true);
			for (int v = -1; v <= 1; v += 2)
				stud(at, side * (hw + trim + iron * 0.5f), v * (hh + trim + iron * 0.5f), 0.02f * k);
		}
		// A small crest over the middle.
		stud(at, 0, hh + trim + iron, 0.03f * k);
		DrawBox(s, Mul(at, Mul(Translate({ 0, hh + trim + iron, 0.008f * k }), Mul(RotZ(0.785f), Scale({ 0.011f * k, 0.011f * k, 0.008f * k })))), MatFlame, 0.55f, 0.04f, 0.02f);
	}
	if (const DioQuad &q = quads[QuadMain]; q.active) {
		// The flasks rise over the top edge: the frame holds the bar from below and the sides.
		const Mat4 at = FromPose(q.pose);
		const float px = q.w / std::max(1, q.src.w), hw = q.w * 0.5f, bottom = -q.h * 0.5f, barH = q.h - MainStrip::rows * px;
		bar(at, 0, bottom + barH * 0.5f, q.w, barH, -0.008f * k, 0.006f * k, false);
		bar(at, 0, bottom - trim - iron * 0.5f, q.w + 2 * (iron + trim), iron, -0.002f * k, deep, false);
		bar(at, 0, bottom - trim * 0.5f, q.w + 2 * trim, trim, 0, deep, true);
		for (int side = -1; side <= 1; side += 2) {
			bar(at, side * (hw + trim + iron * 0.5f), bottom + barH * 0.5f, iron, barH, -0.002f * k, deep, false);
			bar(at, side * (hw + trim * 0.5f), bottom + barH * 0.5f, trim, barH, 0, deep, true);
			stud(at, side * (hw + trim + iron * 0.5f), bottom - trim - iron * 0.5f, 0.02f * k);
			stud(at, side * (hw + trim + iron * 0.5f), bottom + barH, 0.02f * k);
		}
	}
}

/** Test view only: the floating panels as textured quads (in the headset they are compositor layers). */
void DrawTestPanels(const Xr &xr, const Scene &s)
{
	static GLuint program = 0, vao = 0;
	if (program == 0) {
		program = glCreateProgram();
		glAttachShader(program, Compile(GL_VERTEX_SHADER, R"(#version 300 es
uniform mat4 uMvp;
uniform vec4 uUv;
out vec2 vUv;
void main() {
	vec2 c = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
	vUv = uUv.xy + c * uUv.zw;
	gl_Position = uMvp * vec4(c - 0.5, 0.0, 1.0);
}
)"));
		glAttachShader(program, Compile(GL_FRAGMENT_SHADER, R"(#version 300 es
precision mediump float;
uniform sampler2D uTex;
in vec2 vUv;
out vec4 oColor;
void main() { oColor = texture(uTex, vUv); }
)"));
		glLinkProgram(program);
		glGenVertexArrays(1, &vao);
	}
	GLuint tex = 0;
	int w = 0, h = 0;
	glGenTextures(1, &tex);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex);
	{
		std::lock_guard<std::mutex> lock(gFrameMutex);
		w = gFrameW;
		h = gFrameH;
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, gFrame.data());
	}
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	DioQuad quads[QuadCount];
	DioramaQuads(xr, quads);
	glUseProgram(program);
	glBindVertexArray(vao);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	for (const DioQuad &q : quads) {
		if (!q.active || w == 0 || h == 0)
			continue;
		const Mat4 mvp = Mul(s.viewProj, Mul(FromPose(q.pose), Scale({ q.w, q.h, 1 })));
		glUniformMatrix4fv(glGetUniformLocation(program, "uMvp"), 1, GL_FALSE, mvp.m);
		glUniform4f(glGetUniformLocation(program, "uUv"), static_cast<float>(q.src.x) / w, static_cast<float>(h - q.src.y - q.src.h) / h, static_cast<float>(q.src.w) / w, static_cast<float>(q.src.h) / h);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	}
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glBindVertexArray(0);
	glDeleteTextures(1, &tex);
}

void RenderTestView(Xr &xr, float time)
{
	if (!gViewWanted.exchange(false))
		return;
	if (gScreenMode != ModeDiorama || !xr.dioValid || xr.dioTex.board == 0 || xr.dioTex.atlasA == 0)
		return;
	constexpr int W = 1200, H = 900;
	GLuint fbo = 0, colour = 0, depth = 0;
	glGenFramebuffers(1, &fbo);
	glGenRenderbuffers(1, &colour);
	glGenRenderbuffers(1, &depth);
	glBindRenderbuffer(GL_RENDERBUFFER, colour);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_SRGB8_ALPHA8, W, H);
	glBindRenderbuffer(GL_RENDERBUFFER, depth);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colour);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
	glViewport(0, 0, W, H);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glDepthMask(GL_TRUE);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	glClearColor(0.02f, 0.025f, 0.03f, 1.0f);
	glClearDepthf(1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	Scene &s = xr.scene;
	const BoardGeom g = CurrentBoard(xr);
	const Mat4 camera = Mul(g.board, Mul(RotY(gViewYaw - g.spin), Mul(Translate({ gViewAcross, 0, gViewDeep }), Mul(RotX(-gViewPitch), Translate({ 0, 0, gViewDistance })))));
	const XrFovf fov { -0.42f, 0.42f, 0.325f, -0.325f };
	s.viewProj = Mul(Projection(fov, 0.05f, 100.0f), InvertRigid(camera));
	const Vec3 eye = TransformPoint(camera, { 0, 0, 0 });
	glUseProgram(s.program);
	glUniform3f(s.uEye, eye.x, eye.y, eye.z);
	SetLights(s, time);
	glUniform1f(s.uFog, 0.0f);
	glUniform3f(s.uAmbient, 0.30f, 0.28f, 0.25f);
	DrawPanelFrames(xr, s);
	DrawDiorama(s, g, xr.dioTex, xr.standees, eye, time, xr.town, xr.hero, xr.dungeon);
	DrawTestPanels(xr, s);
	// Point at a spot of every panel, as the right controller would.
	DioQuad quads[QuadCount];
	DioramaQuads(xr, quads);
	for (int i = 0; i < QuadCount; i++) {
		if (!quads[i].active)
			continue;
		const DioQuad &q = quads[i];
		XrPosef from = q.pose, local {};
		local.orientation.w = 1;
		local.position = { -0.25f * q.w, -0.1f * q.h, 0.4f };
		from = PoseMul(q.pose, local);
		float px = -1, py = -1, dist = 0;
		bool onBoard = false;
		int hit = -1;
		const bool found = PointerToFrame(xr, from, px, py, dist, onBoard, &hit);
		LOGI("test: panel %d src %d,%d %dx%d at 25%%,60%% -> found %d panel %d board %d pixel %.0f,%.0f", i, q.src.x, q.src.y, q.src.w, q.src.h, found ? 1 : 0, hit, onBoard ? 1 : 0, px, py);
	}
	std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteRenderbuffers(1, &colour);
	glDeleteRenderbuffers(1, &depth);
	if (std::FILE *f = std::fopen((paths::PrefPath() + "vr_view.ppm").c_str(), "wb"); f != nullptr) {
		std::fprintf(f, "P6\n%d %d\n255\n", W, H);
		std::vector<uint8_t> row(W * 3);
		for (int y = H - 1; y >= 0; y--) {
			for (int x = 0; x < W; x++)
				for (int c = 0; c < 3; c++)
					row[x * 3 + c] = rgba[(static_cast<size_t>(y) * W + x) * 4 + c];
			std::fwrite(row.data(), 1, row.size(), f);
		}
		std::fclose(f);
	}
}

void RenderEye(Xr &xr, Swapchain &sc, const XrView &view, bool foreground, float time)
{
	uint32_t index = 0;
	XrSwapchainImageAcquireInfo acq { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
	if (XR_FAILED(xrAcquireSwapchainImage(sc.handle, &acq, &index)))
		return;
	XrSwapchainImageWaitInfo wait { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
	wait.timeout = XR_INFINITE_DURATION;
	xrWaitSwapchainImage(sc.handle, &wait);

	Scene &s = xr.scene;
	// Every swapchain image keeps its own framebuffer and each eye layer its own
	// depth, so no attachment is ever switched between the two eyes.
	if (sc.fbos.size() != sc.images.size()) {
		if (sc.depth == 0) {
			glGenRenderbuffers(1, &sc.depth);
			glBindRenderbuffer(GL_RENDERBUFFER, sc.depth);
			if (s.rbStorageMs != nullptr)
				s.rbStorageMs(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, sc.width, sc.height);
			else
				glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, sc.width, sc.height);
			glBindRenderbuffer(GL_RENDERBUFFER, 0);
		}
		sc.fbos.assign(sc.images.size(), 0);
		glGenFramebuffers(static_cast<GLsizei>(sc.fbos.size()), sc.fbos.data());
		for (size_t i = 0; i < sc.fbos.size(); i++) {
			glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[i]);
			if (s.fbTexMs != nullptr)
				s.fbTexMs(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[i].image, 0, 4);
			else
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[i].image, 0);
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, sc.depth);
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[index]);
	glViewport(0, 0, sc.width, sc.height);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glDepthMask(GL_TRUE);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	const bool diorama = gScreenMode == ModeDiorama;
	if (foreground || (diorama && xr.passthroughRunning))
		glClearColor(0, 0, 0, 0);
	else
		glClearColor(0.006f, 0.003f, 0.003f, 1.0f);
	glClearDepthf(1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	const Mat4 proj = Projection(view.fov, 0.05f, 100.0f);
	const Mat4 viewMat = InvertRigid(FromPose(view.pose));
	s.viewProj = Mul(proj, viewMat);
	glUseProgram(s.program);
	glUniform3f(s.uEye, view.pose.position.x, view.pose.position.y, view.pose.position.z);
	gDeskCandleOn = gScreenMode == ModeRetroPC && xr.gameHasImage;
	if (gDeskCandleOn)
		gDeskCandle = DeskCandleWorld(CurrentScreen(), static_cast<float>(xr.game.width) / static_cast<float>(xr.game.height));
	SetLights(s, time);
	if (diorama) {
		// Real room behind: no fog, soft ambient light on the board.
		glUniform1f(s.uFog, xr.passthroughRunning ? 0.0f : 0.21f);
		glUniform3f(s.uAmbient, 0.30f, 0.28f, 0.25f);
	}

	if (!foreground && diorama) {
		if (!xr.passthroughRunning)
			DrawRoom(s, time);
		if (xr.dioValid && xr.dioTex.board != 0 && xr.dioTex.atlasA != 0) {
			const Vec3 head = xr.headOk ? xr.head : Vec3 { view.pose.position.x, view.pose.position.y, view.pose.position.z };
			DrawPanelFrames(xr, s);
			DrawDiorama(s, CurrentBoard(xr), xr.dioTex, xr.standees, head, time, xr.town, xr.hero, xr.dungeon);
		}
	} else if (!foreground) {
		DrawRoom(s, time);
		if (xr.gameHasImage) {
			const float aspect = static_cast<float>(xr.game.width) / static_cast<float>(xr.game.height);
			if (gScreenMode == ModeRetroPC)
				DrawRetroPC(s, CurrentScreen(), aspect, time);
			else
				DrawScreenFrame(s, CurrentScreen(), aspect);
		}
	} else {
		for (int h = 0; h < 2; h++) {
			const Hand &hand = xr.hands[h];
			if (!hand.aimValid)
				continue;
			const Mat4 m = FromPose(hand.aim);
			DrawDemonHand(s, m, h == 1, h == 1 ? gTipGlow : 1.0f, { view.pose.position.x, view.pose.position.y, view.pose.position.z });
			if (h == 1 && GuideVisible) {
				// Aim ray from the stylus tip: visible only while the control guide
				// is shown; the cursor works either way.
				const float len = std::max(0.0f, (gRayHit ? gRayLength : 0.6f) - StylusTip);
				const float glow = gRayPointing ? 1.0f : 0.35f;
				DrawBox(s, Mul(m, TranslateScale({ 0, 0, -StylusTip - len * 0.5f }, { 0.003f, 0.003f, len })), MatFlame, 0.9f * glow, 0.10f * glow, 0.04f * glow);
			}
		}
	}

	// Depth is never needed after the pass; let tiled GPUs skip storing it.
	const GLenum discard[] = { GL_DEPTH_ATTACHMENT };
	glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, discard);
	glFlush();
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	XrSwapchainImageReleaseInfo rel { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
	xrReleaseSwapchainImage(sc.handle, &rel);
}


void FinishActivity()
{
	if (gVm == nullptr || gActivity == nullptr)
		return;
	JNIEnv *env = nullptr;
	if (gVm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK)
		gVm->AttachCurrentThread(&env, nullptr);
	jclass cls = env->GetObjectClass(gActivity);
	jmethodID finish = env->GetMethodID(cls, "finish", "()V");
	env->CallVoidMethod(gActivity, finish);
}

void XrThread()
{
	JNIEnv *threadEnv = nullptr;
	gVm->AttachCurrentThread(&threadEnv, nullptr);
	Xr xr;
	if (!InitXr(xr)) {
		LOGE("OpenXR init failed; staying in flat mode");
		gVm->DetachCurrentThread();
		return;
	}
	LoadConfig();
	InitGuide(xr);
	const auto startTime = std::chrono::steady_clock::now();
	while (!gQuit) {
		PollEvents(xr);
		if (!xr.running) {
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			continue;
		}
		XrFrameWaitInfo waitInfo { XR_TYPE_FRAME_WAIT_INFO };
		XrFrameState frame { XR_TYPE_FRAME_STATE };
		if (XR_FAILED(xrWaitFrame(xr.session, &waitInfo, &frame)))
			continue;
		XrFrameBeginInfo beginInfo { XR_TYPE_FRAME_BEGIN_INFO };
		xrBeginFrame(xr.session, &beginInfo);

		gActive = true;
		gMapper.dt = std::min(0.1f, static_cast<float>(frame.predictedDisplayPeriod) * 1e-9f);
		const float sceneTime = std::chrono::duration<float>(std::chrono::steady_clock::now() - startTime).count();
		RunMenuRequests();
		RefreshGuide(xr);
		if (xr.state == XR_SESSION_STATE_FOCUSED) {
			UpdateInput(xr, frame.predictedDisplayTime);
		} else {
			// System menu / headset off: release everything.
			ReleaseAllInputs();
			for (auto &hand : xr.hands)
				hand.aimValid = false;
		}
		UploadGameFrame(xr);
		UpdateDiorama(xr);
		SetPassthrough(xr, gScreenMode == ModeDiorama);
		{
			XrSpaceLocation headLoc { XR_TYPE_SPACE_LOCATION };
			xr.headOk = XR_SUCCEEDED(xrLocateSpace(xr.view, xr.local, frame.predictedDisplayTime, &headLoc))
			    && (headLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
			if (xr.headOk)
				xr.head = { headLoc.pose.position.x, headLoc.pose.position.y, headLoc.pose.position.z };
		}

		std::vector<const XrCompositionLayerBaseHeader *> layers;
		XrCompositionLayerPassthroughFB ptLayer { XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB };
		XrCompositionLayerQuad dioLayers[QuadCount];
		for (XrCompositionLayerQuad &q : dioLayers)
			q = { XR_TYPE_COMPOSITION_LAYER_QUAD };
		XrCompositionLayerProjection bg { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
		XrCompositionLayerProjection fg { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
		XrCompositionLayerProjectionView bgViews[2] {};
		XrCompositionLayerProjectionView fgViews[2] {};
		XrCompositionLayerCylinderKHR cyl { XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR };
		XrCompositionLayerQuad quad { XR_TYPE_COMPOSITION_LAYER_QUAD };
		XrCompositionLayerQuad guideQuads[2] = { { XR_TYPE_COMPOSITION_LAYER_QUAD }, { XR_TYPE_COMPOSITION_LAYER_QUAD } };

		bool viewsOk = false;
		if (frame.shouldRender) {
			XrViewLocateInfo locInfo { XR_TYPE_VIEW_LOCATE_INFO };
			locInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
			locInfo.displayTime = frame.predictedDisplayTime;
			locInfo.space = xr.local;
			XrViewState viewState { XR_TYPE_VIEW_STATE };
			XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
			uint32_t viewCount = 0;
			const XrResult locRes = xrLocateViews(xr.session, &locInfo, &viewState, 2, &viewCount, views);
			viewsOk = XR_SUCCEEDED(locRes) && viewCount == 2
			    && (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0
			    && (viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;

			UpdateWings(xr, sceneTime);
			for (int eye = 0; eye < 2; eye++) {
				if (eye == 0)
					RenderTestView(xr, sceneTime);
				RenderEye(xr, xr.eyeBg[eye], views[eye], false, sceneTime);
				RenderEye(xr, xr.eyeFg[eye], views[eye], true, sceneTime);
				for (int pass = 0; pass < 2; pass++) {
					XrCompositionLayerProjectionView &pv = pass == 0 ? bgViews[eye] : fgViews[eye];
					Swapchain &sc = pass == 0 ? xr.eyeBg[eye] : xr.eyeFg[eye];
					pv = { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
					pv.pose = views[eye].pose;
					pv.fov = views[eye].fov;
					pv.subImage.swapchain = sc.handle;
					pv.subImage.imageRect = { { 0, 0 }, { sc.width, sc.height } };
				}
			}
			const bool diorama = gScreenMode == ModeDiorama;
			if (diorama && xr.passthroughRunning) {
				ptLayer.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
				ptLayer.layerHandle = xr.passthroughLayer;
				layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&ptLayer));
				bg.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			}
			bg.space = xr.local;
			bg.viewCount = 2;
			bg.views = bgViews;
			layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&bg));

			if (diorama && xr.gameHasImage) {
				// Menus float around the board, cropped from the game frame.
				DioQuad quads[QuadCount];
				DioramaQuads(xr, quads);
				for (int i = 0; i < QuadCount; i++) {
					if (!quads[i].active)
						continue;
					XrCompositionLayerQuad &q = dioLayers[i];
					const PanelRect &r = quads[i].src;
					q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
					q.space = xr.local;
					q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
					q.subImage.swapchain = xr.game.handle;
					q.subImage.imageRect = { { r.x, xr.game.height - r.y - r.h }, { r.w, r.h } };
					q.pose = quads[i].pose;
					q.size = { quads[i].w, quads[i].h };
					layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&q));
				}
			} else if (xr.gameHasImage) {
				const float aspect = static_cast<float>(xr.game.width) / static_cast<float>(xr.game.height);
				const ScreenParams &sp = CurrentScreen();
				const float radius = sp.distance * sp.curve;
				if (xr.hasCylinder && gScreenMode == ModeBigScreen) {
					cyl.space = xr.local;
					cyl.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
					cyl.subImage.swapchain = xr.game.handle;
					cyl.subImage.imageRect = { { 0, 0 }, { xr.game.width, xr.game.height } };
					cyl.pose = ScreenFramePose(sp, { 0, 0, radius - sp.distance });
					cyl.radius = radius;
					cyl.centralAngle = sp.width / radius;
					cyl.aspectRatio = aspect;
					layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&cyl));
				} else {
					quad.space = xr.local;
					quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
					quad.subImage.swapchain = xr.game.handle;
					quad.subImage.imageRect = { { 0, 0 }, { xr.game.width, xr.game.height } };
					quad.pose = ScreenFramePose(sp, { 0, 0, -sp.distance });
					quad.size = { sp.width, sp.width / aspect };
					layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&quad));
				}
			}

			if (xr.guideReady && (GuideVisible || gMapper.layer != LayerBase)) {
				XrSpaceLocation head { XR_TYPE_SPACE_LOCATION };
				const bool headOk = XR_SUCCEEDED(xrLocateSpace(xr.view, xr.local, frame.predictedDisplayTime, &head))
				    && (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
				for (int h = 0; h < 2 && headOk; h++) {
					if (!xr.hands[h].aimValid)
						continue;
					XrCompositionLayerQuad &q = guideQuads[h];
					const GuideRect &rc = xr.guideAtlas.rects[h][gMapper.layer];
					q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
					q.space = xr.local;
					q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
					q.subImage.swapchain = xr.guide.handle;
					q.subImage.imageRect = { { rc.x, xr.guideAtlas.height - rc.y - rc.h }, { rc.w, rc.h } };
					const float w = 0.19f;
					q.size = { w, w * rc.h / rc.w };
					q.pose = GuidePose(xr.hands[h].aim, head.pose, h);
					layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&q));
				}
			}

			fg.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			fg.space = xr.local;
			fg.viewCount = 2;
			fg.views = fgViews;
			layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader *>(&fg));
		}

		if (!viewsOk)
			layers.clear(); // invalid head pose: submit an empty frame instead of failing
		XrFrameEndInfo endInfo { XR_TYPE_FRAME_END_INFO };
		endInfo.displayTime = frame.predictedDisplayTime;
		endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		endInfo.layerCount = static_cast<uint32_t>(layers.size());
		endInfo.layers = layers.data();
		xrEndFrame(xr.session, &endInfo);
	}
	gActive = false;
	LOGI("OpenXR exiting");
	FinishActivity();
	gVm->DetachCurrentThread();
}

// ---------------------------------------------------------------------------
// Game-thread side: virtual gamepad + mouse injection
// ---------------------------------------------------------------------------
SDL_Joystick *gPad = nullptr;
InputState gApplied;
bool gAppliedValid = false;

void AttachVirtualPad()
{
	SDL_VirtualJoystickDesc desc;
	SDL_zero(desc);
	desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
	desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
	desc.naxes = SDL_CONTROLLER_AXIS_MAX;
	desc.nbuttons = SDL_CONTROLLER_BUTTON_DPAD_RIGHT + 1;
	desc.name = "Meta Quest Touch";
	const int index = SDL_JoystickAttachVirtualEx(&desc);
	if (index < 0) {
		LOGE("virtual joystick: %s", SDL_GetError());
		return;
	}
	gPad = SDL_JoystickOpen(index);
}

Sint16 ToAxis(float v, bool trigger)
{
	if (trigger)
		// SDL's virtual-pad mapping rescales triggers from the full -32768..32767 range.
		return static_cast<Sint16>(std::max(0.0f, std::min(1.0f, v)) * 65535.0f - 32768.0f);
	return static_cast<Sint16>(std::max(-1.0f, std::min(1.0f, v)) * 32767);
}

/**
 * Test hook (no one in the headset): one-shot commands in vr_test.txt in the
 * game's data folder, read about once a second and deleted when read:
 * "cheat @goto:N", "cheat @warp+1", "cheat @reveal", "cheat @heal", "save",
 * "shot" (the game's screen to vr_shot.ppm), "click X Y" (left click at a point
 * of the game's screen, 640x480 menus included), "key NAME" (SDL key name, e.g.
 * Return, Escape, Down).
 */
void RunTestCommands(SDL_Renderer *renderer)
{
	static int countdown = 0;
	if (--countdown > 0)
		return;
	countdown = 60;
	const std::string path = paths::PrefPath() + "vr_test.txt";
	FILE *f = std::fopen(path.c_str(), "r");
	if (f == nullptr)
		return;
	char line[160];
	std::vector<std::string> lines;
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		std::string l = line;
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' '))
			l.pop_back();
		if (!l.empty())
			lines.push_back(l);
	}
	std::fclose(f);
	std::remove(path.c_str());
	for (const std::string &l : lines) {
		LOGI("test: %s", l.c_str());
		if (l.compare(0, 6, "cheat ") == 0) {
			QuestVrCheat(l.c_str() + 6);
		} else if (l.compare(0, 5, "hold ") == 0) { // hold INPUT [INPUT]: 200 ms on the controller
			int a = -1, b = -1;
			std::sscanf(l.c_str() + 5, "%d %d", &a, &b);
			uint32_t bits = 0;
			for (int i : { a, b })
				if (i >= 0 && i < InputCount)
					bits |= 1u << i;
			gTestHeldUntil = SDL_GetTicks() + 200;
			gTestHeld = bits;
		} else if (l == "audiofail") { // the next write to the sound output fails
			DiabloVrAudioTestFail();
		} else if (l == "save" && gbRunGame) {
			gamemenu_save_game(false);
		} else if (l == "shot") {
			std::lock_guard<std::mutex> frameLock(gFrameMutex);
			const std::string shot = paths::PrefPath() + "vr_shot.ppm";
			if (FILE *o = std::fopen(shot.c_str(), "wb"); o != nullptr && gFrameW > 0) {
				std::fprintf(o, "P6\n%d %d\n255\n", gFrameW, gFrameH);
				std::vector<uint8_t> row(static_cast<size_t>(gFrameW) * 3);
				for (int y = gFrameH - 1; y >= 0; y--) { // gFrame is stored bottom-up
					for (int x = 0; x < gFrameW; x++) {
						const uint32_t px = gFrame[static_cast<size_t>(y) * gFrameW + x];
						row[x * 3] = px & 0xFF;
						row[x * 3 + 1] = (px >> 8) & 0xFF;
						row[x * 3 + 2] = (px >> 16) & 0xFF;
					}
					std::fwrite(row.data(), 1, row.size(), o);
				}
				std::fclose(o);
			}
		} else if (l.compare(0, 6, "click ") == 0) {
			int x = 0, y = 0;
			if (std::sscanf(l.c_str() + 6, "%d %d", &x, &y) == 2) {
				int wx = x, wy = y;
				if (renderer != nullptr)
					SDL_RenderLogicalToWindow(renderer, x + 0.5f, y + 0.5f, &wx, &wy);
				SDL_Window *window = renderer != nullptr ? SDL_RenderGetWindow(renderer) : nullptr;
				SDL_WarpMouseInWindow(window, wx, wy);
				for (int k = 0; k < 3; k++) {
					SDL_Event e;
					SDL_zero(e);
					e.type = k == 0 ? SDL_MOUSEMOTION : (k == 1 ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP);
					if (k == 0) {
						e.motion.windowID = window != nullptr ? SDL_GetWindowID(window) : 0;
						e.motion.x = wx;
						e.motion.y = wy;
					} else {
						e.button.windowID = window != nullptr ? SDL_GetWindowID(window) : 0;
						e.button.button = SDL_BUTTON_LEFT;
						e.button.state = k == 1 ? SDL_PRESSED : SDL_RELEASED;
						e.button.clicks = 1;
						e.button.x = wx;
						e.button.y = wy;
					}
					SDL_PushEvent(&e);
				}
			}
		} else if (l.compare(0, 5, "view ") == 0) {
			// view YAW PITCH DISTANCE [ACROSS DEEP]: radians and metres; 0 yaw = the player's side.
			std::sscanf(l.c_str() + 5, "%f %f %f %f %f", &gViewYaw, &gViewPitch, &gViewDistance, &gViewAcross, &gViewDeep);
			gViewWanted = true;
		} else if (l.compare(0, 5, "spin ") == 0) {
			gScreens[ModeDiorama].spin = std::strtof(l.c_str() + 5, nullptr);
		} else if (l.compare(0, 5, "mode ") == 0) {
			const int m = std::atoi(l.c_str() + 5);
			if (m >= 0 && m < ModeCount) {
				gScreenMode = m;
				SetDioramaActive(gScreenMode == ModeDiorama);
			}
			LOGI("test: mode %d, diorama %d", gScreenMode, DioramaActive() ? 1 : 0);
		} else if (l.compare(0, 4, "key ") == 0 || l == "enter") {
			// "enter": Return in the menus only, never inside the game (it could save over a game).
			const SDL_Keycode key = l == "enter" ? (gbRunGame ? SDLK_UNKNOWN : SDLK_RETURN) : SDL_GetKeyFromName(l.c_str() + 4);
			if (key != SDLK_UNKNOWN) {
				for (int k = 0; k < 2; k++) {
					SDL_Event e;
					SDL_zero(e);
					e.type = k == 0 ? SDL_KEYDOWN : SDL_KEYUP;
					e.key.state = k == 0 ? SDL_PRESSED : SDL_RELEASED;
					e.key.keysym.sym = key;
					e.key.keysym.scancode = SDL_GetScancodeFromKey(key);
					SDL_PushEvent(&e);
				}
			}
		}
	}
}

void ApplyInput(SDL_Renderer *renderer)
{
	RunTestCommands(renderer);
	gInGame = gbRunGame;
	gInMenu = gbRunGame && QuestVrMenuTakesButtons();
	gConfirmIsB = QuestVrConfirmIsB();
	InputState in;
	std::vector<ActionEvent> actions;
	{
		std::lock_guard<std::mutex> lock(gInputMutex);
		in = gInput;
		actions.swap(gActionQueue);
	}
	if (gbRunGame) {
		for (const ActionEvent &e : actions) {
			if (!QuestVrTriggerPadAction(e.key, e.pressed))
				LOGI("action %s not available", e.key);
		}
	}
	if (gPad != nullptr) {
		for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
			const bool trigger = a == SDL_CONTROLLER_AXIS_TRIGGERLEFT || a == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
			if (!gAppliedValid || in.axis[a] != gApplied.axis[a])
				SDL_JoystickSetVirtualAxis(gPad, a, ToAxis(in.axis[a], trigger));
		}
		for (int b = 0; b <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT; b++) {
			if (!gAppliedValid || in.button[b] != gApplied.button[b])
				SDL_JoystickSetVirtualButton(gPad, b, in.button[b] ? 1 : 0);
		}
	}

	SDL_Window *window = SDL_GetMouseFocus();
	if (window == nullptr)
		window = SDL_GetKeyboardFocus();
	if (window == nullptr && renderer != nullptr)
		window = SDL_RenderGetWindow(renderer);
	if (window != nullptr) {
		int wx = in.pointerX, wy = in.pointerY;
		if (renderer != nullptr) {
			int lw = 0, lh = 0;
			SDL_RenderGetLogicalSize(renderer, &lw, &lh);
			if (lw > 0) {
				int fx, fy;
				SDL_RenderLogicalToWindow(renderer, static_cast<float>(in.pointerX) + 0.5f, static_cast<float>(in.pointerY) + 0.5f, &fx, &fy);
				wx = fx;
				wy = fy;
			}
		}
		const bool moved = !gAppliedValid || in.pointerX != gApplied.pointerX || in.pointerY != gApplied.pointerY;
		if (in.pointerMode && moved) {
			SDL_Event e;
			SDL_zero(e);
			e.type = SDL_MOUSEMOTION;
			e.motion.windowID = SDL_GetWindowID(window);
			e.motion.which = 0;
			e.motion.x = wx;
			e.motion.y = wy;
			e.motion.xrel = gAppliedValid ? in.pointerX - gApplied.pointerX : 0;
			e.motion.yrel = gAppliedValid ? in.pointerY - gApplied.pointerY : 0;
			SDL_PushEvent(&e);
		}
		auto pushButton = [&](Uint8 button, bool isDown) {
			SDL_Event e;
			SDL_zero(e);
			e.type = isDown ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
			e.button.windowID = SDL_GetWindowID(window);
			e.button.which = 0;
			e.button.button = button;
			e.button.state = isDown ? SDL_PRESSED : SDL_RELEASED;
			e.button.clicks = 1;
			e.button.x = wx;
			e.button.y = wy;
			SDL_PushEvent(&e);
		};
		if (in.mouseLeft != (gAppliedValid && gApplied.mouseLeft))
			pushButton(SDL_BUTTON_LEFT, in.mouseLeft);
		if (in.mouseRight != (gAppliedValid && gApplied.mouseRight))
			pushButton(SDL_BUTTON_RIGHT, in.mouseRight);
	}
	gApplied = in;
	gAppliedValid = true;
}

} // namespace

void EnsureStarted()
{
	if (gStarted.exchange(true))
		return;
	JNIEnv *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
	jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
	if (env == nullptr || activity == nullptr) {
		LOGE("no JNI activity");
		return;
	}
	env->GetJavaVM(&gVm);
	gActivity = env->NewGlobalRef(activity);
	env->DeleteLocalRef(activity);
	// Fonts for the controller guide (bundled in the APK assets).
	{
		jclass actClass = env->GetObjectClass(gActivity);
		jmethodID getAssets = env->GetMethodID(actClass, "getAssets", "()Landroid/content/res/AssetManager;");
		jobject jam = env->CallObjectMethod(gActivity, getAssets);
		AAssetManager *am = jam != nullptr ? AAssetManager_fromJava(env, jam) : nullptr;
		auto load = [am](const char *name, std::vector<unsigned char> &out) {
			if (am == nullptr)
				return;
			AAsset *asset = AAssetManager_open(am, name, AASSET_MODE_BUFFER);
			if (asset == nullptr)
				return;
			const auto *data = static_cast<const unsigned char *>(AAsset_getBuffer(asset));
			out.assign(data, data + AAsset_getLength(asset));
			AAsset_close(asset);
		};
		load("DejaVuSansCondensed.ttf", gFontRegular);
		load("DejaVuSansCondensed-Bold.ttf", gFontBold);
		if (jam != nullptr)
			env->DeleteLocalRef(jam);
		env->DeleteLocalRef(actClass);
	}
	if (const char *ext = SDL_AndroidGetExternalStoragePath())
		gConfigPath = std::string(ext) + "/vr_screen.cfg";
	AttachVirtualPad();
	std::thread(XrThread).detach();
}

bool IsActive()
{
	return gActive.load();
}

int ScreenModeNow()
{
	const int wanted = gWantedMode.load();
	return wanted >= 0 ? wanted : gScreenMode;
}

void RequestScreenMode(int mode)
{
	gWantedMode = mode;
}

bool GuideShown()
{
	const int wanted = gWantedGuide.load();
	return wanted >= 0 ? wanted != 0 : GuideVisible;
}

void RequestGuide(bool shown)
{
	gWantedGuide = shown ? 1 : 0;
}

void RequestScreenReset()
{
	gWantedReset = true;
}

void ButtonsChanged()
{
	gButtonsChanged = true;
	gGuideStale = true;
}

void SubmitFrame(SDL_Surface *surface, SDL_Renderer *renderer)
{
	EnsureStarted();
	static std::vector<uint8_t> sheetMask;
	static int maskW = 0, maskH = 0;
	std::vector<uint32_t> strip, map;
	int stripY = 0, stripRows = 0;
	maskW = maskH = 0;
	if (DioramaActive()) {
		QuestVrDisableZoom(); // the board needs the unzoomed view
		DioramaFrame f;
		BuildDioramaFrame(f);
		if (f.valid) {
			sheetMask = f.sheetMask;
			maskW = f.boardW;
			maskH = f.boardH;
			strip = std::move(f.strip);
			map = f.map;
			stripY = f.mainPanel.y;
			stripRows = f.stripRows;
		}
		if (f.valid || !gbRunGame) {
			std::lock_guard<std::mutex> lock(gDioMutex);
			gDioShared = std::move(f);
			gDioSeq++;
		}
	}
	if (surface != nullptr && surface->w > 0 && surface->h > 0) {
		// Videos set a smaller logical size and draw into the top-left corner.
		int fw = surface->w, fh = surface->h;
		if (renderer != nullptr) {
			int lw = 0, lh = 0;
			SDL_RenderGetLogicalSize(renderer, &lw, &lh);
			if (lw > 0 && lh > 0 && lw <= surface->w && lh <= surface->h) {
				fw = lw;
				fh = lh;
			}
		}
		std::lock_guard<std::mutex> lock(gFrameMutex);
		gFrame.resize(static_cast<size_t>(fw) * fh);
		if (SDL_ConvertPixels(fw, fh, surface->format->format, surface->pixels, surface->pitch,
		        SDL_PIXELFORMAT_ABGR8888, gFrame.data(), fw * 4)
		    == 0) {
			// Force opaque alpha so the compositor never blends the screen.
			for (uint32_t &p : gFrame)
				p |= 0xFF000000u;
			// Diorama: the view area is see-through except where menus were drawn.
			if (maskW == fw && maskH > 0 && maskH <= fh) {
				for (size_t i = 0; i < static_cast<size_t>(maskW) * maskH; i++) {
					if (sheetMask[i] == 0)
						gFrame[i] = 0;
					else if (sheetMask[i] == 2)
						gFrame[i] = 0x80000000u; // the game's half transparent black (premultiplied)
					else if (sheetMask[i] == 3)
						gFrame[i] = 0xC0000000u;
				}
			}
			// Diorama: the main panel once more below the picture, with the flask
			// tops on a see-through strip (in place, the windows end there).
			const int logicalH = fh;
			if (maskW == fw && stripRows > 0 && strip.size() == static_cast<size_t>(fw) * stripRows && stripY + stripRows <= fh) {
				const int rest = fh - stripY - stripRows;
				gFrame.resize(static_cast<size_t>(fw) * (fh + stripRows + rest));
				std::copy(strip.begin(), strip.end(), gFrame.begin() + static_cast<size_t>(fw) * fh);
				std::copy_n(gFrame.begin() + static_cast<size_t>(fw) * (stripY + stripRows), static_cast<size_t>(fw) * rest, gFrame.begin() + static_cast<size_t>(fw) * (fh + stripRows));
				fh += stripRows + rest;
				// The automap's rows are always there, so that opening it does not
				// change the picture's size (which would blink all panels).
				gFrame.resize(static_cast<size_t>(fw) * (fh + maskH), 0);
				if (map.size() == static_cast<size_t>(fw) * maskH)
					std::copy(map.begin(), map.end(), gFrame.begin() + static_cast<size_t>(fw) * fh);
				fh += maskH;
			}
			// OpenXR GLES images have a bottom-left origin: flip rows.
			for (int top = 0, bottom = fh - 1; top < bottom; top++, bottom--)
				std::swap_ranges(gFrame.begin() + top * fw, gFrame.begin() + (top + 1) * fw, gFrame.begin() + bottom * fw);
			gFrameW = fw;
			gFrameH = fh;
			gGameW = fw;
			gGameH = logicalH;
			gFrameSeq++;
		}
	}
	ApplyInput(renderer);
}

} // namespace questvr
} // namespace devilution
