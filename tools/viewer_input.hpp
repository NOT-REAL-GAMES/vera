#pragma once
#include <SDL3/SDL.h>
#include <vera/assets.hpp>
#include <vera/vera.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace vera::viewer {

inline bool quitRequested(const SDL_Event &e, bool focused) {
    return e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
           (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) ||
           (focused && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            e.gbutton.button == SDL_GAMEPAD_BUTTON_START);
}

// Right-drag and the gamepad toggle can independently request mouse look.
class CursorLock {
    SDL_JoystickID owner{};
    bool dragging{};

  public:
    bool active() const { return owner || dragging; }

    void event(const SDL_Event &e, bool focused) {
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            *this = {};
        } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED && e.gdevice.which == owner) {
            owner = 0;
        } else if (focused && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                   e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
            owner = owner ? 0 : e.gbutton.which;
        } else if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
                   e.button.button == SDL_BUTTON_RIGHT) {
            dragging = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        }
    }
};

struct GamepadInput {
    SDL_FPoint move{}, look{};
    float lift{};
    bool fast{};

    bool active() const { return move.x || move.y || look.x || look.y || lift; }
};

class Gamepads {
    using Pad = std::unique_ptr<SDL_Gamepad, decltype(&SDL_CloseGamepad)>;
    std::vector<Pad> pads;

    static SDL_FPoint stick(SDL_Gamepad *pad, SDL_GamepadAxis horizontal, SDL_GamepadAxis vertical,
                            bool fineLook) {
        const float x = SDL_GetGamepadAxis(pad, horizontal) / 32767.f;
        const float y = SDL_GetGamepadAxis(pad, vertical) / 32767.f;
        const float radius = std::sqrt(x * x + y * y);
        constexpr float deadZone = .15f;
        if (radius <= deadZone)
            return {};
        // Preserve direction, cap diagonal speed and give small look inputs finer control.
        const float amount = (std::min(radius, 1.f) - deadZone) / (1.f - deadZone);
        const float scale = (fineLook ? amount * amount : amount) / radius;
        return {x * scale, y * scale};
    }

    static float trigger(SDL_Gamepad *pad, SDL_GamepadAxis axis) {
        constexpr float deadZone = .05f;
        return std::max(0.f, SDL_GetGamepadAxis(pad, axis) / 32767.f - deadZone) / (1.f - deadZone);
    }

  public:
    void deviceEvent(const SDL_Event &e) {
        // SDL also queues ADDED for gamepads present at startup.
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
            Pad pad(SDL_OpenGamepad(e.gdevice.which), SDL_CloseGamepad);
            if (pad)
                pads.push_back(std::move(pad));
            else
                SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot open gamepad: %s", SDL_GetError());
        } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
            std::erase_if(pads,
                          [&](const Pad &pad) { return SDL_GetGamepadID(pad.get()) == e.gdevice.which; });
        }
    }

    GamepadInput poll(bool focused) const {
        if (!focused)
            return {};
        for (const auto &pad : pads) {
            auto *p = pad.get();
            GamepadInput input;
            input.move = stick(p, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, false);
            input.look = stick(p, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, true);
            input.lift =
                trigger(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) - trigger(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            input.fast = SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_LEFT_STICK);
            if (input.active() || input.fast)
                return input;
        }
        return {};
    }
};

struct FlyCamera {
    float yaw{}, pitch{};
    bool paused = false;
    bool turned = false;
    std::optional<VeraCamera> authored;
    void takeControl(VeraFrame &f, bool keepPose = false) {
        if (!keepPose && authored) {
            std::copy_n(authored->eye, 3, f.eye);
            std::copy_n(authored->target, 3, f.target);
        } else if (!keepPose) {
            auto c = vera::assets::route(f.seconds);
            std::copy_n(c.eye, 3, f.eye);
            std::copy_n(c.target, 3, f.target);
        }
        const float x = f.target[0] - f.eye[0], y = f.target[1] - f.eye[1], z = f.target[2] - f.eye[2];
        yaw = std::atan2(x, -z);
        pitch = std::atan2(y, std::hypot(x, z));
        turned = false;
        f.manual_camera = 1;
        f.camera_cut = 1;
    }
    void turn(float dx, float dy) {
        yaw += dx;
        pitch = std::clamp(pitch - dy, -1.55f, 1.55f);
        turned = true;
    }
    void step(VeraFrame &f, float dt, const GamepadInput &pad) {
        if (f.work == VERA_WORLD && !f.manual_camera && pad.active())
            takeControl(f);
        if (!paused) {
            f.seconds += dt;
            if (f.work == VERA_WORLD && !authored && f.seconds >= 50) {
                f.seconds = std::fmod(f.seconds, 50.0f);
                if (!f.manual_camera)
                    f.camera_cut = 1;
            }
        }
        if (!f.manual_camera)
            return;
        if (pad.look.x || pad.look.y)
            turn(2.5f * dt * pad.look.x, 2.f * dt * pad.look.y);
        const bool *key = SDL_GetKeyboardState(nullptr);
        float step = dt * ((key[SDL_SCANCODE_LSHIFT] || pad.fast) ? 24.0f : 5.0f);
        float forward = step * (key[SDL_SCANCODE_W] - key[SDL_SCANCODE_S] - pad.move.y);
        float right = step * (key[SDL_SCANCODE_D] - key[SDL_SCANCODE_A] + pad.move.x);
        float up = step * (key[SDL_SCANCODE_E] - key[SDL_SCANCODE_Q] + pad.lift);
        // Keep the exact supplied target until the user moves or looks around.
        if (!turned && !forward && !right && !up)
            return;
        turned = false;
        float look[] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        f.eye[0] += std::cos(yaw) * right;
        f.eye[1] += up;
        f.eye[2] += std::sin(yaw) * right;
        for (int i = 0; i < 3; ++i) {
            f.eye[i] += forward * look[i];
            f.target[i] = f.eye[i] + look[i];
        }
    }
};

} // namespace vera::viewer
