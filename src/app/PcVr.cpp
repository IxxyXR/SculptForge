// SculptForge - open source digital sculpting
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/PcVr.h"
#include "app/App.h"
#include "app/Pickers.h"
#include "core/Precision.h"
#include "core/SurfaceCursor.h"
#include "render/GL.h"

#include <imgui_internal.h>
#include <imgui_impl_opengl3.h>
#include <windows.h>
#include <unknwn.h>
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_OPENGL
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace sf {
namespace {
constexpr auto stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
constexpr XrPosef identity{{0, 0, 0, 1}, {0, 0, 0}};
constexpr float panelWidth = 0.38f;
constexpr int panelW = 704, panelH = 768;
constexpr float targetDepth = 0.85f;

void check(XrResult result, const char* operation) {
    if (XR_FAILED(result))
        throw std::runtime_error(std::string(operation) + " returned " + std::to_string(result));
}
#define XR_CALL(call) check((call), #call)

glm::vec3 vec(XrVector3f v) { return {v.x, v.y, v.z}; }
glm::quat rotation(XrQuaternionf q) { return {q.w, q.x, q.y, q.z}; }

struct Thumbstick {
    enum class Axis { Blocked, Neutral, Horizontal, Vertical };
    Axis axis = Axis::Blocked;

    // Require centring after a click or loss of focus. Lock one axis per
    // deflection so an imperfect vertical push cannot change two settings.
    glm::vec2 read(XrVector2f v, bool enabled) {
        const float extent = std::max(std::abs(v.x), std::abs(v.y));
        if (!enabled) axis = Axis::Blocked;
        else if (extent < 0.18f) axis = Axis::Neutral;
        else if (axis == Axis::Neutral && extent > 0.25f)
            axis = std::abs(v.x) > std::abs(v.y) ? Axis::Horizontal : Axis::Vertical;
        if (axis == Axis::Neutral || axis == Axis::Blocked) return {};
        const bool horizontal = axis == Axis::Horizontal;
        const float value = horizontal ? v.x : v.y;
        const float amount = std::clamp((std::abs(value) - 0.18f) / 0.82f, 0.0f, 1.0f);
        const float speed = std::copysign(amount * amount, value);
        return horizontal ? glm::vec2(speed, 0) : glm::vec2(0, speed);
    }
};

struct Target {
    XrSwapchain chain{};
    std::vector<XrSwapchainImageOpenGLKHR> images;
    int w = 0, h = 0;
    GLuint fbo = 0, depth = 0;

    void reset() {
        if (fbo) gl::DeleteFramebuffers(1, &fbo);
        if (depth) gl::DeleteRenderbuffers(1, &depth);
        if (chain) xrDestroySwapchain(chain);
        *this = Target{};
    }

    void create(XrSession session, int64_t format, int width, int height, bool scene) {
        if (w == width && h == height) return;
        reset();
        w = width;
        h = height;
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        if (scene) info.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
        info.format = format;
        info.width = w;
        info.height = h;
        info.sampleCount = info.faceCount = info.arraySize = info.mipCount = 1;
        XR_CALL(xrCreateSwapchain(session, &info, &chain));
        uint32_t count = 0;
        XR_CALL(xrEnumerateSwapchainImages(chain, 0, &count, nullptr));
        images.assign(count, XrSwapchainImageOpenGLKHR{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR});
        XR_CALL(xrEnumerateSwapchainImages(chain, count, &count,
                                         reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
        gl::GenFramebuffers(1, &fbo);
        if (scene) {
            gl::GenRenderbuffers(1, &depth);
            gl::BindRenderbuffer(GL_RENDERBUFFER, depth);
            gl::RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
            gl::BindRenderbuffer(GL_RENDERBUFFER, 0);
        }
    }

    template<class Draw>
    XrSwapchainSubImage render(Draw draw) {
        uint32_t index = 0;
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XR_CALL(xrAcquireSwapchainImage(chain, &acquire, &index));
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = XR_INFINITE_DURATION;
        XR_CALL(xrWaitSwapchainImage(chain, &wait));
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[index].image, 0);
        if (depth) gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        if (gl::CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete OpenXR framebuffer");
        gl::Viewport(0, 0, w, h);
        gl::Disable(GL_SCISSOR_TEST);
        draw();
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl::Flush();
        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XR_CALL(xrReleaseSwapchainImage(chain, &release));
        return {chain, {{0, 0}, {w, h}}, 0};
    }
};
} // namespace

struct PcVr::State {
    XrInstance instance{};
    XrSession session{};
    XrSpace local{}, left{}, right{}, rightHand{};
    XrActionSet actions{};
    XrAction grip{}, aim{}, select{}, rightGrip{}, squeezeLeft{}, squeezeRight{}, undo{}, redo{};
    bool undoPressed = false, redoPressed = false;
    XrAction smooth{}, invert{};
    XrAction resetCanvas{}, quickBrush{};
    XrAction leftAxis{}, rightAxis{};
    Thumbstick leftStick, rightStick;
    XrTime previousSample = 0;
    int cycleDirection = 0;
    float repeatDelay = 0;
    bool sticksActive = false;
    bool resetPressed = false, pickerPressed = false;
    SDL_Keymod brushMods = SDL_KMOD_NONE;
    XrSessionState phase{};
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    Target eyes[2], panel;
    int64_t format = 0;
    bool running = false, begun = false, visible = false, anchored = false;
    bool showPanel = false, showRay = false, overPanel = false, down = false, held = true;
    XrPosef panelPose = identity;
    bool panelBack = false;
    float panelHeight = 0;
    glm::vec3 strokePoint{};
    static constexpr int ringSegments = 64;
    std::vector<glm::vec3> ringOffsets;
    float falloff = 0;
    bool showRing = false;
    glm::vec3 anchor{}, ray{}, tip{};
    glm::quat heading{1, 0, 0, 0};
    float scale = 1;
    bool grabbing = false;
    XrPosef lastLeft{}, lastRight{};
    glm::vec2 mouse{};
    int interval = 1;

    ~State() {
        if (running) SDL_GL_SetSwapInterval(interval);
        for (auto& eye : eyes) eye.reset();
        panel.reset();
        if (session) xrDestroySession(session); // also destroys its spaces
        if (actions) xrDestroyActionSet(actions);
        if (instance) xrDestroyInstance(instance);
    }

    XrPath path(const char* name) {
        XrPath p{};
        XR_CALL(xrStringToPath(instance, name, &p));
        return p;
    }

    void controls() {
        XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::strcpy(set.actionSetName, "desktop");
        std::strcpy(set.localizedActionSetName, "Desktop");
        XR_CALL(xrCreateActionSet(instance, &set, &actions));
        auto action = [&](XrAction& a, XrActionType type, const char* name) {
            XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
            info.actionType = type;
            std::strcpy(info.actionName, name);
            std::strcpy(info.localizedActionName, name);
            XR_CALL(xrCreateAction(actions, &info, &a));
        };
        action(grip, XR_ACTION_TYPE_POSE_INPUT, "panel");
        action(aim, XR_ACTION_TYPE_POSE_INPUT, "pointer");
        action(select, XR_ACTION_TYPE_BOOLEAN_INPUT, "click");
        action(rightGrip, XR_ACTION_TYPE_POSE_INPUT, "right_grip");
        action(squeezeLeft, XR_ACTION_TYPE_BOOLEAN_INPUT, "grab_left");
        action(squeezeRight, XR_ACTION_TYPE_BOOLEAN_INPUT, "grab_right");
        action(undo, XR_ACTION_TYPE_BOOLEAN_INPUT, "undo");
        action(redo, XR_ACTION_TYPE_BOOLEAN_INPUT, "redo");
        action(smooth, XR_ACTION_TYPE_BOOLEAN_INPUT, "smooth");
        action(invert, XR_ACTION_TYPE_BOOLEAN_INPUT, "invert");
        action(resetCanvas, XR_ACTION_TYPE_BOOLEAN_INPUT, "reset_canvas");
        action(quickBrush, XR_ACTION_TYPE_BOOLEAN_INPUT, "brush_picker");
        action(leftAxis, XR_ACTION_TYPE_VECTOR2F_INPUT, "left_stick");
        action(rightAxis, XR_ACTION_TYPE_VECTOR2F_INPUT, "right_stick");
        enum class Squeeze { None, Click, Value };
        enum class FaceButtons { None, Touch, Index };
        auto suggest = [&](const char* profile, const char* trigger, Squeeze squeeze, FaceButtons buttons = FaceButtons::None) {
            const bool analog = squeeze == Squeeze::Value;
            std::vector<XrActionSuggestedBinding> bindings = {
                {grip, path("/user/hand/left/input/grip/pose")},
                {aim, path("/user/hand/right/input/aim/pose")}, {select, path(trigger)}};
            if (squeeze != Squeeze::None) {
                bindings.push_back({rightGrip, path("/user/hand/right/input/grip/pose")});
                bindings.push_back({squeezeLeft, path(analog ? "/user/hand/left/input/squeeze/value" : "/user/hand/left/input/squeeze/click")});
                bindings.push_back({squeezeRight, path(analog ? "/user/hand/right/input/squeeze/value" : "/user/hand/right/input/squeeze/click")});
            }
            if (buttons != FaceButtons::None) {
                const bool touch = buttons == FaceButtons::Touch;
                bindings.push_back({undo, path(touch ? "/user/hand/left/input/x/click" : "/user/hand/left/input/a/click")});
                bindings.push_back({redo, path(touch ? "/user/hand/left/input/y/click" : "/user/hand/left/input/b/click")});
                bindings.push_back({smooth, path("/user/hand/right/input/a/click")});
                bindings.push_back({invert, path("/user/hand/right/input/b/click")});
                bindings.push_back({resetCanvas, path("/user/hand/left/input/thumbstick/click")});
                bindings.push_back({quickBrush, path("/user/hand/right/input/thumbstick/click")});
                bindings.push_back({leftAxis, path("/user/hand/left/input/thumbstick")});
                bindings.push_back({rightAxis, path("/user/hand/right/input/thumbstick")});
            }
            XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            info.interactionProfile = path(profile);
            info.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
            info.suggestedBindings = bindings.data();
            const auto result = xrSuggestInteractionProfileBindings(instance, &info);
            if (result != XR_ERROR_PATH_UNSUPPORTED) XR_CALL(result);
        };
        suggest("/interaction_profiles/khr/simple_controller", "/user/hand/right/input/select/click", Squeeze::None);
        suggest("/interaction_profiles/oculus/touch_controller", "/user/hand/right/input/trigger/value", Squeeze::Value,
                FaceButtons::Touch);
        suggest("/interaction_profiles/microsoft/motion_controller", "/user/hand/right/input/trigger/value", Squeeze::Click);
        suggest("/interaction_profiles/valve/index_controller", "/user/hand/right/input/trigger/click", Squeeze::Value,
                FaceButtons::Index);
        suggest("/interaction_profiles/htc/vive_controller", "/user/hand/right/input/trigger/click", Squeeze::Click);
        XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attach.countActionSets = 1;
        attach.actionSets = &actions;
        XR_CALL(xrAttachSessionActionSets(session, &attach));
        XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        space.poseInActionSpace = identity;
        space.action = grip;
        XR_CALL(xrCreateActionSpace(session, &space, &left));
        space.action = rightGrip;
        XR_CALL(xrCreateActionSpace(session, &space, &rightHand));
        space.action = aim;
        XR_CALL(xrCreateActionSpace(session, &space, &right));
    }

    void init() {
        const char* extension = XR_KHR_OPENGL_ENABLE_EXTENSION_NAME;
        XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
        std::strcpy(create.applicationInfo.applicationName, "SculptForge");
        create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
        create.enabledExtensionCount = 1;
        create.enabledExtensionNames = &extension;
        XR_CALL(xrCreateInstance(&create, &instance));
        XrSystemGetInfo system{XR_TYPE_SYSTEM_GET_INFO};
        system.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XrSystemId id{};
        XR_CALL(xrGetSystem(instance, &system, &id));
        PFN_xrGetOpenGLGraphicsRequirementsKHR requirements{};
        XR_CALL(xrGetInstanceProcAddr(instance, "xrGetOpenGLGraphicsRequirementsKHR",
                                      reinterpret_cast<PFN_xrVoidFunction*>(&requirements)));
        XrGraphicsRequirementsOpenGLKHR limits{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR};
        XR_CALL(requirements(instance, id, &limits));
        GLint major = 0, minor = 0;
        gl::GetIntegerv(0x821B, &major); // GL_MAJOR_VERSION
        gl::GetIntegerv(0x821C, &minor);
        if (XR_MAKE_VERSION(major, minor, 0) < limits.minApiVersionSupported)
            throw std::runtime_error("OpenGL context below the runtime minimum");
        XrGraphicsBindingOpenGLWin32KHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR};
        binding.hDC = wglGetCurrentDC();
        binding.hGLRC = wglGetCurrentContext();
        XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
        info.next = &binding;
        info.systemId = id;
        XR_CALL(xrCreateSession(instance, &info, &session));
        XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        space.poseInReferenceSpace = identity;
        XR_CALL(xrCreateReferenceSpace(session, &space, &local));
        controls();
        uint32_t count = 0;
        XR_CALL(xrEnumerateSwapchainFormats(session, 0, &count, nullptr));
        std::vector<int64_t> formats(count);
        XR_CALL(xrEnumerateSwapchainFormats(session, count, &count, formats.data()));
        // SculptForge writes display-encoded colours with GL_FRAMEBUFFER_SRGB disabled.
        for (auto f : formats)
            if (f == 0x8C43 || f == GL_RGBA8) { // GL_SRGB8_ALPHA8
                format = f;
                if (f == 0x8C43) break;
            }
        if (!format) throw std::runtime_error("No RGBA8 swapchain format");
        XrViewConfigurationView config[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        XR_CALL(xrEnumerateViewConfigurationViews(instance, id, stereo, 2, &count, config));
        if (count != 2) throw std::runtime_error("Expected stereo views");
        for (int i = 0; i < 2; ++i)
            eyes[i].create(session, format, config[i].recommendedImageRectWidth, config[i].recommendedImageRectHeight, true);
        SDL_GL_GetSwapInterval(&interval);
    }

    bool poll() {
        for (;;) {
            XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
            const auto result = xrPollEvent(instance, &event);
            if (result == XR_EVENT_UNAVAILABLE) return true;
            XR_CALL(result);
            if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) return false;
            if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) anchored = false;
            if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
            phase = reinterpret_cast<const XrEventDataSessionStateChanged&>(event).state;
            if (phase == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};
                info.primaryViewConfigurationType = stereo;
                XR_CALL(xrBeginSession(session, &info));
                running = true;
                anchored = false;
                SDL_GL_SetSwapInterval(0);
            } else if (phase == XR_SESSION_STATE_STOPPING) {
                XR_CALL(xrEndSession(session));
                running = false;
                SDL_GL_SetSwapInterval(interval);
            } else if (phase == XR_SESSION_STATE_EXITING || phase == XR_SESSION_STATE_LOSS_PENDING) {
                return false;
            }
        }
    }

    void navigate(const XrPosef& a, const XrPosef& b, bool continuing) {
        const auto span = vec(b.position) - vec(a.position);
        const float width = glm::length(span);
        if (width < 0.06f) return; // Rebase when the hands separate again.
        if (continuing) {
            const auto previous = vec(lastRight.position) - vec(lastLeft.position);
            const float oldWidth = glm::length(previous);
            const auto axis = span / width;
            const glm::quat swing(previous / oldWidth, axis);
            // The hand positions determine the swing. Average the remaining
            // wrist rotation around the hand axis to recover the twist.
            auto twist = [&](const XrPosef& now, const XrPosef& before) {
                const auto q = rotation(now.orientation) * glm::conjugate(swing * rotation(before.orientation));
                const float along = glm::dot(glm::vec3(q.x, q.y, q.z), axis);
                return std::atan2(q.w < 0 ? -along : along, std::abs(q.w));
            };
            const auto turn = glm::angleAxis(twist(a, lastLeft) + twist(b, lastRight), axis) * swing;
            const float next = std::clamp(scale * width / oldWidth, 0.05f, 50.0f);
            const auto oldCentre = vec(lastLeft.position) + 0.5f * previous;
            const auto centre = vec(a.position) + 0.5f * span;
            anchor = centre + turn * (anchor - oldCentre) * (next / scale);
            heading = glm::normalize(turn * heading);
            scale = next;
        }
        lastLeft = a;
        lastRight = b;
        grabbing = true;
    }

    glm::vec2 readStick(XrAction action, Thumbstick& stick) {
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = action;
        XrActionStateVector2f value{XR_TYPE_ACTION_STATE_VECTOR2F};
        XR_CALL(xrGetActionStateVector2f(session, &info, &value));
        return stick.read(value.currentState, value.isActive);
    }

    void adjustBrush(App& app) {
        if (!sticksActive || resetPressed || pickerPressed || undoPressed || redoPressed ||
            pickerOpen() || ImGui::GetTopMostPopupModal() || ImGui::GetIO().WantTextInput) {
            leftStick = rightStick = {};
            previousSample = 0;
            cycleDirection = 0;
            return;
        }
        const float dt = previousSample
            ? std::clamp(float(frame.predictedDisplayTime - previousSample) * 1e-9f, 0.0f, 0.05f) : 0;
        previousSample = frame.predictedDisplayTime;
        const auto l = readStick(leftAxis, leftStick);
        const auto r = readStick(rightAxis, rightStick);
        if (r.y != 0) app.radiusPx_ = clampDrawSize(app.radiusPx_ * std::exp2(2.0f * dt * r.y));
        if (r.x != 0) {
            float& intensity = (brushMods & SDL_KMOD_SHIFT) ? app.smoothStrength_ : app.heldIntensity();
            intensity = std::clamp(intensity + dt * r.x, 0.01f, 1.0f);
        }
        if (l.y != 0) app.focalShift_ = std::clamp(app.focalShift_ + dt * l.y, -1.0f, 1.0f);

        // A flick steps once. A sustained push repeats after a short pause.
        const int direction = l.x > 0.15f ? 1 : l.x < -0.15f ? -1 : 0;
        if (!direction || down || app.drag_ != App::Drag::None || app.strokeDraining()) {
            cycleDirection = 0;
            return;
        }
        repeatDelay -= dt;
        if (direction == cycleDirection && repeatDelay > 0) return;
        repeatDelay = direction == cycleDirection ? 0.4f - 0.25f * std::abs(l.x) : 0.48f;
        cycleDirection = direction;
        const int count = int(BrushType::Count);
        const int next = (int(app.brush_) + direction + count) % count;
        app.pickBrush2027(BrushType(next));
        app.syncBrushSettings();
    }

    void start(bool render) {
        sticksActive = false;
        undoPressed = redoPressed = resetPressed = pickerPressed = false;
        brushMods = SDL_KMOD_NONE;
        const bool continuing = grabbing && anchored;
        grabbing = false;
        visible = showPanel = showRay = showRing = false;
        if (!running) return;
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XR_CALL(xrWaitFrame(session, &wait, &frame));
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        XR_CALL(xrBeginFrame(session, &begin));
        begun = true;
        if (!render || !frame.shouldRender) return;
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = stereo;
        locate.displayTime = frame.predictedDisplayTime;
        locate.space = local;
        uint32_t count = 0;
        XrViewState state{XR_TYPE_VIEW_STATE};
        XR_CALL(xrLocateViews(session, &locate, &state, 2, &count, views));
        constexpr auto valid = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        if (count != 2 || (state.viewStateFlags & valid) != valid) return;
        visible = true;
        const auto head = 0.5f * (vec(views[0].pose.position) + vec(views[1].pose.position));
        auto recenter = [&] {
            const auto forward = rotation(views[0].pose.orientation) * glm::vec3(0, 0, -1);
            heading = glm::angleAxis(std::atan2(-forward.x, -forward.z), glm::vec3(0, 1, 0));
            anchor = head;
            scale = 1;
            anchored = true;
        };
        if (!anchored) recenter();
        if (phase != XR_SESSION_STATE_FOCUSED) return;
        XrActiveActionSet active{actions, XR_NULL_PATH};
        XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
        sync.countActiveActionSets = 1;
        sync.activeActionSets = &active;
        const auto result = xrSyncActions(session, &sync);
        if (result == XR_SESSION_NOT_FOCUSED) return;
        XR_CALL(result);
        auto pose = [&](XrAction action, XrSpace space, XrPosef& out, bool requireTracking = false) {
            XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
            info.action = action;
            XrActionStatePose tracked{XR_TYPE_ACTION_STATE_POSE};
            XR_CALL(xrGetActionStatePose(session, &info, &tracked));
            if (!tracked.isActive) return false;
            XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
            XR_CALL(xrLocateSpace(space, local, frame.predictedDisplayTime, &location));
            constexpr auto flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            if ((location.locationFlags & flags) != flags) return false;
            constexpr auto trackedFlags = XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
            if (requireTracking && (location.locationFlags & trackedFlags) != trackedFlags) return false;
            out = location.pose;
            return true;
        };
        XrPosef hand{};
        auto pressed = [&](XrAction action, bool edgeOnly = false) {
            XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
            info.action = action;
            XrActionStateBoolean button{XR_TYPE_ACTION_STATE_BOOLEAN};
            XR_CALL(xrGetActionStateBoolean(session, &info, &button));
            return button.isActive && button.currentState && (!edgeOnly || button.changedSinceLastSync);
        };
        undoPressed = pressed(undo, true);
        redoPressed = pressed(redo, true);
        if (pressed(smooth)) brushMods |= SDL_KMOD_LSHIFT;
        if (pressed(invert)) brushMods |= SDL_KMOD_LALT;
        if (pressed(squeezeLeft) && pressed(squeezeRight)) {
            XrPosef other{};
            if (pose(grip, left, hand, true) && pose(rightGrip, rightHand, other, true))
                navigate(hand, other, continuing);
            return; // Hide the panel and ray, ending any active pointer drag.
        }
        resetPressed = pressed(resetCanvas, true);
        pickerPressed = pressed(quickBrush, true);
        sticksActive = true;
        if (resetPressed) recenter();
        if (pose(grip, left, hand)) {
            // Rotate about the panel centre. Its top edge points along grip-local -Z.
            const auto gripRotation = rotation(hand.orientation);
            const auto centre = vec(hand.position) + gripRotation * glm::vec3(0, 0.16f, 0);
            const auto q = gripRotation * glm::angleAxis(glm::radians(-90.0f), glm::vec3(1, 0, 0));
            panelPose = {{q.x, q.y, q.z, q.w}, {centre.x, centre.y, centre.z}};
            panelBack = (glm::conjugate(q) * (head - centre)).z < 0;
            showPanel = true;
        }
        if (!pose(aim, right, hand)) return;
        showRay = true;
        ray = vec(hand.position);
        tip = ray + rotation(hand.orientation) * glm::vec3(0, 0, -1);
    }

    void end(const XrCompositionLayerBaseHeader** layers = nullptr, uint32_t count = 0) {
        if (!begun) return;
        XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
        info.displayTime = frame.predictedDisplayTime;
        info.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        info.layerCount = count;
        info.layers = layers;
        begun = false;
        XR_CALL(xrEndFrame(session, &info));
    }

    // Invert the canvas transform for both the stereo views and the sculpt ray.
    float unitsPerMetre(const Camera& camera) const { return camera.distance / (targetDepth * scale); }
    glm::quat basis(const Camera& camera) const { return camera.orientation() * glm::conjugate(heading); }
    glm::vec3 world(const Camera& camera, glm::vec3 p) const {
        return camera.position() + basis(camera) * (p - anchor) * unitsPerMetre(camera);
    }

    Camera eyeCamera(const Camera& camera, const XrView& view) const {
        Camera eye;
        eye.distance = camera.distance;
        eye.setOrientation(basis(camera) * rotation(view.pose.orientation));
        eye.target = world(camera, vec(view.pose.position)) + eye.forward() * eye.distance;
        const float l = std::tan(view.fov.angleLeft), r = std::tan(view.fov.angleRight);
        const float b = std::tan(view.fov.angleDown), t = std::tan(view.fov.angleUp);
        eye.fovY = 2 * std::atan((t - b) / 2);
        eye.aspect = (r - l) / (t - b);
        eye.shift = {-(r + l) / (r - l), -(t + b) / (t - b)};
        return eye;
    }

    void laser(const XrView& view, int w, int h) const {
        if (!showRay) return;
        const auto inv = glm::conjugate(rotation(view.pose.orientation));
        auto a = inv * (ray - vec(view.pose.position));
        auto b = inv * (tip - vec(view.pose.position));
        if (b.z >= -0.01f) return;
        if (a.z >= -0.01f) a += (b - a) * ((-0.01f - a.z) / (b.z - a.z));
        auto project = [&](glm::vec3 p) {
            const auto& f = view.fov;
            return ImVec2(w * (p.x / -p.z - std::tan(f.angleLeft)) / (std::tan(f.angleRight) - std::tan(f.angleLeft)),
                          h * (std::tan(f.angleUp) - p.y / -p.z) / (std::tan(f.angleUp) - std::tan(f.angleDown)));
        };
        ImDrawList list(ImGui::GetDrawListSharedData());
        list._ResetForNewFrame();
        list.PushTextureID(ImGui::GetIO().Fonts->TexID);
        list.PushClipRect({0, 0}, {float(w), float(h)});
        const auto colour = down ? IM_COL32(255, 178, 50, 255) : IM_COL32(60, 225, 255, 255);
        list.AddLine(project(a), project(b), colour, 2.0f);
        if (showRing && !ringOffsets.empty()) {
            auto ring = [&](float fraction, ImU32 ink, float thickness) {
                ImVec2 points[ringSegments];
                int count = 0;
                for (const auto& offset : ringOffsets) {
                    const auto p = b + inv * (offset * fraction);
                    if (p.z >= -0.01f) return;
                    points[count++] = project(p);
                }
                list.AddPolyline(points, count, IM_COL32(0, 0, 0, 155), ImDrawFlags_Closed, thickness + 1.0f);
                list.AddPolyline(points, count, ink, ImDrawFlags_Closed, thickness);
            };
            ring(1, colour, std::clamp(h * 0.001f, 1.5f, 2.5f));
            ring(falloff, IM_COL32(255, 255, 255, 205), 1.0f);
        }
        // A solid endpoint can swallow the entire brush when pointing up close.
        if (!showRing) list.AddCircleFilled(project(b), 6, colour);
        ImDrawData data;
        data.Valid = true;
        data.DisplaySize = {float(w), float(h)};
        data.FramebufferScale = {1, 1};
        data.AddDrawList(&list);
        ImGui_ImplOpenGL3_RenderDrawData(&data);
    }
};

bool PcVr::requested(const AppOptions& options) {
    // Automated runs and benchmarks must not claim the headset.
    return !options.desktopOnly && options.renderPath.empty() && options.recordPath.empty() &&
           options.uiTest.empty() && options.timelapsePath.empty() && options.splashShotPath.empty() &&
           options.demo.empty() && !options.benchmark && options.benchmarkScript.empty() &&
           options.measureIdle <= 0 && options.measureStroke <= 0 && !options.measureKeyNav;
}

PcVr::PcVr(const AppOptions& options) {
    if (!requested(options)) return;
    try {
        state_ = std::make_unique<State>();
        state_->init();
    } catch (const std::exception& e) {
        SDL_Log("OpenXR unavailable: %s", e.what());
        state_.reset();
    }
}
PcVr::~PcVr() = default;

namespace {
void mouseButton(SDL_Event& event, SDL_Window* window, glm::vec2 p, bool down) {
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.timestamp = SDL_GetTicksNS();
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = down;
    event.button.clicks = 1;
    event.button.x = p.x;
    event.button.y = p.y;
}
} // namespace

void PcVr::release(App& app) {
    if (!state_->down) return;
    if (app.controllerCamera_) {
        app.onMouseUp();
        app.controllerCamera_.reset();
        app.controllerMods_ = SDL_KMOD_NONE;
        state_->down = false;
        return;
    }
    SDL_Event event{};
    mouseButton(event, app.window_, state_->mouse, false);
    app.handleEvent(event);
    state_->down = false;
}

void PcVr::pointer(App& app, int width, int height) {
    auto& s = *state_;
    if (!s.showRay) {
        release(app);
        s.held = true; // require a fresh press after tracking loss
        return;
    }
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
    info.action = s.select;
    XrActionStateBoolean click{XR_TYPE_ACTION_STATE_BOOLEAN};
    XR_CALL(xrGetActionStateBoolean(s.session, &info, &click));
    const bool pressed = click.isActive && click.currentState;
    bool start = pressed && !s.held;
    s.held = pressed || !click.isActive;
    const auto dir = s.tip - s.ray;
    glm::vec2 p{};
    bool hit = false;
    if (s.showPanel) {
        const auto inv = glm::conjugate(rotation(s.panelPose.orientation));
        const auto o = inv * (s.ray - vec(s.panelPose.position));
        const auto d = inv * dir;
        if (std::abs(d.z) > 0.001f && o.z * d.z < 0) {
            const float t = -o.z / d.z;
            const auto point = o + t * d;
            p = {(0.5f + point.x / panelWidth) * width, (0.5f - point.y / s.panelHeight) * height};
            if (p.x >= 0 && p.y >= 0 && p.x < width && p.y < height) {
                if (s.panelBack || o.z < 0) {
                    // The backing occludes the model but has no buttons or cursor.
                    s.tip = s.ray + t * dir;
                    s.overPanel = false;
                    release(app);
                    return;
                }
                if (!s.down || s.overPanel) {
                    s.tip = s.ray + t * dir;
                    s.overPanel = hit = true;
                }
            }
        }
    }
    if (!hit && (!s.down || !s.overPanel)) {
        s.overPanel = false;
        // Smooth is selected at stroke start. Finish with the old modifier
        // before restarting under the held trigger. Invert changes per dab.
        if (pressed && app.controllerCamera_ && app.drag_ == App::Drag::Stroke &&
            ((s.brushMods ^ app.controllerMods_) & SDL_KMOD_SHIFT)) {
            release(app);
            start = true;
        }
        const auto canvas = app.canvasRect();
        const auto& camera = app.camera_;
        const auto origin = s.world(camera, s.ray);
        const auto direction = glm::normalize(s.basis(camera) * dir);
        if (app.doc_.parts.empty() || canvas.w <= 0 || canvas.h <= 0) {
            release(app);
            return;
        }
        const auto& part = app.doc_.activePartInfo();
        const auto inverse = glm::inverse(part.transform);
        RayHit surface;
        const bool busy = app.solverBusy();
        if (!s.down && start && (busy || app.strokeDraining() || app.holdingPointer_ || !app.drainQueue_.empty())) {
            s.held = false; // Retry a held press when the previous stroke finishes.
            return;
        }
        // VR hover is a pick in its own right. A newly activated part can still
        // be waiting for the desktop press that normally builds its BVH.
        if (part.visible && !busy && app.doc_.bvhDirty) app.doc_.syncBvh();
        const bool onSurface = part.visible && !busy &&
            app.frontRaycast(glm::vec3(inverse * glm::vec4(origin, 1)), glm::normalize(glm::mat3(inverse) * direction),
                             app.renderSettings_.backfaceCulling, surface);
        // While the solver owns the mesh, continue along the ray at the last contact depth.
        // The queued brush samples will raycast against the mesh when they are applied.
        const auto contact = onSurface ? glm::vec3(part.transform * glm::vec4(surface.position, 1)) : s.strokePoint;
        const float distance = glm::dot(contact - origin, direction);
        if ((!onSurface && !s.down) || distance <= 0 || !part.visible) {
            release(app);
            return;
        }
        s.tip = s.ray + dir * (distance / s.unitsPerMetre(camera));
        Camera brush;
        brush.aspect = canvas.w / canvas.h;
        brush.distance = distance;
        brush.target = origin + direction * distance;
        // Match the scene camera's model units per pixel at its target plane.
        // Grip navigation moves the entire canvas, including this brush footprint.
        const float halfHeight = camera.distance * std::tan(camera.fovY * 0.5f);
        brush.fovY = 2 * std::atan2(halfHeight, distance);
        // Fit the desktop brush cursor once per hit. Store offsets in tracking
        // space so both eyes see the same physical circle at the laser tip.
        if (!busy) s.ringOffsets.clear();
        if (onSurface && !app.doc_.bvhDirty && app.previewLod_ < 0) {
            const float partScale = glm::length(glm::vec3(part.transform[0]));
            const float radius = app.worldSize_ && app.worldRadius_ > 0 ? app.worldRadius_ :
                app.radiusPx_ * brush.worldPerPixel(brush.target, canvas.h) / partScale;
            if (radius > 0 && std::isfinite(radius)) {
                const auto normal = surfaceCursorNormal(app.doc_.mesh, app.doc_.bvh, surface, radius);
                surfaceCursorCircle(glm::vec3(0), normal, radius, State::ringSegments, s.ringOffsets);
                const auto toLocal = glm::conjugate(s.basis(camera));
                const auto toWorld = glm::mat3(part.transform) / s.unitsPerMetre(camera);
                for (auto& offset : s.ringOffsets) offset = toLocal * (toWorld * offset);
                s.falloff = focalRingFraction(app.focalShift_);
                s.showRing = true;
            }
        } else if (busy && s.down) {
            // Use the previous footprint while the stroke solver owns the mesh.
            s.showRing = true;
        }
        if (app.uiPrefs_.hideRingWhileStroking && pressed) s.showRing = false;
        if (!pressed) {
            release(app);
            return;
        }
        if (!s.down && (!start || app.drag_ != App::Drag::None || ImGui::GetTopMostPopupModal())) return;

        // Only the panel uses SDL mouse events. Give the brush its own perspective
        // view along the laser. Transport the axes without adding controller roll.
        const auto previous = s.down ? app.controllerCamera_->orientation()
                                     : s.basis(camera) * rotation(s.views[0].pose.orientation);
        const auto forward = previous * glm::vec3(0, 0, -1);
        brush.setOrientation(glm::quat(forward, direction) * previous);
        // Integrate tangential travel for the existing pixel-based spacing, smoothing
        // and drag tools. Lens shift makes screenRay(p) reproduce the controller ray
        // even outside the desktop viewport or on the far side of the model.
        if (!s.down) {
            const auto free = app.freeCanvasArea();
            p = {canvas.x + canvas.w * (free.x + free.z) * 0.5f,
                 canvas.y + canvas.h * (free.y + free.w) * 0.5f};
        } else {
            const auto delta = glm::conjugate(brush.orientation()) * (brush.target - s.strokePoint);
            p = s.mouse + glm::vec2(delta.x, -delta.y) / brush.worldPerPixel(brush.target, canvas.h);
        }
        brush.shift = {2 * (p.x - canvas.x) / canvas.w - 1, 1 - 2 * (p.y - canvas.y) / canvas.h};
        app.controllerCamera_ = brush;
        app.controllerMods_ = s.brushMods;
        s.strokePoint = brush.target;
        app.lastInputPen_ = false;
        app.pointerEventNs_ = SDL_GetTicksNS();
        if (!s.down) {
            s.down = true;
            app.onMouseDown(p.x, p.y, SDL_BUTTON_LEFT);
        } else {
            app.onMouseMove(p.x, p.y, p.x - s.mouse.x, p.y - s.mouse.y, false);
        }
        app.pointerEventNs_ = 0;
        s.mouse = p;
        return;
    }
    if (!hit) {
        s.overPanel = false;
        release(app);
        return;
    }
    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.timestamp = SDL_GetTicksNS();
    motion.motion.windowID = SDL_GetWindowID(app.window_);
    motion.motion.state = s.down ? SDL_BUTTON_LMASK : 0;
    motion.motion.x = p.x;
    motion.motion.y = p.y;
    motion.motion.xrel = p.x - s.mouse.x;
    motion.motion.yrel = p.y - s.mouse.y;
    s.mouse = p;
    app.handleEvent(motion);
    if (start) {
        SDL_Event button{};
        mouseButton(button, app.window_, p, true);
        app.handleEvent(button);
        s.down = true;
    } else if (!pressed) release(app);
}

void PcVr::drawCursor() const {
    if (!state_ || !state_->showRay || !state_->showPanel || !state_->overPanel) return;
    const ImVec2 p(state_->mouse.x, state_->mouse.y);
    auto* list = ImGui::GetForegroundDrawList();
    list->AddCircleFilled(p, 6, IM_COL32(0, 0, 0, 220));
    list->AddCircleFilled(p, 4, state_->down ? IM_COL32(255, 178, 50, 255) : IM_COL32(60, 225, 255, 255));
}

void PcVr::begin(App& app, int width, int height) {
    app.vrPanel_ = false;
    if (!state_) return;
    try {
        if (state_->poll()) {
            state_->start(width > 0 && height > 0);
            if (rendering()) {
                // Use a dedicated logical display. The desktop canvas still supplies
                // brush spacing and must not resize when the controller UI changes.
                app.vrPanel_ = true;
                width = int(std::round(panelW * app.uiScale_));
                height = int(std::round(panelH * app.uiScale_));
                auto& io = ImGui::GetIO();
                io.DisplaySize = ImVec2(float(width), float(height));
                io.DisplayFramebufferScale = ImVec2(float(2 * panelW) / width, float(2 * panelH) / height);
                state_->panelHeight = panelWidth * height / width;
            }
            state_->adjustBrush(app);
            if (state_->resetPressed || (state_->pickerPressed && !ImGui::GetTopMostPopupModal())) {
                release(app);
                state_->held = true;
                if (!state_->resetPressed) openPicker(Picker::Brush, {width * 0.1f, height * 0.04f});
            } else if (state_->undoPressed != state_->redoPressed && !ImGui::GetTopMostPopupModal() && !ImGui::GetIO().WantTextInput) {
                release(app);
                state_->held = true; // A held trigger must not restart the stroke we just undid.
                app.runInteractive([&] { app.runCommand(state_->redoPressed ? "redo" : "undo"); });
            } else pointer(app, width, height);
            return;
        }
    } catch (const std::exception& e) {
        SDL_Log("OpenXR frame failed: %s", e.what());
    }
    release(app);
    state_.reset();
}

void PcVr::skip(App& app) {
    begin(app, 0, 0);
    submit(app, 0, 0);
    if (state_ && !state_->running) SDL_Delay(16);
}

bool PcVr::rendering() const { return state_ && state_->begun && state_->visible; }

void PcVr::submit(App& app, int width, int height) {
    if (!state_ || !state_->begun) return;
    auto& s = *state_;
    try {
        if (!s.visible) {
            s.end();
            return;
        }
        XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                  {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        for (int i = 0; i < 2; ++i) {
            auto& eye = s.eyes[i];
            views[i].pose = s.views[i].pose;
            views[i].fov = s.views[i].fov;
            views[i].subImage = eye.render([&] {
                app.renderer_.draw(s.eyeCamera(app.camera_, s.views[i]), eye.w, eye.h, app.renderSettings_);
                s.laser(s.views[i], eye.w, eye.h);
                if (i == 0) {
                    // Mirror before releasing the image to OpenXR. Crop to the monitor aspect.
                    const float fit = std::min(float(eye.w) / width, float(eye.h) / height);
                    const int x = int((eye.w - width * fit) * 0.5f);
                    const int y = int((eye.h - height * fit) * 0.5f);
                    gl::Disable(GL_SCISSOR_TEST);
                    gl::BindFramebuffer(GL_READ_FRAMEBUFFER, eye.fbo);
                    gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                    gl::BlitFramebuffer(x, y, eye.w - x, eye.h - y, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_LINEAR);
                }
            });
        }
        XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        scene.space = s.local;
        scene.viewCount = 2;
        scene.views = views;
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        if (s.showPanel) {
            s.panel.create(s.session, s.format, 2 * panelW, 2 * panelH, false);
            ui.space = s.local;
            ui.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            ui.pose = s.panelPose;
            ui.size = {panelWidth, s.panelHeight};
            // A quad is single-sided. Turn it toward the viewer on the back
            // and clear to solid charcoal instead of drawing the controls.
            if (s.panelBack) {
                const auto q = rotation(ui.pose.orientation) * glm::quat(0, 0, 1, 0);
                ui.pose.orientation = {q.x, q.y, q.z, q.w};
            }
            ui.subImage = s.panel.render([&] {
                if (s.panelBack) gl::ClearColor(0.16f, 0.18f, 0.21f, 1.0f);
                else gl::ClearColor(0, 0, 0, 0);
                gl::Clear(GL_COLOR_BUFFER_BIT);
                if (!s.panelBack) ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            });
        }
        const XrCompositionLayerBaseHeader* layers[] = {
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&scene),
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui)};
        s.end(layers, s.showPanel ? 2 : 1);
    } catch (const std::exception& e) {
        SDL_Log("OpenXR submission failed: %s", e.what());
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        release(app);
        state_.reset();
    }
    gl::Viewport(0, 0, width, height);
}
} // namespace sf
