/*
 * Copyright (c) 2026 EKA2L1 Team.
 *
 * This file is part of EKA2L1 project.
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include <catch2/catch.hpp>

#include <dispatch/libraries/egl/snapshot.h>
#include <dispatch/libraries/gles1/def.h>
#include <dispatch/libraries/gles2/def.h>
#include <dispatch/libraries/vg/gnuVG_context.hh>
#include <dispatch/libraries/vg/gnuVG_font.hh>
#include <dispatch/libraries/vg/gnuVG_image.hh>
#include <dispatch/libraries/vg/gnuVG_mask.hh>
#include <dispatch/libraries/vg/gnuVG_paint.hh>
#include <dispatch/libraries/vg/gnuVG_path.hh>
#include <drivers/graphics/graphics.h>
#include <services/window/screen.h>

#include <map>
#include <set>
#include <vector>

using namespace eka2l1;
using namespace eka2l1::dispatch;

namespace {
    // Every object is a byte string
    class content_driver : public drivers::graphics_driver {
        drivers::handle next_ = 1;
        std::array<std::uint16_t, 16> metadata_{};

        void create(const std::uint64_t slot, const std::string &content) {
            // Creating an existing object again gives no slot
            if (!slot) {
                return;
            }

            contents[next_] = content;
            *reinterpret_cast<drivers::handle *>(slot) = next_++;
        }

    public:
        std::map<drivers::handle, std::string> contents;
        std::set<drivers::handle> bitmaps;
        unsigned completions = 0;
        std::size_t live_at_completion = 0;
        bool fail_copies = false;
        bool invalid_use = false;

        content_driver()
            : graphics_driver(drivers::graphic_api::opengl) {}

        void run() override {}
        void abort() override {}
        void update_bitmap(drivers::handle, std::size_t, const vec2 &, const vec2 &, const void *, std::size_t) override {}
        void set_viewport(const rect &) override {}
        void update_surface(void *) override {}
        void update_surface_size(const vec2 &) override {}
        void set_upscale_shader(const std::string &) override {}
        std::string get_active_upscale_shader() const override { return {}; }
        bool support_extension(drivers::graphics_driver_extension) override { return false; }
        bool query_extension_value(drivers::graphics_driver_extension_query, void *) override { return false; }

        bool copy(drivers::object_copy &request) {
            const bool is_bitmap = (request.kind_ == drivers::object_copy::kind_bitmap);

            if (fail_copies || !contents.count(request.source_) || (is_bitmap != (bitmaps.count(request.source_) != 0))) {
                return false;
            }

            if (!request.dest_) {
                request.dest_ = next_++;
                if (is_bitmap) {
                    bitmaps.insert(request.dest_);
                }
            } else if (!contents.count(request.dest_)) {
                invalid_use = true;
            }

            contents[request.dest_] = contents[request.source_];
            return true;
        }

        void submit_command_list(drivers::command_list &commands) override {
            for (std::size_t i = 0; i < commands.size_; i++) {
                drivers::command &cmd = commands.base_[i];
                int status = 0;

                switch (cmd.opcode_) {
                case drivers::graphics_driver_create_bitmap:
                    create(cmd.data_[2], "bitmap");
                    bitmaps.insert(next_ - 1);
                    break;

                case drivers::graphics_driver_create_buffer:
                    create(cmd.data_[4], "buffer");
                    break;

                case drivers::graphics_driver_create_texture:
                    create(cmd.data_[8], "texture");
                    break;

                case drivers::graphcis_driver_create_framebuffer:
                    create(cmd.data_[6], "framebuffer");
                    break;

                case drivers::graphics_driver_create_shader_module:
                    create(cmd.data_[3], std::string(reinterpret_cast<const char *>(cmd.data_[0]), cmd.data_[1]));
                    break;

                case drivers::graphics_driver_create_shader_program:
                    *reinterpret_cast<std::uint8_t **>(cmd.data_[2]) = reinterpret_cast<std::uint8_t *>(metadata_.data());
                    create(cmd.data_[3], contents[cmd.data_[0]] + contents[cmd.data_[1]]);
                    break;

                case drivers::graphics_driver_copy_objects: {
                    auto *copies = reinterpret_cast<drivers::object_copy *>(cmd.data_[0]);

                    for (std::size_t j = 0; j < cmd.data_[1]; j++) {
                        status = copy(copies[j]) ? status : -1;
                    }

                    break;
                }

                case drivers::graphics_driver_finish:
                    ++completions;
                    live_at_completion = contents.size();
                    break;

                case drivers::graphics_driver_destroy_object:
                case drivers::graphics_driver_destroy_bitmap:
                    if (cmd.data_[0]) {
                        invalid_use |= (bitmaps.erase(cmd.data_[0]) != 0) != (cmd.opcode_ == drivers::graphics_driver_destroy_bitmap);
                        invalid_use |= (contents.erase(cmd.data_[0]) != 1);
                    }
                    break;

                default:
                    break;
                }

                if (cmd.status_) {
                    *cmd.status_ = status;
                }
            }

            delete[] commands.base_;
        }
    };

    struct vg_rig {
        content_driver driver;
        egl_controller controller{ &driver };
        gnuVG::Context *context;
        gnuVG::GraphicState state{ &driver, nullptr };

        vg_rig() {
            egl_context_instance instance = std::make_unique<gnuVG::Context>();
            context = static_cast<gnuVG::Context *>(instance.get());

            const drivers::handle bitmap = drivers::create_bitmap(&driver, { 8, 8 }, 32);
            egl_surface_instance surface = std::make_unique<egl_surface>(nullptr, nullptr, vec2{ 8, 8 }, bitmap, egl_config(0));
            context->draw_surface_ = context->read_surface_ = surface.get();

            controller.add_managed_surface(surface);
            controller.make_current(1, controller.add_context(instance));
            context->on_surface_changed(&driver, nullptr, nullptr);
        }

        std::shared_ptr<gnuVG::Image> add_image(const std::string &content) {
            auto image = context->create<gnuVG::Image>(state, VG_sRGBA_8888, 4, 4, VG_IMAGE_QUALITY_NONANTIALIASED);
            flush();
            driver.contents[image->get_framebuffer()->color_buffer] = content;

            return image;
        }

        std::string content(const VGHandle handle) {
            auto image = context->get<gnuVG::Image>(handle);
            return image ? driver.contents[image->get_framebuffer()->color_buffer] : "<gone>";
        }

        void flush() {
            context->flush_to_driver(controller, &driver);
        }
    };

    struct es2_rig {
        content_driver driver;
        egl_controller controller{ &driver };
        egl_context_es2 *context;

        es2_rig() {
            egl_context_instance instance = std::make_unique<egl_context_es2>();
            context = static_cast<egl_context_es2 *>(instance.get());
            controller.make_current(1, controller.add_context(instance));
            context->make_object_issuer();
        }

        template <typename T>
        T *add(std::unique_ptr<T> object) {
            T *raw = object.get();
            gles_driver_object_instance instance = std::move(object);
            raw->assign_client_handle(static_cast<std::uint32_t>(context->objects_.add(instance)));

            return raw;
        }

        drivers::handle make_handle(const std::string &content) {
            const drivers::handle result = drivers::create_buffer(&driver, nullptr, 0, drivers::buffer_upload_hint{});
            driver.contents[result] = content;

            return result;
        }

        gles_driver_texture *add_texture(const std::string &content) {
            auto *texture = add(std::make_unique<gles_driver_texture>(*context));
            texture->try_bind(GL_TEXTURE_2D_EMU);
            texture->assign_handle(make_handle(content));

            return texture;
        }

        gles_shader_object *add_shader(const drivers::shader_module_type type, const std::string &source) {
            auto *shader = add(std::make_unique<gles_shader_object>(*context, type));
            shader->set_source(source);
            shader->compile(&driver);

            return shader;
        }

        std::string content(gles_driver_object *object) {
            const auto found = driver.contents.find(object->handle_value());
            return (found == driver.contents.end()) ? "<gone>" : found->second;
        }

        template <typename T>
        T *named(const std::uint32_t name) {
            return static_cast<T *>(context->namespace_->object_named(name));
        }
    };
}

TEST_CASE("EGL waits submit pending GLES commands before signalling completion", "[egl][gles2]") {
    epoc::config::screen screen_config{};
    screen_config.modes = {
        { 0, 1, { 8, 8 }, 0, "", epoc::display_mode::color16mu, epoc::display_mode::color16mu }
    };
    epoc::screen screen(0, screen_config);
    es2_rig rig;
    auto &driver = rig.driver;
    rig.controller.wait_gl(1);
    REQUIRE(driver.completions == 0);

    egl_surface_instance surface = std::make_unique<egl_surface>(nullptr, &screen, vec2{ 8, 8 }, 0, egl_config(0));
    rig.context->draw_surface_ = rig.context->read_surface_ = surface.get();
    rig.controller.add_managed_surface(surface);
    rig.context->cmd_builder_.destroy(rig.make_handle("queued"));
    rig.controller.wait_gl(2);
    REQUIRE(driver.completions == 0);
    REQUIRE(driver.contents.size() == 1);
    rig.controller.wait_gl(1);
    REQUIRE(driver.completions == 1);
    REQUIRE(driver.live_at_completion == 0);
    REQUIRE_FALSE(driver.invalid_use);

    rig.context->flush_to_driver(rig.controller, &driver);
    REQUIRE(driver.completions == 1);
    rig.controller.wait_gl(1);
    REQUIRE(driver.completions == 2);

    bool read_back = false;
    rig.context->draw_surface_->pixmap_readback_ = std::make_shared<std::function<void()>>([&]() { read_back = true; });
    rig.controller.wait_gl(1);
    REQUIRE(read_back);
    REQUIRE(driver.completions == 2);
}

TEST_CASE("EGL snapshots bring back overwritten and deleted objects", "[egl_snapshot]") {
    es2_rig rig;

    gles_driver_texture *kept = rig.add_texture("kept");
    gles_driver_texture *deleted = rig.add_texture("deleted");
    kept->set_size({ 16, 8 });

    const std::uint32_t kept_name = kept->client_handle();
    const std::uint32_t deleted_name = deleted->client_handle();

    auto &buffer = rig.context->buffers_[7];
    buffer = std::make_unique<gles_driver_buffer>(*rig.context);
    buffer->assign_handle(rig.make_handle("vertices"));
    buffer->assign_data_size(64);
    rig.context->buffers_[9] = nullptr;

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    // Twice: a snapshot is not used up by a restore
    for (int round = 0; round < 2; round++) {
        kept = rig.named<gles_driver_texture>(kept_name);
        rig.driver.contents[kept->handle_value()] = "overwritten";
        kept->set_size({ 4, 4 });
        rig.context->objects_.remove(deleted_name);
        const std::uint32_t late_name = rig.add(std::make_unique<gles_renderbuffer_object>(*rig.context))->client_handle();
        REQUIRE(late_name == deleted_name);
        rig.add_texture("newer");
        rig.context->buffers_.erase(7);
        rig.context->buffers_[11] = nullptr;
        rig.context->clear_color_[0] = 0.5f;

        REQUIRE(rig.controller.restore_snapshot(*snapshot));

        kept = rig.named<gles_driver_texture>(kept_name);
        CHECK(rig.content(kept) == "kept");
        CHECK(kept->size() == vec2{ 16, 8 });

        gles_driver_object *revived = rig.context->namespace_->object_named(deleted_name);
        REQUIRE(revived);
        CHECK(revived->object_type() == GLES_OBJECT_TEXTURE);
        CHECK(revived->client_handle() == deleted_name);
        CHECK(rig.content(revived) == "deleted");

        CHECK_FALSE(rig.context->namespace_->object_named(deleted_name + 1));
        REQUIRE(rig.context->buffers_.size() == 2);
        REQUIRE(rig.context->buffers_[7]);
        CHECK(rig.content(rig.context->buffers_[7].get()) == "vertices");
        CHECK(rig.context->buffers_[7]->data_size() == 64);
        CHECK_FALSE(rig.context->buffers_[9]);
        CHECK(rig.context->clear_color_[0] != 0.5f);
    }

    CHECK_FALSE(rig.driver.invalid_use);
}

TEST_CASE("EGL snapshots reconnect framebuffer attachments", "[egl_snapshot]") {
    es2_rig rig;

    gles_driver_texture *color = rig.add_texture("color");
    const std::uint32_t color_name = color->client_handle();
    auto *framebuffer = rig.add(std::make_unique<gles_framebuffer_object>(*rig.context));
    const std::uint32_t framebuffer_name = framebuffer->client_handle();
    framebuffer->set_attachment(color, GL_COLOR_ATTACHMENT0_EMU, 0);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    rig.context->objects_.remove(color_name);

    SECTION("Framebuffer kept") {}
    SECTION("Framebuffer deleted") {
        rig.context->objects_.remove(framebuffer_name);
    }

    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    framebuffer = rig.named<gles_framebuffer_object>(framebuffer_name);

    kernel::state_archive links;
    framebuffer->snapshot_links(links);
    links.start_loading();

    std::uint32_t attached = 0;
    links(attached);
    CHECK(attached == color_name);

    // The texture must know its framebuffer, or this would leave it dangling
    rig.context->objects_.remove(color_name);

    kernel::state_archive links_after;
    framebuffer->snapshot_links(links_after);
    links_after.start_loading();
    links_after(attached);
    CHECK(attached == 0);
}

TEST_CASE("EGL snapshots rebuild programs from what they were linked with", "[egl_snapshot]") {
    es2_rig rig;

    auto *vertex = rig.add_shader(drivers::shader_module_type::vertex, "void main() { gl_Position = vec4(0.0); }");
    auto *fragment = rig.add_shader(drivers::shader_module_type::fragment, "void main() { gl_FragColor = vec4(1.0); }");
    REQUIRE(vertex->is_last_compile_ok());

    auto *program = rig.add(std::make_unique<gles_program_object>(*rig.context));
    const std::uint32_t program_name = program->client_handle();
    program->attach(vertex);
    program->attach(fragment);
    program->link(&rig.driver);
    REQUIRE(program->is_linked());

    const std::string linked = rig.content(program);
    const drivers::handle linked_handle = program->handle_value();
    rig.context->using_program_ = program;

    SECTION("Unchanged programs are kept") {
        auto snapshot = rig.controller.capture_snapshot();
        REQUIRE(snapshot);
        REQUIRE(rig.controller.restore_snapshot(*snapshot));
        CHECK(program->handle_value() == linked_handle);
        CHECK(program->attached_shaders_count() == 2);
    }

    SECTION("Relinked programs") {
        auto snapshot = rig.controller.capture_snapshot();
        REQUIRE(snapshot);
        fragment->set_source("void main() { gl_FragColor = vec4(0.0); }");
        fragment->compile(&rig.driver);
        program->detach(fragment);
        program->attach(fragment);
        program->link(&rig.driver);
        REQUIRE(rig.content(program) != linked);
        REQUIRE(rig.controller.restore_snapshot(*snapshot));
        CHECK(program->is_linked());
        CHECK(rig.content(program) == linked);
        CHECK(program->attached_shaders_count() == 2);
    }

    SECTION("Deleted programs") {
        auto snapshot = rig.controller.capture_snapshot();
        REQUIRE(snapshot);
        rig.context->using_program_ = nullptr;
        rig.context->objects_.remove(program_name);
        REQUIRE(rig.controller.restore_snapshot(*snapshot));

        program = rig.named<gles_program_object>(program_name);
        REQUIRE(program);
        CHECK(program->is_linked());
        CHECK(rig.content(program) == linked);
        CHECK(rig.context->using_program_ == program);
    }

    CHECK_FALSE(rig.driver.invalid_use);
}

TEST_CASE("EGL swap intervals are clamped per draw surface and restored", "[egl][egl_snapshot]") {
    es2_rig rig;
    egl_surface_instance owned = std::make_unique<egl_surface>(nullptr, nullptr, vec2{ 8, 8 }, 0, egl_config(0));
    auto *surface = owned.get();
    rig.controller.add_managed_surface(owned);
    egl_surface other(nullptr, nullptr, vec2{ 8, 8 }, 0, egl_config(0));
    REQUIRE(surface->wait_for_vsync_);
    surface->set_swap_interval(-1);
    CHECK_FALSE(surface->wait_for_vsync_);
    surface->set_swap_interval(0);
    CHECK_FALSE(surface->wait_for_vsync_);
    CHECK(other.wait_for_vsync_);
    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);
    surface->set_swap_interval(2);
    CHECK(surface->wait_for_vsync_);
    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    CHECK_FALSE(surface->wait_for_vsync_);
}

TEST_CASE("EGL snapshots restore surface pixels", "[egl_snapshot]") {
    es2_rig rig;

    const drivers::handle bitmap = drivers::create_bitmap(&rig.driver, { 8, 8 }, 32);
    rig.driver.contents[bitmap] = "frame";
    egl_surface_instance surface = std::make_unique<egl_surface>(nullptr, nullptr, vec2{ 8, 8 }, bitmap, egl_config(0));
    rig.controller.add_managed_surface(surface);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);
    rig.driver.contents[bitmap] = "later frame";
    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    CHECK(rig.driver.contents[bitmap] == "frame");
}

TEST_CASE("EGL snapshots bring back endpoints and their images", "[egl_snapshot]") {
    es2_rig rig;

    auto image = std::make_shared<egl_image>();
    image->driver_ = &rig.driver;
    image->bitmap_ = drivers::create_bitmap(&rig.driver, { 8, 8 }, 32);
    const drivers::handle bitmap = image->bitmap_;
    const std::uint32_t image_handle = rig.controller.add_image(std::move(image));

    auto endpoint = std::make_unique<egl_endpoint>();
    endpoint->acquired_revision_ = 3;
    endpoint->streaming_ = true;
    const std::uint32_t endpoint_handle = rig.controller.add_endpoint(std::move(endpoint));

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    rig.controller.get_endpoint(endpoint_handle)->acquired_revision_ = 4;
    rig.controller.remove_endpoint(endpoint_handle);
    REQUIRE(rig.controller.remove_image(image_handle));
    CHECK(rig.driver.contents.count(bitmap));

    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    REQUIRE(rig.controller.get_endpoint(endpoint_handle));
    CHECK(rig.controller.get_endpoint(endpoint_handle)->acquired_revision_ == 3);
    CHECK(rig.controller.get_endpoint(endpoint_handle)->streaming_);
    REQUIRE(rig.controller.get_image(image_handle));
    CHECK(rig.controller.get_image(image_handle)->bitmap_ == bitmap);

    snapshot.reset();
    REQUIRE(rig.controller.remove_image(image_handle));
    CHECK_FALSE(rig.driver.contents.count(bitmap));
}

TEST_CASE("EGL snapshots refuse another set of contexts or surfaces", "[egl_snapshot]") {
    es2_rig rig;
    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);
    REQUIRE(rig.controller.can_restore(*snapshot));

    SECTION("Context added") {
        egl_context_instance other = std::make_unique<egl_context_es1>();
        const egl_context_handle handle = rig.controller.add_context(other);
        CHECK_FALSE(rig.controller.can_restore(*snapshot));
        CHECK_FALSE(rig.controller.restore_snapshot(*snapshot));

        rig.controller.remove_context(handle);
    }

    SECTION("Surface added") {
        egl_surface_instance surface = std::make_unique<egl_surface>(nullptr, nullptr, vec2{ 8, 8 },
            drivers::create_bitmap(&rig.driver, { 8, 8 }, 32), egl_config(0));
        rig.controller.add_managed_surface(surface);
        CHECK_FALSE(rig.controller.can_restore(*snapshot));
    }

    SECTION("Driver replaced") {
        content_driver other;
        rig.controller.set_graphics_driver(&other);
        CHECK_FALSE(rig.controller.can_restore(*snapshot));
        rig.controller.set_graphics_driver(&rig.driver);
    }
}

TEST_CASE("EGL snapshots bring back OpenVG images", "[egl_snapshot]") {
    vg_rig rig;

    const VGHandle kept = rig.add_image("kept")->get_handle();
    const VGHandle deleted = rig.add_image("deleted")->get_handle();
    const VGHandle child = rig.context->get<gnuVG::Image>(deleted)->vgChildImage(1, 1, 2, 2);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    for (int round = 0; round < 2; round++) {
        rig.driver.contents[rig.context->get<gnuVG::Image>(kept)->get_framebuffer()->color_buffer] = "overwritten";
        rig.context->dereference(rig.state, deleted);
        rig.context->dereference(rig.state, child);
        rig.flush();

        const VGHandle late = rig.add_image("late")->get_handle();
        const VGHandle late_child = rig.context->get<gnuVG::Image>(kept)->vgChildImage(0, 0, 2, 2);
        CHECK(late == deleted);

        REQUIRE(rig.controller.restore_snapshot(*snapshot));

        CHECK(rig.content(kept) == "kept");
        CHECK(rig.content(deleted) == "deleted");
        CHECK(rig.content(child) == "deleted");
        CHECK(rig.context->get<gnuVG::Image>(child)->vgGetParent() == rig.context->get<gnuVG::Image>(deleted).get());

        // The discarded child must not be handed out again
        const VGHandle new_child = rig.context->get<gnuVG::Image>(kept)->vgChildImage(0, 0, 2, 2);
        CHECK(rig.context->get<gnuVG::Image>(new_child));
        CHECK(late_child != VG_INVALID_HANDLE);
        rig.flush();
        rig.context->dereference(rig.state, new_child);
        rig.flush();
    }

    snapshot.reset();
    rig.context->dereference(rig.state, deleted);
    rig.context->dereference(rig.state, child);
    rig.flush();
    CHECK(rig.content(kept) == "kept");
    CHECK_FALSE(rig.driver.invalid_use);
}

TEST_CASE("EGL snapshots bring back OpenVG images that live in a bitmap", "[egl_snapshot]") {
    vg_rig rig;

    auto image = rig.add_image("texture");
    auto *framebuffer = image->get_framebuffer();
    const drivers::handle texture = framebuffer->color_buffer;
    const drivers::handle bitmap = drivers::create_bitmap(&rig.driver, { 4, 4 }, 32);
    framebuffer->color_buffer = bitmap;
    framebuffer->color_buffer_is_bitmap = true;
    rig.driver.contents[bitmap] = "shared";

    // An EGLImage has pixels of its own, which nothing changes
    const drivers::handle external = drivers::create_bitmap(&rig.driver, { 4, 4 }, 32);
    rig.context->create<gnuVG::Image>(external, VG_sRGBA_8888, 4, 4, nullptr);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    rig.driver.contents[bitmap] = "later";
    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    CHECK(framebuffer->color_buffer == bitmap);
    CHECK(rig.driver.contents[bitmap] == "shared");

    // A texture again since the snapshot
    framebuffer->color_buffer = texture;
    framebuffer->color_buffer_is_bitmap = false;
    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    CHECK(framebuffer->color_buffer_is_bitmap);
    CHECK(rig.driver.bitmaps.count(framebuffer->color_buffer));
    CHECK(rig.content(image->get_handle()) == "shared");

    snapshot.reset();
    rig.flush();
    CHECK_FALSE(rig.driver.invalid_use);
}

TEST_CASE("EGL snapshots keep OpenVG objects that outlive their handle", "[egl_snapshot]") {
    vg_rig rig;

    const VGHandle paint = rig.context->create<gnuVG::Paint>()->get_handle();
    const VGHandle font = rig.context->create<gnuVG::Font>(1)->get_handle();
    const VGHandle image = rig.add_image("glyph")->get_handle();
    const VGfloat zero[2] = { 0.0f, 0.0f };

    rig.context->get<gnuVG::Font>(font)->vgSetGlyphToImage(0, rig.context->get<gnuVG::Image>(image), zero, zero);
    rig.context->get<gnuVG::Paint>(paint)->vgPaintPattern(rig.context->get<gnuVG::Image>(image));
    rig.context->get<gnuVG::Paint>(paint)->vgSetColor(0x11223344);

    std::weak_ptr<gnuVG::Image> watch = rig.context->get<gnuVG::Image>(image);
    const drivers::handle texture = watch.lock()->get_framebuffer()->color_buffer;
    rig.context->dereference(rig.state, image);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    rig.driver.contents[texture] = "overwritten";
    rig.context->get<gnuVG::Font>(font)->vgClearGlyph(0);
    rig.context->get<gnuVG::Paint>(paint)->vgPaintPattern(nullptr);
    rig.context->get<gnuVG::Paint>(paint)->vgSetColor(0);
    rig.context->dereference(rig.state, font);
    rig.flush();

    REQUIRE(rig.controller.restore_snapshot(*snapshot));
    CHECK(rig.driver.contents[texture] == "glyph");
    CHECK(rig.context->get<gnuVG::Paint>(paint)->vgGetColor() == 0x11223344);
    CHECK(rig.context->get<gnuVG::Paint>(paint)->pattern == watch.lock());
    CHECK(rig.context->get<gnuVG::Font>(font)->vgGetParameteri(VG_FONT_NUM_GLYPHS) == 1);

    snapshot.reset();
    rig.flush();
    CHECK_FALSE(watch.expired());

    rig.context->get<gnuVG::Font>(font)->vgClearGlyph(0);
    rig.context->get<gnuVG::Paint>(paint)->vgPaintPattern(nullptr);
    rig.flush();
    CHECK(watch.expired());
}

TEST_CASE("EGL snapshots restore OpenVG paths and matrices", "[egl_snapshot]") {
    vg_rig rig;

    const VGHandle path = rig.context->create<gnuVG::Path>(VG_PATH_DATATYPE_F, 1.0f, 0.0f, VG_PATH_CAPABILITY_ALL)->get_handle();
    const VGubyte segments[] = { VG_MOVE_TO_ABS, VG_LINE_TO_ABS };
    const VGfloat coordinates[] = { 1.0f, 2.0f, 3.0f, 4.0f };
    rig.context->get<gnuVG::Path>(path)->vgAppendPathData(2, segments, coordinates);
    rig.context->vgTranslate(5.0f, 6.0f);

    auto snapshot = rig.controller.capture_snapshot();
    REQUIRE(snapshot);

    rig.context->get<gnuVG::Path>(path)->vgClearPath(VG_PATH_CAPABILITY_ALL);
    rig.context->vgLoadIdentity();
    REQUIRE(rig.controller.restore_snapshot(*snapshot));

    CHECK(rig.context->get<gnuVG::Path>(path)->s_coordinates == std::vector<VGfloat>{ 1.0f, 2.0f, 3.0f, 4.0f });
    VGfloat matrix[9];
    rig.context->vgGetMatrix(matrix);
    CHECK(matrix[6] == 5.0f);
    CHECK(matrix[7] == 6.0f);
}

TEST_CASE("Relinking without shaders releases the program once", "[gles2]") {
    es2_rig rig;
    auto *vertex = rig.add_shader(drivers::shader_module_type::vertex, "void main() { gl_Position = vec4(0.0); }");
    auto *fragment = rig.add_shader(drivers::shader_module_type::fragment, "void main() { gl_FragColor = vec4(1.0); }");
    auto *program = rig.add(std::make_unique<gles_program_object>(*rig.context));
    program->attach(vertex);
    program->attach(fragment);
    program->link(&rig.driver);
    program->detach(fragment);
    program->link(&rig.driver);
    program->link(&rig.driver);

    CHECK(program->handle_value() == 0);
    CHECK(rig.context->linked_program_cleanup_.size() == 1);
}

TEST_CASE("An ES2 texture attachment keeps its pixels at non-unit display scale", "[egl][gles2][fbo_scale]") {
    es2_rig rig;
    epoc::config::screen screen_config{};
    screen_config.modes = {
        { 0, 1, { 16, 8 }, 0, "", epoc::display_mode::color16mu, epoc::display_mode::color16mu }
    };
    epoc::screen screen(0, screen_config);
    screen.display_scale_factor = 2.0f;
    egl_surface surface(nullptr, &screen, vec2{ 16, 8 }, 0, egl_config(0));
    rig.context->draw_surface_ = &surface;
    rig.context->read_surface_ = &surface;
    auto *color = rig.add_texture("color");
    color->set_size({ 16, 8 });
    color->set_internal_format(GL_RGBA_EMU);
    auto *fb = rig.add(std::make_unique<gles_framebuffer_object>(*rig.context));
    fb->set_attachment(color, GL_COLOR_ATTACHMENT0_EMU, 0);
    CHECK(fb->ready_for_draw(rig.controller, &rig.driver) == 0);
    surface.current_scale_ = 2.0f;
    CHECK(rig.context->draw_target_scale() == 2.0f);
    rig.context->binded_framebuffer_ = 1;
    CHECK(rig.context->draw_target_scale() == 1.0f);
    rig.context->binded_framebuffer_ = 0;
    screen.display_scale_factor = 3.0f;
    CHECK(fb->ready_for_draw(rig.controller, &rig.driver) == 0);
    rig.context->draw_surface_ = nullptr;
    rig.context->read_surface_ = nullptr;
}

TEST_CASE("A pooled framebuffer has one owner", "[gles2]") {
    es2_rig rig;
    epoc::config::screen screen_config{};
    screen_config.modes = {
        { 0, 1, { 16, 8 }, 0, "", epoc::display_mode::color16mu, epoc::display_mode::color16mu }
    };
    epoc::screen screen(0, screen_config);
    egl_surface surface(nullptr, &screen, vec2{ 16, 8 }, 0, egl_config(0));
    rig.context->draw_surface_ = &surface;
    rig.context->read_surface_ = &surface;
    const drivers::handle pooled = rig.make_handle("framebuffer");
    rig.context->framebuffer_pool_.push(pooled);

    gles_framebuffer_object *framebuffers[2];
    for (auto &framebuffer : framebuffers) {
        gles_driver_texture *color = rig.add_texture("color");
        color->set_size({ 16, 8 });
        color->set_internal_format(GL_RGBA_EMU);
        framebuffer = rig.add(std::make_unique<gles_framebuffer_object>(*rig.context));
        framebuffer->set_attachment(color, GL_COLOR_ATTACHMENT0_EMU, 0);
        framebuffer->ready_for_draw(rig.controller, &rig.driver);
    }

    CHECK(framebuffers[0]->handle_value() == pooled);
    CHECK(framebuffers[1]->handle_value() != pooled);
    CHECK(rig.context->framebuffer_pool_.empty());
    rig.context->draw_surface_ = nullptr;
    rig.context->read_surface_ = nullptr;
}

TEST_CASE("Relinking the program in use makes it current again", "[gles2]") {
    es2_rig rig;
    auto *program = rig.add(std::make_unique<gles_program_object>(*rig.context));
    program->attach(rig.add_shader(drivers::shader_module_type::vertex, "void main() { gl_Position = vec4(0.0); }"));
    auto *fragment = rig.add_shader(drivers::shader_module_type::fragment, "void main() { gl_FragColor = vec4(1.0); }");
    program->attach(fragment);
    program->link(&rig.driver);
    program->detach(fragment);
    program->attach(rig.add_shader(drivers::shader_module_type::fragment, "void main() { gl_FragColor = vec4(0.0); }"));

    rig.context->previous_using_program_ = program;
    program->link(&rig.driver);

    CHECK_FALSE(rig.context->previous_using_program_);
}

TEST_CASE("A framebuffer needs no color attachment", "[gles2]") {
    es2_rig rig;
    epoc::config::screen screen_config{};
    screen_config.modes = {
        { 0, 1, { 16, 8 }, 0, "", epoc::display_mode::color16mu, epoc::display_mode::color16mu }
    };
    epoc::screen screen(0, screen_config);
    egl_surface surface(nullptr, &screen, vec2{ 16, 8 }, 0, egl_config(0));
    rig.context->draw_surface_ = &surface;
    rig.context->read_surface_ = &surface;

    gles_driver_texture *depth = rig.add_texture("depth");
    depth->set_size({ 16, 8 });
    depth->set_internal_format(GL_DEPTH_COMPONENT16_EMU);
    auto *framebuffer = rig.add(std::make_unique<gles_framebuffer_object>(*rig.context));
    framebuffer->set_attachment(depth, GL_DEPTH_ATTACHMENT_EMU, 0);

    CHECK(framebuffer->ready_for_draw(rig.controller, &rig.driver) == 0);
    CHECK(framebuffer->handle_value() != 0);
    rig.context->draw_surface_ = nullptr;
    rig.context->read_surface_ = nullptr;
}

TEST_CASE("Mask layers can be created", "[openvg]") {
    vg_rig rig;

    CHECK_NOTHROW(rig.context->create<gnuVG::MaskLayer>(rig.state, 4, 4));
    rig.flush();
}

TEST_CASE("EGL snapshots own their copies", "[egl_snapshot]") {
    es2_rig rig;
    rig.add_texture("first");
    rig.add_texture("second");
    const std::size_t before = rig.driver.contents.size();

    SECTION("Released with the snapshot") {
        auto snapshot = rig.controller.capture_snapshot();
        REQUIRE(snapshot);
        REQUIRE(rig.driver.contents.size() == before + 2);
        snapshot.reset();
        CHECK(rig.driver.contents.size() == before);
    }

    SECTION("Left to a driver that goes away") {
        auto snapshot = rig.controller.capture_snapshot();
        REQUIRE(snapshot);
        snapshot->forget_driver();
        snapshot.reset();
        CHECK(rig.driver.contents.size() == before + 2);
    }

    SECTION("A failed copy makes no snapshot") {
        rig.driver.fail_copies = true;
        CHECK_FALSE(rig.controller.capture_snapshot());
        CHECK(rig.driver.contents.size() == before);
    }

    CHECK_FALSE(rig.driver.invalid_use);
}
