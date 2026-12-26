/* SDL2 GameController support: two pads, hot-plug, left stick + d-pad, face buttons. */
#include "gamepad.h"
#include <string.h>

#define GAMEPAD_MAX 2
#define GAMEPAD_STICK_DEADZONE 0.5f

static SDL_GameController *s_pads[GAMEPAD_MAX];
static bool s_inited;

void gamepad_stick_to_dpad(float x, float y, GamepadState *st) {
    if (!st) return;
    if (x <= -GAMEPAD_STICK_DEADZONE) st->left = true;
    else if (x >= GAMEPAD_STICK_DEADZONE) st->right = true;
    if (y <= -GAMEPAD_STICK_DEADZONE) st->up = true;
    else if (y >= GAMEPAD_STICK_DEADZONE) st->down = true;
}

void gamepad_map_state(const GamepadState *st, GameInput *out) {
    if (!st || !out) return;
    if (st->up) out->up = true;
    if (st->down) out->down = true;
    if (st->left) out->left = true;
    if (st->right) out->right = true;
    if (st->a) out->a = true;
    if (st->b) out->b = true;
    if (st->start) out->start = true;
    if (st->select) out->select = true;
}

static int slot_of_instance(SDL_JoystickID id) {
    for (int i = 0; i < GAMEPAD_MAX; i++) {
        if (!s_pads[i]) continue;
        SDL_Joystick *js = SDL_GameControllerGetJoystick(s_pads[i]);
        if (js && SDL_JoystickInstanceID(js) == id) return i;
    }
    return -1;
}

static int first_free_slot(void) {
    for (int i = 0; i < GAMEPAD_MAX; i++) if (!s_pads[i]) return i;
    return -1;
}

static void open_device(int device_index) {
    int slot = first_free_slot();
    if (slot < 0) return;
    SDL_GameController *gc = SDL_GameControllerOpen(device_index);
    if (!gc) return;
    /* The same physical device can be announced again after a remap/duplicate event: do not
     * keep two handles for one instance id in two player slots. */
    SDL_Joystick *js = SDL_GameControllerGetJoystick(gc);
    if (js && slot_of_instance(SDL_JoystickInstanceID(js)) >= 0) {
        SDL_GameControllerClose(gc);
        return;
    }
    s_pads[slot] = gc;
}

bool gamepad_init(void) {
    if (s_inited) return true;
    /* Report face buttons by physical position (bottom = A, right = B, left = X) on every
     * controller layout, including Nintendo-style pads whose labels are swapped. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) return false;
    s_inited = true;
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n && first_free_slot() >= 0; i++) {
        if (!SDL_IsGameController(i)) continue;
        open_device(i);
    }
    return true;
}

void gamepad_shutdown(void) {
    for (int i = 0; i < GAMEPAD_MAX; i++) {
        if (s_pads[i]) {
            SDL_GameControllerClose(s_pads[i]);
            s_pads[i] = NULL;
        }
    }
    if (s_inited) {
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
        s_inited = false;
    }
}

void gamepad_handle_event(const SDL_Event *ev) {
    if (!ev || !s_inited) return;
    if (ev->type == SDL_CONTROLLERDEVICEADDED) {
        /* cdevice.which is a device index for ADDED */
        open_device(ev->cdevice.which);
    } else if (ev->type == SDL_CONTROLLERDEVICEREMOVED) {
        /* cdevice.which is a joystick instance id for REMOVED */
        int slot = slot_of_instance((SDL_JoystickID)ev->cdevice.which);
        if (slot >= 0) {
            SDL_GameControllerClose(s_pads[slot]);
            s_pads[slot] = NULL;
        }
    }
}

static void read_pad_state(SDL_GameController *gc, GamepadState *st) {
    memset(st, 0, sizeof(*st));
    if (!gc) return;
    st->up = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
    st->down = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
    st->left = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
    st->right = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
    float lx = (float)SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
    float ly = (float)SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
    gamepad_stick_to_dpad(lx, ly, st);
    st->a = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A) != 0;
    st->b = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B) != 0 ||
            SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_X) != 0 ||
            SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0 ||
            SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0 ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000 ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000;
    st->start = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_START) != 0;
    st->select = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_BACK) != 0;
}

void gamepad_poll(GameInput *p1, GameInput *p2) {
    if (s_pads[0] || s_pads[1]) SDL_GameControllerUpdate(); /* refresh axes/buttons once per frame */
    if (p1) {
        GamepadState st;
        read_pad_state(s_pads[0], &st);
        gamepad_map_state(&st, p1);
    }
    if (p2) {
        GamepadState st;
        read_pad_state(s_pads[1], &st);
        gamepad_map_state(&st, p2);
    }
}

int gamepad_count(void) {
    int n = 0;
    for (int i = 0; i < GAMEPAD_MAX; i++) if (s_pads[i]) n++;
    return n;
}
