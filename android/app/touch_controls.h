// Android port: the car's controls on the screen. The fingers move a gamepad
// that exists only inside the program (SDL's virtual joystick), so the game and
// its selects take them the way they take a real one. While a real gamepad is
// connected there is no other: the screen stays clear.
#pragma once
#include <SDL3/SDL.h>

#include <utility>
#include <vector>

#include "../../src/video/vk_presenter.h"

class TouchControls {
public:
    static constexpr const char* NAME = "Touch screen";   // its gamepad's
    bool init(VkPresenter& vk);
    void shutdown();

    // The gamepad of the fingers: there, or away (a real one drives)
    void attach(bool on);
    bool attached() const { return joystick_ != nullptr; }

    // A finger, at a place in 0..1 of the screen
    void down(SDL_FingerID id, float x, float y);
    void move(SDL_FingerID id, float x, float y);
    void up(SDL_FingerID id);
    void release();   // all of them

    // Every loop: what the fingers hold, to the gamepad. on: the game has the
    // controls; gears: the car's are changed by hand (their buttons show)
    void update(float aspect, bool on, bool gears);
    bool take_pause() { return std::exchange(pause_, false); }   // the pause button, touched since

    void record(VkCommandBuffer cmd, VkImageView target, VkExtent2D extent);

private:
    enum Role { NONE, STEER, PEDALS, SHIFT_UP, SHIFT_DOWN, HAND_BRAKE, VIEW, PAUSE, GAS, BRAKE, ROLES };
    struct Finger { SDL_FingerID id; Role role; float x0, y0, x, y; bool seen = false, gone = false; };   // (x and y in screen heights)
    struct Button { float x, y, r; };
    Button button(Role r) const;
    bool shown(Role r) const { return (r != SHIFT_UP && r != SHIFT_DOWN) || gears_; }
    void press(int input, float amount);   // an input as bindings.h names them

    std::vector<Finger> fingers_;
    double held_until_[ROLES] = {};   // a short tap lasts long enough for the game to see it
    float shown_[ROLES] = {};         // how much of it is pressed, for the drawing
    float steer_ = 0;
    float aspect_ = 16.0f / 9.0f;
    bool on_ = false, gears_ = false, pause_ = false;
    SDL_JoystickID id_ = 0;
    SDL_Joystick* joystick_ = nullptr;

    VkDevice dev_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

// The phone's own motor, 0..1 (0: still). For the fingers' gamepad, and for a
// real one that has none
void phone_vibrate(float strength);
