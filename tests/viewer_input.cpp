#include "viewer_input.hpp"
#include <cstdio>
#include <stdexcept>

namespace {
using namespace vera::viewer;

void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

void testInput() {
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Vera test gamepad";
    auto id = SDL_AttachVirtualJoystick(&desc);
    check(id && SDL_InitSubSystem(SDL_INIT_GAMEPAD), "could not initialize virtual gamepad");
    Gamepads pads;
    CursorLock cursor;
    auto pump = [&](bool focused = true) {
        bool quit = false;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            // Leave physical controllers out of this test.
            if ((e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) &&
                e.gdevice.which == id) {
                pads.deviceEvent(e);
                cursor.event(e, focused);
            }
            if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
                e.gbutton.which == id) {
                cursor.event(e, focused);
                quit |= quitRequested(e, focused);
            }
        }
        return quit;
    };
    pump();
    check(SDL_GetGamepadFromID(id), "missed gamepad attached before startup");
    auto *joystick = SDL_GetGamepadJoystick(SDL_GetGamepadFromID(id));
    auto axis = [&](SDL_GamepadAxis a, Sint16 value) {
        check(SDL_SetJoystickVirtualAxis(joystick, a, value), "failed to set virtual axis");
    };
    auto button = [&](SDL_GamepadButton b, bool down) {
        check(SDL_SetJoystickVirtualButton(joystick, b, down), "failed to set virtual button");
    };

    // Virtual joystick triggers use the full signed range before SDL maps them.
    axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    axis(SDL_GAMEPAD_AXIS_LEFTX, 2200);
    axis(SDL_GAMEPAD_AXIS_RIGHTY, -3200);
    pump();
    VeraFrame frame{};
    frame.work = VERA_WORLD;
    FlyCamera camera;
    camera.step(frame, .05f, pads.poll(true));
    check(!frame.manual_camera, "stick drift interrupted the route");
    auto pose = vera::assets::route(frame.seconds);
    {
        VeraFrame staged{};
        staged.work = VERA_WORLD;
        staged.seconds = 49.99f;
        FlyCamera island;
        island.authored.emplace();
        island.authored->eye[0] = 17;
        island.authored->target[2] = -5;
        island.step(staged, .05f, {});
        check(staged.seconds >= 50 && !staged.camera_cut, "USD camera unexpectedly followed the grid route");
        island.step(staged, .05f, GamepadInput{.look = {.5f, 0}});
        check(staged.eye[0] == 17 && staged.manual_camera && staged.camera_cut,
              "lost authored pose at takeover");
    }
    axis(SDL_GAMEPAD_AXIS_RIGHTX, SDL_JOYSTICK_AXIS_MAX);
    axis(SDL_GAMEPAD_AXIS_RIGHTY, 0);
    pump();
    check(!pads.poll(false).active(), "gamepad active without focus");
    VeraFrame grid{};
    camera.step(grid, .05f, pads.poll(true));
    check(!grid.manual_camera && !grid.camera_cut, "gamepad moved the grid camera");
    camera.step(frame, .05f, pads.poll(true));
    check(frame.manual_camera && frame.camera_cut && std::ranges::equal(frame.eye, pose.eye) &&
              frame.target[0] > frame.eye[0],
          "look did not take over from the current route pose");
    frame.camera_cut = 0;
    camera.step(frame, .05f, pads.poll(true));
    check(!frame.camera_cut && std::abs(camera.yaw - .25f) < .0001f, "look speed or history reset");

    axis(SDL_GAMEPAD_AXIS_RIGHTX, 0);
    axis(SDL_GAMEPAD_AXIS_LEFTX, SDL_JOYSTICK_AXIS_MAX);
    axis(SDL_GAMEPAD_AXIS_LEFTY, SDL_JOYSTICK_AXIS_MIN);
    axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    button(SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    pump();
    auto input = pads.poll(true);
    check(input.fast && input.move.x > 0 && input.move.y < 0 &&
              std::abs(std::hypot(input.move.x, input.move.y) - 1.f) < .0001f,
          "diagonal or boost mapping");
    camera.step(frame, .1f, input);
    check(std::abs(frame.eye[1] - pose.eye[1] - 2.4f) < .0001f, "boosted ascent");
    axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    pump();
    check(pads.poll(true).lift == -1.f, "left trigger descent");

    auto pressView = [&](bool focused = true) {
        button(SDL_GAMEPAD_BUTTON_BACK, true);
        check(!pump(focused), "View should not quit");
        const bool locked = cursor.active();
        button(SDL_GAMEPAD_BUTTON_BACK, false);
        check(!pump(focused) && cursor.active() == locked, "View release changed the lock");
    };
    pressView(false);
    check(!cursor.active(), "View captured the cursor without focus");
    pressView();
    check(cursor.active(), "View did not lock the cursor");
    SDL_Event mouse{};
    mouse.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    mouse.button.button = SDL_BUTTON_RIGHT;
    cursor.event(mouse, true);
    mouse.type = SDL_EVENT_MOUSE_BUTTON_UP;
    cursor.event(mouse, true);
    check(cursor.active(), "right mouse release cancelled the gamepad lock");
    pressView();
    check(!cursor.active(), "second View press did not unlock");
    mouse.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    cursor.event(mouse, true);
    check(cursor.active(), "right drag failed after unlocking");
    pressView();
    SDL_Event lost{};
    lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    cursor.event(lost, false);
    check(!cursor.active(), "focus loss did not release both inputs");
    pressView();
    check(cursor.active(), "could not relock after focus loss");
    check(SDL_DetachVirtualJoystick(id), "could not disconnect");
    pump();
    check(!cursor.active(), "gamepad disconnect left the cursor locked");
    check(!SDL_GetGamepadFromID(id) && !pads.poll(true).active() && !pads.poll(true).fast,
          "stuck input or open gamepad after disconnect");
    id = SDL_AttachVirtualJoystick(&desc);
    pump();
    check(id && SDL_GetGamepadFromID(id), "missed hotplug");
    joystick = SDL_GetGamepadJoystick(SDL_GetGamepadFromID(id));
    button(SDL_GAMEPAD_BUTTON_START, true);
    check(!pump(false), "Options quit without focus");
    button(SDL_GAMEPAD_BUTTON_START, false);
    check(!pump(), "Options release quit");
    button(SDL_GAMEPAD_BUTTON_START, true);
    check(pump(), "Options press did not quit");
    check(SDL_DetachVirtualJoystick(id), "could not disconnect replacement");
    pump();
}
} // namespace

int main() try {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    check(SDL_Init(SDL_INIT_JOYSTICK), "joystick initialization failed");
    testInput();
    SDL_Quit();
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "%s (%s)\n", error.what(), SDL_GetError());
    SDL_Quit();
    return 1;
}
