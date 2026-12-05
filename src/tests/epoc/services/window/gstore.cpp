#include <catch2/catch.hpp>

#include <kernel/state_archive.h>
#include <services/window/classes/gstore.h>

using namespace eka2l1;

TEST_CASE("stored draw segments come back with their current segment", "[window][snapshot]") {
    epoc::gdi_store_command_collection store;
    kernel::state_archive archive;

    auto *first = store.add_new_segment(eka2l1::rect({ 0, 0 }, { 10, 10 }), epoc::gdi_store_command_segment_redraw);
    epoc::gdi_store_command command;
    command.opcode_ = epoc::gdi_store_command_draw_rect;
    command.allocate_dynamic_data(4)[0] = 42;
    first->add_command(command);

    store.snapshot_state(archive);

    store.add_new_segment(eka2l1::rect({ 0, 0 }, { 5, 5 }), epoc::gdi_store_command_segment_non_redraw);

    for (int i = 0; i < 2; i++) {
        archive.start_loading();
        store.snapshot_state(archive);

        REQUIRE(store.get_segments().size() == 1);
        REQUIRE(store.get_current_segment() == store.get_segments()[0].get());
        REQUIRE(store.get_current_segment()->type_ == epoc::gdi_store_command_segment_redraw);
        REQUIRE(store.get_current_segment()->commands_.size() == 1);
        REQUIRE((*store.get_current_segment()->commands_[0].dynamic_data_)[0] == 42);

        store.add_new_segment(eka2l1::rect({ 0, 0 }, { 5, 5 }), epoc::gdi_store_command_segment_non_redraw);
    }
}

TEST_CASE("a missing draw segment stays missing after loading", "[window][snapshot]") {
    std::unique_ptr<epoc::gdi_store_command_segment> segment;
    kernel::state_archive archive;

    epoc::snapshot_segment(archive, segment);
    segment = std::make_unique<epoc::gdi_store_command_segment>();

    archive.start_loading();
    epoc::snapshot_segment(archive, segment);
    REQUIRE(segment == nullptr);
}
