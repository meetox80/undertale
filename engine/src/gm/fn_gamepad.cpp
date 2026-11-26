#include "../platform/gfx.h"
#include "input.h"
#include "natives.h"

namespace gm {

namespace {

constexpr const char* PAD_GUID = "00000000000000000000000000000000";

bool first_pad(Value* a, int n) { return n > 0 && inum(a[0]) == 0; }

Value v_gamepad_is_connected(Frame&, Value* a, int n) { return Value(first_pad(a, n)); }

Value v_gamepad_is_supported(Frame&, Value*, int) { return Value(true); }

Value v_gamepad_get_device_count(Frame&, Value*, int) { return Value(1.0); }

Value v_gamepad_get_description(Frame&, Value* a, int n) { return Value(first_pad(a, n) ? profile::PAD_NAME : ""); }

Value v_gamepad_get_guid(Frame&, Value* a, int n) { return Value(first_pad(a, n) ? PAD_GUID : ""); }

Value v_gamepad_test_mapping(Frame&, Value*, int) { return Value(true); }

Value v_gamepad_button_check(Frame&, Value* a, int n) { return Value(n > 1 && first_pad(a, n) && pad_down(inum(a[1]))); }

Value v_gamepad_button_check_pressed(Frame&, Value* a, int n) { return Value(n > 1 && first_pad(a, n) && pad_pressed(inum(a[1]))); }

Value v_gamepad_button_check_released(Frame&, Value* a, int n) { return Value(n > 1 && first_pad(a, n) && pad_released(inum(a[1]))); }

Value v_gamepad_button_value(Frame&, Value* a, int n) { return Value(n > 1 && first_pad(a, n) && pad_down(inum(a[1])) ? 1.0 : 0.0); }

Value v_gamepad_axis_value(Frame&, Value*, int) { return Value(0.0); }

void add_gamepad(std::vector<Native>& out) {
    static const Native table[] = {
        {"gamepad_is_connected", v_gamepad_is_connected},
        {"gamepad_is_supported", v_gamepad_is_supported},
        {"gamepad_get_device_count", v_gamepad_get_device_count},
        {"gamepad_get_description", v_gamepad_get_description},
        {"gamepad_get_guid", v_gamepad_get_guid},
        {"gamepad_test_mapping", v_gamepad_test_mapping},
        {"gamepad_button_check", v_gamepad_button_check},
        {"gamepad_button_check_pressed", v_gamepad_button_check_pressed},
        {"gamepad_button_check_released", v_gamepad_button_check_released},
        {"gamepad_button_value", v_gamepad_button_value},
        {"gamepad_axis_value", v_gamepad_axis_value},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

NativeGroup g_group(add_gamepad);

}

}
