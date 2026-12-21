#pragma once
// Optional SDL3 controls shared by the standalone viewer and editor.
// Initialize SDL_INIT_GAMEPAD and feed device events on the SDL thread.
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace vera::input {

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
    SDL_Gamepad *find(SDL_JoystickID id) const {
        for (const auto &pad : pads)
            if (SDL_GetGamepadID(pad.get()) == id)
                return pad.get();
        return nullptr;
    }

    bool connected() const { return !pads.empty(); }

    void deviceEvent(const SDL_Event &e) {
        // SDL also queues ADDED for gamepads present at startup.
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
            if (find(e.gdevice.which))
                return;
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
        GamepadInput idle;
        for (const auto &pad : pads) {
            auto *p = pad.get();
            GamepadInput input;
            input.move = stick(p, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, false);
            input.look = stick(p, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, true);
            input.lift =
                trigger(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) - trigger(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            input.fast = SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_LEFT_STICK);
            if (input.active())
                return input;
            // A held boost on one device must not block a second controller.
            idle.fast |= input.fast;
        }
        return idle;
    }
};

} // namespace vera::input
