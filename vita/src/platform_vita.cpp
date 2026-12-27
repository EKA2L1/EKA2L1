#include <drivers/ui/input_dialog.h>
#include <common/applauncher.h>
#include <services/internet/protocols/overall.h>
#include <services/bluetooth/protocols/overall.h>

namespace eka2l1::common {

bool launch_browser(const std::string &) {
    return false;
}

}

namespace eka2l1::drivers::ui {

bool open_input_view(
    const std::u16string &,
    int,
    input_dialog_complete_callback) {
    return false;
}

void close_input_view() {}

dialog_cancel_callback show_yes_no_dialog(
    const std::u16string &,
    const std::u16string &,
    const std::u16string &,
    yes_no_dialog_complete_callback callback) {
    if (callback)
        callback(-1);

    return [] {};
}

}

namespace eka2l1::epoc::internet {

void add_internet_stack_protocols(
    socket_server *, bool) {}

}

namespace eka2l1::epoc::bt {

void add_bluetooth_stack_protocols(
    socket_server *, midman *, bool) {}

}
