#include "touch_controls.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../../src/common/clock.h"
#include "../../src/runtime/bindings.h"
#include "touch.frag.h"
#include "touch.vert.h"

// ---- The phone's motor ----
void phone_vibrate(float strength) {
    static SDL_Haptic* motor = [] {
        SDL_Haptic* found = nullptr;
        if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) return found;
        int n = 0;
        SDL_HapticID* ids = SDL_GetHaptics(&n);
        for (int i = 0; ids && i < n && !found; i++)   // (the gamepads' motors are in this list too)
            if (const char* name = SDL_GetHapticNameForID(ids[i]); name && strcmp(name, "VIBRATOR_SERVICE") == 0)
                found = SDL_OpenHaptic(ids[i]);
        SDL_free(ids);
        if (found && !SDL_InitHapticRumble(found)) SDL_CloseHaptic(found), found = nullptr;
        printf("[touch] the phone's motor: %s\n", found ? "yes" : "none");
        return found;
    }();
    static float last = 0;
    static double at = 0;
    if (!motor) return;
    const double now = qpc_seconds();
    strength = std::clamp(strength, 0.0f, 1.0f);
    if (strength < 0.05f) {
        if (last > 0) SDL_StopHapticRumble(motor);
        last = 0;
    } else if (now - at > 0.08 || std::fabs(strength - last) > 0.2f) {   // (each order starts the motor again)
        SDL_PlayHapticRumble(motor, strength, 120);
        last = strength;
        at = now;
    }
}

// ---- The gamepad ----
static std::atomic<float> g_rumble{0.0f};   // what its motors are asked for: the phone's (update)

void TouchControls::attach(bool on) {
    if (on == attached()) return;
    if (on) {
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;
        d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        d.name = NAME;
        d.Rumble = [](void*, Uint16 low, Uint16 high) {
            g_rumble = std::max(float(low), 0.6f * float(high)) / 65535.0f;
            phone_vibrate(g_rumble);   // (SDL says it once, however long it lasts: update() goes on with it)
            return true;
        };
        id_ = SDL_AttachVirtualJoystick(&d);
        joystick_ = id_ ? SDL_OpenJoystick(id_) : nullptr;
        if (!joystick_) printf("[touch] no on-screen gamepad: %s\n", SDL_GetError());
    } else {
        SDL_CloseJoystick(joystick_);
        SDL_DetachVirtualJoystick(id_);
        joystick_ = nullptr;
        id_ = 0;
        g_rumble = 0;
        phone_vibrate(0);
    }
    fingers_.clear();
}

void TouchControls::press(int input, float amount) {
    if (input == PAD_LT || input == PAD_RT)
        SDL_SetJoystickVirtualAxis(joystick_, input == PAD_LT ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                                   Sint16(amount > 0.5f ? 32767 : -32768));
    else if (input >= 0 && input < SDL_GAMEPAD_BUTTON_COUNT)
        SDL_SetJoystickVirtualButton(joystick_, input, amount > 0.5f);
}

// ---- The fingers ----
// Places and sizes in screen heights, from the corner nearest to each thumb
TouchControls::Button TouchControls::button(Role r) const {
    const float w = aspect_;
    switch (r) {
    case STEER: return {0.42f, 0.76f, 0.085f};
    case GAS: return {w - 0.25f, 0.74f, 0.17f};
    case BRAKE: return {w - 0.61f, 0.82f, 0.125f};
    case HAND_BRAKE: return {w - 0.60f, 0.545f, 0.08f};
    case SHIFT_UP: return {w - 0.12f, 0.44f, 0.08f};
    case SHIFT_DOWN: return {w - 0.335f, 0.44f, 0.08f};
    case VIEW: return {w - 0.12f, 0.12f, 0.07f};
    case PAUSE: return {0.12f, 0.12f, 0.07f};
    default: return {0, 0, 0};
    }
}

void TouchControls::down(SDL_FingerID id, float x, float y) {
    up(id);
    x *= aspect_;
    auto off = [&](Role r) {   // from its rim
        const Button b = button(r);
        return std::hypot(x - b.x, y - b.y) - b.r;
    };
    Role role = NONE;
    float nearest = 0.045f;   // (a little around each button counts)
    for (Role r : {SHIFT_UP, SHIFT_DOWN, HAND_BRAKE, VIEW, PAUSE})
        if (const float d = off(r); shown(r) && d < nearest) role = r, nearest = d;
    if (role != NONE && std::min(off(GAS), off(BRAKE)) < nearest) role = NONE;
    if (role == NONE) role = x < 0.45f * aspect_ ? STEER : PEDALS;
    if (role == PAUSE) pause_ = on_;
    fingers_.push_back({id, role, x, y, x, y});
}

void TouchControls::move(SDL_FingerID id, float x, float y) {
    for (Finger& f : fingers_)
        if (f.id == id && !f.gone) f.x = x * aspect_, f.y = y;
}

void TouchControls::up(SDL_FingerID id) {
    // (a tap shorter than a frame is still a press: gone once update() has seen it)
    std::erase_if(fingers_, [&](const Finger& f) { return f.id == id && f.seen; });
    for (Finger& f : fingers_)
        if (f.id == id) f.gone = true;
}

void TouchControls::release() { fingers_.clear(); }

void TouchControls::update(float aspect, bool on, bool gears) {
    if (!attached()) return;
    if (std::fabs(aspect - aspect_) > 0.001f) aspect_ = aspect, fingers_.clear();
    on_ = on, gears_ = gears;
    static bool shaking = false;
    if (const float r = g_rumble; r > 0 || shaking) phone_vibrate(r), shaking = r > 0;
    if (!on) std::fill(std::begin(held_until_), std::end(held_until_), 0.0);
    const double now = qpc_seconds();
    float amount[ROLES] = {};
    steer_ = 0;
    for (const Finger& f : fingers_) {
        if (!on) break;
        if (f.role == STEER) {
            // From where the finger came down, an eighth of the screen's width is the whole stick
            steer_ += (f.x - f.x0) / (0.12f * aspect_);
        } else if (f.role == PEDALS) {   // the nearer of the two: a thumb rolls from one to the other
            const Button g = button(GAS), b = button(BRAKE);
            const bool brake = std::hypot(f.x - b.x, f.y - b.y) - b.r < std::hypot(f.x - g.x, f.y - g.y) - g.r;
            amount[brake ? BRAKE : GAS] = 1;
        } else {
            amount[f.role] = 1;
        }
    }
    for (Finger& f : fingers_) f.seen = true;
    std::erase_if(fingers_, [](const Finger& f) { return f.gone; });
    steer_ = std::clamp(steer_, -1.0f, 1.0f);
    for (int r = 0; r < ROLES; r++) {
        if (amount[r] > 0 && shown_[r] == 0) held_until_[r] = now + 0.06;
        if (now < held_until_[r]) amount[r] = 1;
        shown_[r] = amount[r];
    }
    SDL_SetJoystickVirtualAxis(joystick_, SDL_GAMEPAD_AXIS_LEFTX, Sint16(std::lround(steer_ * 32767.0f)));
    // Whatever button each action is on (OPTIONS > CONTROLS); none: nothing to press
    static constexpr struct { Role role; int act; } ACTS[] = {{GAS, ACT_GAS}, {BRAKE, ACT_BRAKE}, {SHIFT_UP, ACT_SHIFT_UP},
        {SHIFT_DOWN, ACT_SHIFT_DOWN}, {HAND_BRAKE, ACT_HANDBRAKE}, {VIEW, ACT_VIEW}};
    static int pressed[std::size(ACTS)] = {-1, -1, -1, -1, -1, -1};
    for (size_t i = 0; i < std::size(ACTS); i++) {
        const int* in = bind_pad(ACTS[i].act);
        const int input = in[0] >= 0 ? in[0] : in[1];
        if (pressed[i] >= 0 && pressed[i] != input) press(pressed[i], 0);   // (given another button since)
        press(input, shown_[ACTS[i].role]);
        pressed[i] = input;
    }
}

// ---- The drawing ----
namespace {
struct Shape { float a[2], b[2], screen[2], r, edge, fill[4], line[4]; };
static_assert(sizeof(Shape) == 64);

// Capital letters as lines between the points of a 5 x 7 grid: x0 y0 x1 y1
const char* strokes(char c) {
    switch (c) {
    case 'A': return "0620 2046 1434";
    case 'B': return "0006 0030 3041 4142 4233 0333 3344 4445 4536 3606";
    case 'D': return "0006 0020 2042 4244 4426 2606";
    case 'E': return "0006 0040 0333 0646";
    case 'G': return "4130 3010 1001 0105 0516 1636 3645 4543 4323";
    case 'H': return "0006 4046 0343";
    case 'I': return "2026";
    case 'K': return "0006 4004 1346";
    case 'N': return "0600 0046 4640";
    case 'R': return "0006 0030 3041 4142 4233 0333 2346";
    case 'S': return "4130 3010 1001 0102 0213 1333 3344 4445 4536 3616 1605";
    case 'V': return "0026 2640";
    case 'W': return "0016 1623 2336 3640";
    default: return "";
    }
}
}  // namespace

bool TouchControls::init(VkPresenter& vk) {
    dev_ = vk.device();
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Shape)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev_, &li, nullptr, &layout_) != VK_SUCCESS) return false;
    VkShaderModule vs = vk.shader_module(spv_touch_vert, sizeof spv_touch_vert), fs = vk.shader_module(spv_touch_frag, sizeof spv_touch_frag);
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main"};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    cba.blendEnable = VK_TRUE;   // premultiplied alpha
    cba.srcColorBlendFactor = cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    const VkFormat format = vk.swap_format();
    VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rend.colorAttachmentCount = 1;
    rend.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &rend;
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vps;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = layout_;
    if (vkCreateGraphicsPipelines(dev_, vk.pipeline_cache(), 1, &gp, nullptr, &pipeline_) != VK_SUCCESS) pipeline_ = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev_, vs, nullptr);
    vkDestroyShaderModule(dev_, fs, nullptr);
    return pipeline_ != VK_NULL_HANDLE;
}

void TouchControls::shutdown() {
    if (pipeline_) vkDestroyPipeline(dev_, pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(dev_, layout_, nullptr);
    pipeline_ = VK_NULL_HANDLE, layout_ = VK_NULL_HANDLE;
}

void TouchControls::record(VkCommandBuffer cmd, VkImageView target, VkExtent2D extent) {
    if (!pipeline_ || !attached() || !on_) return;
    VkRenderingAttachmentInfo ta{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ta.imageView = target;
    ta.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ta.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    ta.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ta;
    vkCmdBeginRendering(cmd, &ri);
    const VkViewport full{0, 0, float(extent.width), float(extent.height), 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &full);
    const VkRect2D all{{0, 0}, extent};
    vkCmdSetScissor(cmd, 0, 1, &all);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);

    struct Rgba { float c[4]; };
    static constexpr Rgba GROUND{{0.02f, 0.03f, 0.06f, 0.34f}}, PRESSED{{0.85f, 0.12f, 0.10f, 0.62f}}, RIM{{1, 1, 1, 0.55f}}, INK{{1, 1, 1, 0.85f}};
    const float h = float(extent.height);
    auto shape = [&](float ax, float ay, float bx, float by, float r, float edge, const Rgba& fill, const Rgba& line) {
        Shape s{{ax * h, ay * h}, {bx * h, by * h}, {float(extent.width), h}, r * h, edge * h, {}, {}};
        memcpy(s.fill, fill.c, sizeof s.fill);
        memcpy(s.line, line.c, sizeof s.line);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof s, &s);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    };
    auto ink = [&](float ax, float ay, float bx, float by, float r = 0.0045f) { shape(ax, ay, bx, by, r, 0, INK, INK); };
    auto word = [&](const char* t, float x, float y, float size) {   // its middle, its letters' height
        const float unit = size / 6, step = 5.6f * unit;
        x -= (float(strlen(t)) * step - 1.6f * unit) / 2;
        for (; *t; t++, x += step)
            for (const char* s = strokes(*t); *s; s += s[4] ? 5 : 4)
                ink(x + float(s[0] - '0') * unit, y + float(s[1] - '3') * unit, x + float(s[2] - '0') * unit, y + float(s[3] - '3') * unit,
                    size * 0.075f);
    };
    auto disc = [&](Role r) {
        const Button b = button(r);
        shape(b.x, b.y, b.x, b.y, b.r, 0.004f, shown_[r] > 0 ? PRESSED : GROUND, RIM);
        return b;
    };

    {   // the steering: a track, the knob where the thumb has it (under the thumb while one is down)
        Button b = button(STEER);
        for (const Finger& f : fingers_)
            if (f.role == STEER) b.x = f.x0, b.y = f.y0;
        const float reach = 0.12f * aspect_;
        shape(b.x - reach, b.y, b.x + reach, b.y, 0.05f, 0.003f, GROUND, {{1, 1, 1, 0.30f}});
        for (float side : {-1.0f, 1.0f}) {
            const float x = b.x + side * (reach - 0.005f);
            ink(x - side * 0.012f, b.y - 0.018f, x + side * 0.006f, b.y);
            ink(x - side * 0.012f, b.y + 0.018f, x + side * 0.006f, b.y);
        }
        const float x = b.x + steer_ * reach;
        shape(x, b.y, x, b.y, b.r, 0.004f, steer_ != 0 ? Rgba{{0.85f, 0.12f, 0.10f, 0.5f}} : Rgba{{0.1f, 0.12f, 0.18f, 0.55f}}, RIM);
    }
    Button b = disc(GAS);
    word("GAS", b.x, b.y, 0.05f);
    b = disc(BRAKE);
    word("BRAKE", b.x, b.y, 0.036f);
    b = disc(HAND_BRAKE);
    word("HAND", b.x, b.y - 0.019f, 0.024f);
    word("BRAKE", b.x, b.y + 0.019f, 0.024f);
    if (gears_) {
        b = disc(SHIFT_UP);
        ink(b.x - 0.03f, b.y, b.x + 0.03f, b.y, 0.006f);
        ink(b.x, b.y - 0.03f, b.x, b.y + 0.03f, 0.006f);
        b = disc(SHIFT_DOWN);
        ink(b.x - 0.03f, b.y, b.x + 0.03f, b.y, 0.006f);
    }
    b = disc(VIEW);
    word("VIEW", b.x, b.y, 0.026f);
    b = disc(PAUSE);
    for (float x : {-0.015f, 0.015f}) ink(b.x + x, b.y - 0.022f, b.x + x, b.y + 0.022f, 0.006f);
    vkCmdEndRendering(cmd);
}
