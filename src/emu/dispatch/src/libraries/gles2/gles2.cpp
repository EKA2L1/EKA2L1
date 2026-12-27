/*
 * Copyright (c) 2022 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project.
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the free software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <dispatch/libraries/gles_shared/utils.h>
#include <dispatch/libraries/gles2/gles2.h>
#include <dispatch/libraries/gles2/def.h>

#include <common/algorithm.h>
#include <dispatch/dispatcher.h>
#include <drivers/graphics/graphics.h>
#include <system/epoc.h>
#include <services/window/screen.h>
#include <kernel/kernel.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

namespace eka2l1::dispatch {
    std::string get_es2_extensions(drivers::graphics_driver *driver) {
        std::string original_list = GLES2_STATIC_STRING_EXTENSIONS;
        if (driver->support_extension(drivers::graphics_driver_extension_anisotrophy_filtering)) {
            original_list += "GL_EXT_texture_filter_anisotropic ";
        }
        return original_list;
    }

    egl_context_es2 *get_es2_active_context(system *sys) {
        if (!sys) {
            return nullptr;
        }

        dispatcher *dp = sys->get_dispatcher();
        if (!dp) {
            return nullptr;
        }

        kernel_system *kern = sys->get_kernel_system();
        if (!kern) {
            return nullptr;
        }

        kernel::thread *crr_thread = kern->crr_thread();
        if (!crr_thread) {
            return nullptr;
        }

        dispatch::egl_controller &controller = dp->get_egl_controller();
        kernel::uid crr_thread_uid = crr_thread->unique_id();

        egl_context *context = controller.current_context(crr_thread_uid);
        if (!context) {
            // GL error state belongs to a context; with none current there is nowhere to record it.
            return nullptr;
        }

        if (context->context_type() != EGL_GLES2_CONTEXT) {
            controller.push_error(crr_thread_uid, GL_INVALID_OPERATION);
            return nullptr;
        }

        egl_context_es2 *es2_context = reinterpret_cast<egl_context_es2*>(context);
        es2_context->make_object_issuer();

        return es2_context;
    }

    gles_shader_object::gles_shader_object(egl_context_es_shared &ctx, const drivers::shader_module_type module_type)
        : gles_driver_object(ctx)
        , module_type_(module_type)
        , compile_ok_(false)
        , delete_pending_(false)
        , source_changed_(false) {
    }

    static drivers::handle create_shader_module_from_guest_source(drivers::graphics_driver *drv, const std::string &source,
        const drivers::shader_module_type module_type, std::string *compile_info) {
        std::string changed_source = source;

        if (changed_source.substr(0, 8) == "#version") {
            std::size_t pos = changed_source.find_first_of('\n');
            if (pos == std::string::npos) {
                return 0;
            }
            changed_source.erase(changed_source.begin(), changed_source.begin() + pos + 1);
        }

        // Add version and qualifiers for shader that is missing it
        if (drv->is_stricted() || drv->support_extension(drivers::graphics_driver_extension_glsl_es_100)) {
            changed_source.insert(0, "#version 100\n");

            std::string str_precision;
            if (module_type == drivers::shader_module_type::fragment) {
                str_precision += "precision mediump float;\n";
            } else {
                str_precision += "precision highp float;\n";
            }

            std::size_t pos_to_insert = changed_source.rfind("extension");
            if (pos_to_insert != std::string::npos) {
                std::size_t pos_to_end_insert = changed_source.find("\n", pos_to_insert);
                if (pos_to_end_insert != std::string::npos) {
                    changed_source.insert(pos_to_end_insert + 1, str_precision);
                }
            } else {
                // 13 = strlen(#version 100\n)
                changed_source.insert(13, str_precision);
            }
        } else {
            changed_source.insert(0, "#version 120\n");

            if (!drv->support_extension(drivers::graphics_driver_extension_float_precision_qualifier)) {
                changed_source = common::replace_all(changed_source, "precision mediump float", "");
                changed_source = common::replace_all(changed_source, "precision highp float", "");
                changed_source = common::replace_all(changed_source, "precision lowp float", "");
                changed_source = common::replace_all(changed_source, "highp", "");
                changed_source = common::replace_all(changed_source, "lowp", "");
                changed_source = common::replace_all(changed_source, "mediump", "");
            }
        }

        return drivers::create_shader_module(drv, changed_source.data(), changed_source.length(), module_type, compile_info);
    }

    void gles_shader_object::compile(drivers::graphics_driver *drv) {
        if (!source_changed_) {
            // Don't waste time compile, when nothing has really changed!
            return;
        }

        if ((source_.substr(0, 8) == "#version") && (source_.find('\n') == std::string::npos)) {
            compile_ok_ = false;
            compile_info_ = "ERROR: Shader has empty content!";
            source_changed_ = false;

            return;
        }

        cleanup_current_driver_module();
        driver_handle_ = create_shader_module_from_guest_source(drv, source_, module_type_, &compile_info_);
        compiled_source_ = source_;

        if (!driver_handle_) {
            compile_ok_ = false;
        } else {
            compile_ok_ = true;
        }

        source_changed_ = false;
    }

    void gles_shader_object::cleanup_current_driver_module() {
        if (driver_handle_) {
            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.compiled_shader_cleanup_.push(driver_handle_);
        }
    }

    void gles_shader_object::set_source(const std::string &source) {
        if (source != source_) {
            source_ = source;
            source_changed_ = true;
        }
    }
    
    void gles_shader_object::attach_to(gles_program_object *program) {
        if (std::find(attached_programs_.begin(), attached_programs_.end(), program) == attached_programs_.end()) {
            attached_programs_.push_back(program);
        }
    }
    
    void gles_shader_object::detach_from(gles_program_object *program) {
        auto ite = std::find(attached_programs_.begin(), attached_programs_.end(), program);
        if (ite != attached_programs_.end()) {
            attached_programs_.erase(ite);
        }

        if (attached_programs_.empty() && delete_pending_) {
            delete_pending_ = false;

            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.objects_.remove(client_handle_);
        }
    }

    void gles_program_object::cleanup_current_driver_program() {
        if (driver_handle_) {
            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.linked_program_cleanup_.push(driver_handle_);
            driver_handle_ = 0;

            if (es2_ctx.previous_using_program_ == this) {
                es2_ctx.previous_using_program_ = nullptr;
            }
        }

        dirty_uniform_locations_.clear();
        uniform_datas_.clear();
    }
    
    void gles_shader_object::delete_object() {
        if (attached_programs_.empty()) {
            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.objects_.remove(client_handle_);
        } else {
            delete_pending_ = true;
        }
    }

    gles_program_object::gles_program_object(egl_context_es_shared &ctx)
        : gles_driver_object(ctx)
        , attached_vertex_shader_(nullptr)
        , attached_fragment_shader_(nullptr)
        , linked_(false)
        , one_module_changed_(false)
        , delete_pending_(false) {
    }

    gles_program_object::~gles_program_object() {
        cleanup_current_driver_program();

        if (attached_vertex_shader_) {
            attached_vertex_shader_->detach_from(this);
        }

        if (attached_fragment_shader_) {
            attached_fragment_shader_->detach_from(this);
        }
    }

    void gles_program_object::delete_from_object_store() {
        egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
        es2_ctx.objects_.remove(client_handle_);
    }

    void gles_program_object::on_unbound() {
        if (delete_pending_) {
            delete_from_object_store();
        }
    }

    void gles_program_object::delete_object() {
        egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
        if (es2_ctx.using_program_ == this)  {
            set_delete_pending();
        } else {
            delete_from_object_store();
        }
    }

    bool gles_program_object::attach(gles_shader_object *obj) {
        if (!obj) {
            return false;
        }

        if (obj->get_shader_module_type() == drivers::shader_module_type::vertex) {
            if (!attached_vertex_shader_) {
                attached_vertex_shader_ = obj;
                one_module_changed_ = true;
                obj->attach_to(this);

                return true;
            }
        } else {
            if (!attached_fragment_shader_) {
                attached_fragment_shader_ = obj;
                one_module_changed_ = true;
                obj->attach_to(this);

                return true;
            }
        }

        return false;
    }

    bool gles_program_object::detach(gles_shader_object *obj) {
        if (!obj) {
            return false;
        }

        if (obj->get_shader_module_type() == drivers::shader_module_type::vertex) {
            if (attached_vertex_shader_ == obj) {
                attached_vertex_shader_ = nullptr;
                one_module_changed_ = true;
                obj->detach_from(this);

                return true;
            }
        } else {
            if (attached_fragment_shader_ == obj) {
                attached_fragment_shader_ = nullptr;
                one_module_changed_ = true;
                obj->detach_from(this);

                return true;
            }
        }

        return false;
    }

    void gles_program_object::link(drivers::graphics_driver *drv) {
        if (!one_module_changed_) {
            if (linked_) {
                goto APPLY_PENDING_ROUTES;
            }

            return;
        }

        cleanup_current_driver_program();
        linked_ = false;

        if (!attached_fragment_shader_ || !attached_vertex_shader_) {
            return;
        }

        driver_handle_ = drivers::create_shader_program(drv, attached_vertex_shader_->handle_value(), attached_fragment_shader_->handle_value(),
            &metadata_, &link_log_);

        linked_ = (driver_handle_ != 0);
        linked_vertex_source_ = attached_vertex_shader_->get_compiled_source();
        linked_fragment_source_ = attached_fragment_shader_->get_compiled_source();
        one_module_changed_ = false;

APPLY_PENDING_ROUTES:
        attrib_bind_routes_.clear();
        attrib_bind_routes_reverse_.clear();

        for (const auto &route_request: pending_attrib_binds_) {
            const std::int32_t res = metadata_.get_attribute_binding(route_request.first.c_str());
            if (res >= 0) {
                attrib_bind_routes_.emplace(route_request.second, res);
                attrib_bind_routes_reverse_.emplace(res, route_request.second);
            }
        }

        pending_attrib_binds_.clear();
    }
    
    void gles_program_object::bind_attribute_to_index(const std::string &attrib_name, const int new_index) {
        pending_attrib_binds_[attrib_name] = new_index;
    }

    std::optional<int> gles_program_object::get_routed_attribute_num(const int original_index, const bool reverse) {
        std::map<int, int> *map_to_search = &attrib_bind_routes_;
        if (reverse) {
            map_to_search = &attrib_bind_routes_reverse_;
        }

        auto result = map_to_search->find(original_index);
        if (result != map_to_search->end()) {
            return result->second;
        }

        return std::nullopt;
    }

    std::uint32_t gles_program_object::set_uniform_data(const int binding, const std::uint8_t *data, const std::int32_t data_size,
        const std::int32_t actual_count, drivers::shader_var_type var_type, const std::uint32_t extra_flags) {
        if (!linked_) {
            return GL_INVALID_OPERATION;
        }

        if (actual_count <= 0) {
            return GL_INVALID_VALUE;
        }

        auto cached_ite = uniform_datas_.find(binding);
        if (cached_ite != uniform_datas_.end()) {
            gles_uniform_variable_data_info &cached_data = cached_ite->second;
            if (cached_data.cached_var_type_ != var_type) {
                return GL_INVALID_OPERATION;
            }

            cached_data.data_.resize(data_size);
            cached_data.extra_flags_ = extra_flags;
            std::memcpy(cached_data.data_.data(), data, data_size);
            dirty_uniform_locations_.insert(binding);

            return GL_NO_ERROR;
        }

        std::string name;
        std::int32_t current_iterate_binding = 0;
        std::int32_t current_iterate_array_size = 0;
        drivers::shader_var_type current_iterate_var_type = drivers::shader_var_type::none;

        bool found = false;

        for (std::int32_t i = 0; i < metadata_.get_uniform_count(); i++) {
            metadata_.get_uniform_info(i, name, current_iterate_binding, current_iterate_var_type, current_iterate_array_size);
            if (binding == current_iterate_binding) {
                if ((current_iterate_array_size == 1) && (actual_count > 1)) {
                    return GL_INVALID_OPERATION;
                }
                if ((current_iterate_var_type == drivers::shader_var_type::sampler2d) || (current_iterate_var_type == drivers::shader_var_type::sampler_cube)) {
                    if (var_type != drivers::shader_var_type::integer) {
                        return GL_INVALID_OPERATION;
                    }
                }
                found = true;
                break;
            }
        }

        if (!found) {
            return GL_INVALID_OPERATION;
        }
        
        gles_uniform_variable_data_info info_push;

        info_push.data_.resize(data_size);
        info_push.extra_flags_ = extra_flags;
        info_push.cached_var_type_ = var_type;

        std::memcpy(info_push.data_.data(), data, data_size);
        uniform_datas_.emplace(binding, std::move(info_push));
        dirty_uniform_locations_.insert(binding);

        return GL_NO_ERROR;
    }

    bool gles_program_object::prepare_for_draw() {
        if (!linked_) {
            return false;
        }

        if ((static_cast<egl_context_es2&>(context())).previous_using_program_ != this) {
            context().cmd_builder_.use_program(driver_handle_);
        }

        for (int dirty_location: dirty_uniform_locations_) {
            const gles_uniform_variable_data_info &info = uniform_datas_[dirty_location];
            if (info.extra_flags_ & gles_uniform_variable_data_info::EXTRA_FLAG_MATRIX_NEED_TRANSPOSE) {
                // Manual transpose
                std::uint32_t width = 2;

                if (info.cached_var_type_ == drivers::shader_var_type::mat2) {
                    width = 2;
                } else if (info.cached_var_type_ == drivers::shader_var_type::mat3) {
                    width = 3;
                } else {
                    width = 4;
                }

                float data_temp[16]; 
                std::memcpy(data_temp, info.data_.data(), info.data_.size());

                for (std::uint32_t i = 0; i < width; i++) {
                    for (std::uint32_t j = i + 1; j < width; j++) {
                        std::swap(data_temp[i * width + j], data_temp[j * width + i]);
                    }
                }

                context().cmd_builder_.set_dynamic_uniform(dirty_location, info.cached_var_type_, data_temp, info.data_.size());
            } else {
                context().cmd_builder_.set_dynamic_uniform(dirty_location, info.cached_var_type_, info.data_.data(), info.data_.size());
            }
        }

        dirty_uniform_locations_.clear();
        return true;
    }

    void gles_shader_object::snapshot_state(kernel::state_archive &ar) {
        std::string compiled_source = compiled_source_;
        bool compiled = (driver_handle_ != 0);

        ar(source_, compile_info_, compile_ok_, delete_pending_, source_changed_, compiled_source, compiled);

        if (!ar.loading() || ((compiled == (driver_handle_ != 0)) && (compiled_source == compiled_source_))) {
            return;
        }

        cleanup_current_driver_module();
        driver_handle_ = 0;
        compiled_source_ = compiled_source;
        rebuild_needed_ = compiled;
    }

    void gles_shader_object::drop_links() {
        attached_programs_.clear();
    }

    bool gles_shader_object::finish_restore(drivers::graphics_driver *drv) {
        if (!rebuild_needed_) {
            return true;
        }

        rebuild_needed_ = false;
        driver_handle_ = create_shader_module_from_guest_source(drv, compiled_source_, module_type_, nullptr);

        return driver_handle_ != 0;
    }

    void gles_program_object::snapshot_state(kernel::state_archive &ar) {
        std::string vertex_source = linked_vertex_source_;
        std::string fragment_source = linked_fragment_source_;
        std::map<int, gles_uniform_variable_data_info> uniforms = uniform_datas_;
        bool linked = linked_;

        ar(link_log_, one_module_changed_, delete_pending_, attrib_bind_routes_, attrib_bind_routes_reverse_,
            pending_attrib_binds_, vertex_source, fragment_source, uniforms, linked);

        if (!ar.loading()) {
            return;
        }

        if (linked && linked_ && (vertex_source == linked_vertex_source_) && (fragment_source == linked_fragment_source_)) {
            // The driver program keeps what was set since; GL's initial value is zero
            for (auto &[location, info] : uniform_datas_) {
                std::fill(info.data_.begin(), info.data_.end(), static_cast<std::uint8_t>(0));
                uniforms.emplace(location, std::move(info));
            }
        } else {
            cleanup_current_driver_program();
            linked_ = false;
            rebuild_needed_ = linked;
        }

        linked_vertex_source_ = std::move(vertex_source);
        linked_fragment_source_ = std::move(fragment_source);
        uniform_datas_ = std::move(uniforms);
        dirty_uniform_locations_.clear();

        for (const auto &uniform : uniform_datas_) {
            dirty_uniform_locations_.insert(uniform.first);
        }
    }

    void gles_program_object::drop_links() {
        attached_vertex_shader_ = nullptr;
        attached_fragment_shader_ = nullptr;
    }

    void gles_program_object::snapshot_links(kernel::state_archive &ar) {
        std::uint32_t vertex_name = namespace_.name_of(attached_vertex_shader_);
        std::uint32_t fragment_name = namespace_.name_of(attached_fragment_shader_);

        ar(vertex_name, fragment_name);

        if (!ar.loading()) {
            return;
        }

        attached_vertex_shader_ = static_cast<gles_shader_object *>(namespace_.object_named(vertex_name));
        attached_fragment_shader_ = static_cast<gles_shader_object *>(namespace_.object_named(fragment_name));

        for (gles_shader_object *shader : { attached_vertex_shader_, attached_fragment_shader_ }) {
            if (shader) {
                shader->attach_to(this);
            }
        }
    }

    bool gles_program_object::finish_restore(drivers::graphics_driver *drv) {
        if (!rebuild_needed_) {
            return true;
        }

        rebuild_needed_ = false;

        const drivers::handle vertex = create_shader_module_from_guest_source(drv, linked_vertex_source_,
            drivers::shader_module_type::vertex, nullptr);
        const drivers::handle fragment = create_shader_module_from_guest_source(drv, linked_fragment_source_,
            drivers::shader_module_type::fragment, nullptr);

        if (vertex && fragment) {
            driver_handle_ = drivers::create_shader_program(drv, vertex, fragment, &metadata_, nullptr);
            linked_ = (driver_handle_ != 0);
        }

        drivers::graphics_command_builder builder;

        for (const drivers::handle module : { vertex, fragment }) {
            if (module) {
                builder.destroy(module);
            }
        }

        drivers::command_list commands = builder.retrieve_command_list();
        drv->submit_command_list(commands);

        return linked_;
    }

    void gles_renderbuffer_object::snapshot_state(kernel::state_archive &ar) {
        ar(format_, size_);
    }

    void gles_framebuffer_object::drop_links() {
        set_attachment(nullptr, GL_COLOR_ATTACHMENT0_EMU, 0);
        set_attachment(nullptr, GL_DEPTH_ATTACHMENT_EMU, 0);
        set_attachment(nullptr, GL_STENCIL_ATTACHMENT_EMU, 0);
    }

    void gles_framebuffer_object::snapshot_links(kernel::state_archive &ar) {
        std::uint32_t color_name = namespace_.name_of(attached_color_);
        std::uint32_t depth_name = namespace_.name_of(attached_depth_);
        std::uint32_t stencil_name = namespace_.name_of(attached_stencil_);

        ar(color_name, depth_name, stencil_name);

        if (ar.loading()) {
            set_attachment(namespace_.object_named(color_name), GL_COLOR_ATTACHMENT0_EMU, 0);
            set_attachment(namespace_.object_named(depth_name), GL_DEPTH_ATTACHMENT_EMU, 0);
            set_attachment(namespace_.object_named(stencil_name), GL_STENCIL_ATTACHMENT_EMU, 0);

            // The attachments may be backed by other driver objects now
            color_changed_ = true;
            depth_changed_ = true;
            stencil_changed_ = true;
        }

        ar(attached_color_face_index_, attached_depth_face_index_, attached_stencil_face_index_);
    }

    void egl_context_es2::snapshot_state(kernel::state_archive &ar) {
        std::uint32_t program_name = namespace_->name_of(using_program_);

        egl_context_es_shared::snapshot_state(ar);
        ar(binded_renderbuffer_, binded_framebuffer_, program_name, attributes_, texture_units_, attributes_enabled_,
            previous_first_index_);

        if (ar.loading()) {
            using_program_ = static_cast<gles_program_object *>(namespace_->object_named(program_name));
            previous_using_program_ = nullptr;
            framebuffer_need_reconfigure_ = true;
        }
    }

    gles_shader_object::~gles_shader_object() {
        // Programs may outlive this shader when a context tears down its objects.
        delete_pending_ = false;
        const auto programs = attached_programs_;
        for (gles_program_object *program: programs) {
            program->detach(this);
        }

        cleanup_current_driver_module();
    }
    
    gles_renderbuffer_object::gles_renderbuffer_object(egl_context_es_shared &ctx)
        : gles_driver_object(ctx)
        , format_(0) {
    }

    gles_renderbuffer_object::~gles_renderbuffer_object() {
        for (std::size_t i = 0; i < attached_fbs_.size(); i++) {
            attached_fbs_[i]->force_detach(this);
        }
        if (driver_handle_) {
            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.renderbuffer_pool_.push(driver_handle_);
        }
    }

    static bool gl_enum_to_driver_texture_format_storage_fb(const std::uint32_t format, drivers::texture_format &format_driver) {
        switch (format) {
        case GL_RGBA4_EMU:
            format_driver = drivers::texture_format::rgba4;
            break;

        case GL_RGB5_A1_EMU:
            format_driver = drivers::texture_format::rgb5_a1;
            break;

        case GL_RGB565_EMU:
            format_driver = drivers::texture_format::rgb565;
            break;

        case GL_DEPTH_COMPONENT16_EMU:
            format_driver = drivers::texture_format::depth16;
            break;

        case GL_DEPTH_COMPONENT24_OES:
            format_driver = drivers::texture_format::depth24;
            break;

        case GL_STENCIL_INDEX8_EMU:
            format_driver = drivers::texture_format::stencil8;
            break;

        case GL_DEPTH24_STENCIL8_OES:
            format_driver = drivers::texture_format::depth24_stencil8;
            break;

        case GL_RGBA_EMU:
            format_driver = drivers::texture_format::rgba;
            break;

        case GL_RGB_EMU:
            format_driver = drivers::texture_format::rgb;
            break;

        default:
            return false;
        }

        return true;
    }

    std::uint32_t gles_renderbuffer_object::make_storage(drivers::graphics_driver *drv, const eka2l1::vec2 &size, const std::uint32_t format) {
        if ((format != GL_RGBA4_EMU) && (format != GL_RGB5_A1_EMU) && (format != GL_RGB565_EMU) && (format != GL_DEPTH_COMPONENT16_EMU)
            && (format != GL_DEPTH_COMPONENT24_OES) && (format != GL_STENCIL_INDEX8_EMU) && (format != GL_DEPTH24_STENCIL8_OES)) {
            return GL_INVALID_ENUM;
        }

        drivers::texture_format format_driver;
        if (!gl_enum_to_driver_texture_format_storage_fb(format, format_driver)) {
            return GL_INVALID_ENUM;
        }

        format_ = format;
        size_ = size;

        egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
        bool need_recreate = true;

        if (!driver_handle_) {
            if (!es2_ctx.renderbuffer_pool_.empty()) {
                driver_handle_ = es2_ctx.renderbuffer_pool_.top();
                es2_ctx.renderbuffer_pool_.pop();
            } else {
                driver_handle_ = drivers::create_renderbuffer(drv, size, format_driver);
                need_recreate = false;

                if (!driver_handle_) {
                    return GL_INVALID_OPERATION;
                }
            }
        }

        if (need_recreate) {
            context().cmd_builder_.recreate_renderbuffer(driver_handle_, size, format_driver);
        }

        return 0;
    }

    void gles_renderbuffer_object::attach_to(gles_framebuffer_object *obj) {
        if (std::find(attached_fbs_.begin(), attached_fbs_.end(), obj) == attached_fbs_.end()) {
            attached_fbs_.push_back(obj);
        }
    }

    void gles_renderbuffer_object::detach_from(gles_framebuffer_object *obj) {
        auto ite = std::find(attached_fbs_.begin(), attached_fbs_.end(), obj);

        if (ite != attached_fbs_.end()) {
            attached_fbs_.erase(ite);
        }
    }

    gles_framebuffer_object::gles_framebuffer_object(egl_context_es_shared &ctx)
        : gles_driver_object(ctx)
        , attached_color_(nullptr)
        , attached_depth_(nullptr)
        , attached_stencil_(nullptr)
        , attached_color_face_index_(0)
        , attached_depth_face_index_(0)
        , attached_stencil_face_index_(0)
        , color_changed_(false)
        , depth_changed_(false)
        , stencil_changed_(false) {

    }

    void gles_framebuffer_object::force_detach(gles_driver_object *obj) {
        if (!obj) {
            return;
        }

        if (attached_color_ == obj) {
            attached_color_ = nullptr;
        }

        if (attached_depth_ == obj) {
            attached_depth_ = nullptr;
        }

        if (attached_stencil_ == obj) {
            attached_stencil_ = nullptr;
        }
    }

    void gles_framebuffer_object::on_texture_destruction(gles_driver_texture *texture) {
        force_detach(texture);
    }

    gles_framebuffer_object::~gles_framebuffer_object() {
        if (attached_color_) {
            if (attached_color_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                reinterpret_cast<gles_renderbuffer_object*>(attached_color_)->detach_from(this);
            } else {
                reinterpret_cast<gles_driver_texture*>(attached_color_)->remove_texture_observer(this);
            }
        }

        if (attached_depth_) {
            if (attached_depth_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                reinterpret_cast<gles_renderbuffer_object*>(attached_depth_)->detach_from(this);
            } else {
                reinterpret_cast<gles_driver_texture*>(attached_depth_)->remove_texture_observer(this);
            }
        }

        if (attached_stencil_ && (attached_stencil_ != attached_depth_)) {
            if (attached_stencil_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                reinterpret_cast<gles_renderbuffer_object*>(attached_stencil_)->detach_from(this);
            } else {
                reinterpret_cast<gles_driver_texture*>(attached_stencil_)->remove_texture_observer(this);
            }
        }

        if (driver_handle_) {
            egl_context_es2 &es2_ctx = static_cast<egl_context_es2&>(context());
            es2_ctx.framebuffer_pool_.push(driver_handle_);
        }
    }

    std::uint32_t gles_framebuffer_object::set_attachment(gles_driver_object *object, const std::uint32_t attachment_type, const int face_index) {
        if (object && (object->object_type() != GLES_OBJECT_TEXTURE) && (object->object_type() != GLES_OBJECT_RENDERBUFFER)) {
            return GL_INVALID_OPERATION;
        }

        switch (attachment_type) {
        case GL_COLOR_ATTACHMENT0_EMU:
            if (attached_color_ != object) {
                if (attached_color_) {
                    if (attached_color_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_color_)->detach_from(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_color_)->remove_texture_observer(this);
                    }
                }

                attached_color_ = object;

                if (attached_color_) {
                    if (attached_color_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_color_)->attach_to(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_color_)->add_texture_observer(this);
                    }
                }

                color_changed_ = true;
            }

            if (attached_color_face_index_ != face_index) {
                attached_color_face_index_ = face_index;
                color_changed_ = true;
            }

            break;

        case GL_DEPTH_ATTACHMENT_EMU:
            if (attached_depth_ != object) {
                if (attached_depth_) {
                    if (attached_depth_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_depth_)->detach_from(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_depth_)->remove_texture_observer(this);
                    }
                }

                attached_depth_ = object;
                
                if (attached_depth_) {
                    if (attached_depth_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_depth_)->attach_to(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_depth_)->add_texture_observer(this);
                    }
                }

                depth_changed_ = true;
            }

            if (attached_depth_face_index_ != face_index) {
                attached_depth_face_index_ = face_index;
                depth_changed_ = true;
            }

            break;

        case GL_STENCIL_ATTACHMENT_EMU:
            if (attached_stencil_ != object) {
                if (attached_stencil_) {
                    if (attached_stencil_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_stencil_)->detach_from(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_stencil_)->remove_texture_observer(this);
                    }
                }

                attached_stencil_ = object;

                if (attached_stencil_) {
                    if (attached_stencil_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_stencil_)->attach_to(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_stencil_)->add_texture_observer(this);
                    }
                }

                stencil_changed_ = true;
            }

            if (attached_stencil_face_index_ != face_index) {
                attached_stencil_face_index_ = face_index;
                stencil_changed_ = true;
            }

            break;

        case GL_DEPTH_STENCIL_OES_EMU:
            if (attached_depth_ != object) {
                if (attached_depth_) {
                    if (attached_depth_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_depth_)->detach_from(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_depth_)->remove_texture_observer(this);
                    }
                }

                attached_depth_ = object;
                attached_stencil_ = object;

                if (attached_depth_) {
                    if (attached_depth_->object_type() == GLES_OBJECT_RENDERBUFFER) {
                        reinterpret_cast<gles_renderbuffer_object*>(attached_depth_)->attach_to(this);
                    } else {
                        reinterpret_cast<gles_driver_texture*>(attached_depth_)->add_texture_observer(this);
                    }
                }

                depth_changed_ = true;
                stencil_changed_ = true;
            }

            if (attached_depth_face_index_ != face_index) {
                attached_depth_face_index_ = face_index;
                attached_stencil_face_index_ = face_index;

                depth_changed_ = true;
                stencil_changed_ = true;
            }

            break;
        }

        return GL_NO_ERROR;
    }

    std::uint32_t gles_framebuffer_object::completed() const {
        if (!attached_color_ && !attached_depth_ && !attached_stencil_) {
            return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EMU;
        }

        std::uint32_t internal_format = 0;

        eka2l1::vec2 available_sizes[3];
        std::uint32_t available_size_count = 0;

        if (attached_color_) {
            if (attached_color_->object_type() == GLES_OBJECT_TEXTURE) {
                const gles_driver_texture *tex_color = reinterpret_cast<const gles_driver_texture*>(attached_color_);

                internal_format = tex_color->internal_format();
                available_sizes[available_size_count++] = tex_color->size();
            } else {
                internal_format = reinterpret_cast<const gles_renderbuffer_object*>(attached_color_)->get_format();
                available_sizes[available_size_count++] = reinterpret_cast<const gles_renderbuffer_object*>(attached_color_)->get_size();
            }

            if ((internal_format != GL_RGBA4_EMU) && (internal_format != GL_RGB5_A1_EMU) && (internal_format != GL_RGB565_EMU)
                && (internal_format != GL_RGBA_EMU) && (internal_format != GL_RGB_EMU)) {
                return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
            }
        }

        if (attached_depth_ || attached_stencil_) {
            if (attached_depth_ && (attached_depth_ == attached_stencil_)) {
                if (attached_depth_->object_type() == GLES_OBJECT_TEXTURE) {
                    if (reinterpret_cast<const gles_driver_texture*>(attached_depth_)->internal_format() != GL_DEPTH24_STENCIL8_OES) {
                        return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                    }

                    available_sizes[available_size_count++] = reinterpret_cast<const gles_driver_texture*>(attached_depth_)->size();
                } else {
                    if (reinterpret_cast<const gles_renderbuffer_object*>(attached_depth_)->get_format() != GL_DEPTH24_STENCIL8_OES) {
                        return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                    }

                    available_sizes[available_size_count++] = reinterpret_cast<const gles_renderbuffer_object*>(attached_depth_)->get_size();
                }
            } else {
                if (attached_depth_) {
                    if (attached_depth_->object_type() == GLES_OBJECT_TEXTURE) {
                        if (reinterpret_cast<const gles_driver_texture*>(attached_depth_)->internal_format() != GL_DEPTH_COMPONENT16_EMU) {
                            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                        }

                        available_sizes[available_size_count++] = reinterpret_cast<const gles_driver_texture*>(attached_depth_)->size();
                    } else {
                        const std::uint32_t depth_format = reinterpret_cast<const gles_renderbuffer_object*>(attached_depth_)->get_format();
                        if ((depth_format != GL_DEPTH_COMPONENT16_EMU) && (depth_format != GL_DEPTH_COMPONENT24_OES)) {
                            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                        }

                        available_sizes[available_size_count++] = reinterpret_cast<const gles_renderbuffer_object*>(attached_depth_)->get_size();
                    }
                }

                if (attached_stencil_) {
                    if (attached_stencil_->object_type() == GLES_OBJECT_TEXTURE) {
                        if (reinterpret_cast<const gles_driver_texture*>(attached_stencil_)->internal_format() != GL_STENCIL_INDEX8_EMU) {
                            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                        }

                        available_sizes[available_size_count++] = reinterpret_cast<const gles_driver_texture*>(attached_stencil_)->size();
                    } else {
                        if (reinterpret_cast<const gles_renderbuffer_object*>(attached_stencil_)->get_format() != GL_STENCIL_INDEX8_EMU) {
                            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
                        }

                        available_sizes[available_size_count++] = reinterpret_cast<const gles_renderbuffer_object*>(attached_stencil_)->get_size();
                    }
                }
            }
        }

        for (std::uint32_t i = 0; i < available_size_count - 1; i++) {
            if (available_sizes[i] != available_sizes[i + 1]) {
                return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS_EMU;
            }
        }

        return GL_FRAMEBUFFER_COMPLETE_EMU;
    }

    std::uint32_t gles_framebuffer_object::ready_for_draw(egl_controller &controller, drivers::graphics_driver *drv) {
        std::uint32_t err = completed();
        
        if (err != GL_FRAMEBUFFER_COMPLETE_EMU) {
            return err;
        }

        egl_context_es2 &es2_context = static_cast<egl_context_es2&>(context());
        bool need_manual_set = true;

        if (!driver_handle_) {
            if (!es2_context.framebuffer_pool_.empty()) {
                driver_handle_ = es2_context.framebuffer_pool_.top();
                es2_context.framebuffer_pool_.pop();

                // It still has the attachments of its previous owner
                color_changed_ = true;
                depth_changed_ = true;
                stencil_changed_ = true;
            } else {
                drivers::handle color_buffer_local = attached_color_ ? attached_color_->handle_value() : 0;
                driver_handle_ = drivers::create_framebuffer(drv, &color_buffer_local, &attached_color_face_index_, attached_color_ ? 1 : 0,
                    attached_depth_ ? attached_depth_->handle_value() : 0, attached_depth_face_index_,
                    attached_stencil_ ? attached_stencil_->handle_value() : 0, attached_stencil_face_index_);

                if (!driver_handle_) {
                    LOG_ERROR(HLE_DISPATCHER, "Unable to instantiate framebuffer object!");
                    return GL_FRAMEBUFFER_UNSUPPORTED_EMU;
                }

                need_manual_set = false;
            }
        }

        if (need_manual_set) {
            if (color_changed_) {
                context().cmd_builder_.set_framebuffer_color_buffer(driver_handle_, (attached_color_ ? 
                    attached_color_->handle_value() : 0), attached_color_face_index_, 0);

                color_changed_ = false;
            }

            if (depth_changed_ || stencil_changed_) {
                context().cmd_builder_.set_framebuffer_depth_stencil_buffer(driver_handle_, attached_depth_ ? 
                    attached_depth_->handle_value() : 0, attached_depth_face_index_,
                    attached_stencil_ ? attached_stencil_->handle_value() : 0, attached_stencil_face_index_);

                depth_changed_ = false;
                stencil_changed_ = false;
            }
        }

        // Flush passed renderpass
        context().flush_to_driver(controller, drv);

        color_changed_ = false;
        depth_changed_ = false;
        stencil_changed_ = false;

        context().cmd_builder_.bind_framebuffer(driver_handle_, drivers::framebuffer_bind_read_draw);
        return 0;
    }

    bool gles_framebuffer_object::get_pair_read_specs(std::uint32_t &format, std::uint32_t &ttype) const {
        if (!attached_color_) {
            return false;
        }
        
        std::uint32_t internal_format = 0;
        if (attached_color_->object_type() == GLES_OBJECT_TEXTURE) {
            const gles_driver_texture *tex_color = reinterpret_cast<const gles_driver_texture*>(attached_color_);

            internal_format = tex_color->internal_format();
        } else {
            internal_format = reinterpret_cast<const gles_renderbuffer_object*>(attached_color_)->get_format();
        }

        switch (internal_format) {
        case GL_RGBA4_EMU:
            format = GL_RGBA_EMU;
            ttype = GL_UNSIGNED_SHORT_4_4_4_4_EMU;
            break;

        case GL_RGB5_A1_EMU:
            format = GL_RGBA_EMU;
            ttype = GL_UNSIGNED_SHORT_5_5_5_1_EMU;
            break;

        case GL_RGB565_EMU:
            format = GL_RGB_EMU;
            ttype = GL_UNSIGNED_SHORT_5_6_5_EMU;
            break;

        case GL_RGBA_EMU:
            format = GL_RGBA_EMU;
            ttype = GL_UNSIGNED_BYTE_EMU;
            break;

        case GL_RGB_EMU:
            format = GL_RGB_EMU;
            ttype = GL_UNSIGNED_BYTE_EMU;
            break;

        default:
            return false;
        }

        return true;
    }

    std::uint32_t gles_framebuffer_object::format_compatible_for_read(const std::uint32_t format, const std::uint32_t type) const {
        // This pair is always accepted.
        if ((format == GL_RGBA_EMU) && (type == GL_UNSIGNED_BYTE_EMU)) {
            return 0;
        }

        std::uint32_t expected_format = 0;
        std::uint32_t expected_dt = 0;

        if (!get_pair_read_specs(expected_format, expected_dt)) {
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU;
        }

        if ((expected_format != format) || (expected_dt != type)) {
            return GL_INVALID_OPERATION;
        }

        return 0;
    }

    egl_context_es2::egl_context_es2(std::shared_ptr<gles_object_namespace> shared_namespace)
        : egl_context_es_shared(std::move(shared_namespace))
        , binded_renderbuffer_(0)
        , binded_framebuffer_(0)
        , previous_using_program_(nullptr)
        , using_program_(nullptr)
        , framebuffer_need_reconfigure_(true)
        , attributes_enabled_(false)
        , previous_first_index_(0)
        , input_descs_(0) {
        std::fill(texture_units_.begin(), texture_units_.end(), 0);
    }

    void egl_context_es2::on_buffer_deleted(const std::uint32_t name) {
        for (auto &attribute : attributes_) {
            if (attribute.buffer_obj_ == name) {
                attribute.buffer_obj_ = 0;
            }
        }
    }

    void egl_context_es2::destroy(drivers::graphics_driver *driver, drivers::graphics_command_builder &builder) {
        while (!compiled_shader_cleanup_.empty()) {
            builder.destroy(compiled_shader_cleanup_.front());
            compiled_shader_cleanup_.pop();
        }

        while (!linked_program_cleanup_.empty()) {
            builder.destroy(linked_program_cleanup_.front());
            linked_program_cleanup_.pop();
        }

        while (!renderbuffer_pool_.empty()) {
            builder.destroy(renderbuffer_pool_.top());
            renderbuffer_pool_.pop();
        }

        while (!framebuffer_pool_.empty()) {
            builder.destroy(framebuffer_pool_.top());
            framebuffer_pool_.pop();
        }

        if (input_descs_) {
            cmd_builder_.destroy(input_descs_);
        }

        egl_context_es_shared::destroy(driver, builder);
    }

    void egl_context_es2::flush_to_driver(egl_controller &controller, drivers::graphics_driver *drv, const bool is_frame_swap_flush) {
        // Force sync again in the list
        previous_using_program_ = nullptr;
        framebuffer_need_reconfigure_ = true;

        egl_context_es_shared::flush_to_driver(controller, drv, is_frame_swap_flush);
    }

    bool egl_context_es2::retrieve_vertex_buffer_slot(std::vector<drivers::handle> &vertex_buffers_alloc, drivers::graphics_driver *drv,
        kernel::process *crr_process, const gles_vertex_attrib &attrib, const std::int32_t first_index, const std::int32_t vcount,
        std::uint32_t &res, int &offset, bool &attrib_not_persistent) {
        const gles2_vertex_attrib &attrib_es2 = static_cast<const gles2_vertex_attrib&>(attrib);
        if (attrib_es2.use_constant_vcomp_ != 0) {
            if (attrib_es2.constant_vcomp_count_ == 0) {
                return true;
            }

            std::size_t offset_sizet = 0;

            if (!vertex_buffer_pusher_.is_initialized()) {
                vertex_buffer_pusher_.initialize(common::MB(8));
            }

            // Upload constant data
            drivers::handle handle_retrieved = vertex_buffer_pusher_.push_buffer(drv, reinterpret_cast<const std::uint8_t*>(attrib_es2.constant_data_),
                attrib_es2.constant_vcomp_count_ * 4, offset_sizet);

            offset = static_cast<int>(offset_sizet);
            auto ite = std::find(vertex_buffers_alloc.begin(), vertex_buffers_alloc.end(), handle_retrieved);
            if (ite != vertex_buffers_alloc.end()) {
                res = static_cast<std::uint32_t>(std::distance(vertex_buffers_alloc.begin(), ite));
            } else {
                res = static_cast<std::uint32_t>(vertex_buffers_alloc.size());
                vertex_buffers_alloc.push_back(handle_retrieved);
            }

            attrib_not_persistent = false;

            return true;
        }

        return egl_context_es_shared::retrieve_vertex_buffer_slot(vertex_buffers_alloc, drv, crr_process, attrib, first_index, vcount, res,
            offset, attrib_not_persistent);
    }

    static gles_framebuffer_object *get_binded_framebuffer_object_gles(egl_context_es2 *ctx, dispatch::egl_controller &controller) {
        gles_driver_object_instance *obj = ctx->objects_.get(ctx->binded_framebuffer_);
        if (!obj || ((*obj)->object_type() != GLES_OBJECT_FRAMEBUFFER)) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return nullptr;
        }

        return reinterpret_cast<gles_framebuffer_object*>(obj->get());
    }

    std::uint32_t egl_context_es2::bind_texture(const std::uint32_t target, const std::uint32_t tex) {
        if (tex == 0) {
            texture_units_[active_texture_unit_] = 0;
            return 0;
        }
        auto *obj = objects_.get(tex);
        if (!obj || !obj->get() || (*obj)->object_type() != GLES_OBJECT_TEXTURE) {
            if (obj && !obj->get()) {
                // The capacity is still enough. Someone has deleted the texture that should not be ! (yes, Pet Me by mBounce)
                LOG_WARN(HLE_DISPATCHER, "Texture name {} was previously deleted, generate a new one"
                    " (only because the slot is empty)!", tex);
                *obj = std::make_unique<gles_driver_texture>(*this);
            } else {
                return GL_INVALID_OPERATION;
            }
        }
        if (obj && (*obj).get()) {
            std::uint32_t bind_res = reinterpret_cast<gles_driver_texture*>((*obj).get())->try_bind(target);
            if (bind_res != 0) {
                return bind_res;
            }
        }

        texture_units_[active_texture_unit_] = tex;
        return 0;
    }
    
    gles_driver_texture *egl_context_es2::binded_texture() {
        if (texture_units_[active_texture_unit_] == 0) {
            return nullptr;
        }

        std::uint32_t handle = texture_units_[active_texture_unit_];

        auto *obj = objects_.get(handle);
        if (!obj) {
            return nullptr;
        }

        if (!obj->get() || (*obj)->object_type() != GLES_OBJECT_TEXTURE) {
            if (!obj->get()) {
                // The capacity is still enough. Someone has deleted the texture that should not be ! (yes, Pet Me by mBounce)
                LOG_WARN(HLE_DISPATCHER, "Texture name {} was previously deleted, generate a new one"
                    " (only because the slot is empty)!", handle);
                *obj = std::make_unique<gles_driver_texture>(*this);
            } else {
                return nullptr;
            }
        }

        return reinterpret_cast<gles_driver_texture*>(obj->get());
    }
    
    bool egl_context_es2::try_configure_framebuffer(drivers::graphics_driver *drv, egl_controller &controller) {
        if (framebuffer_need_reconfigure_) {
            if (!binded_framebuffer_) {
                draw_surface_->scale_and_bind(this, drv);
            } else {
                gles_framebuffer_object *fb_obj = get_binded_framebuffer_object_gles(this, controller);
                if (!fb_obj) {
                    return false;
                }

                std::uint32_t result = fb_obj->ready_for_draw(controller, drv);
                if (result != 0) {
                    controller.push_error(this, result);
                    return false;
                }
            }

            // Reapply both guest rectangles when switching between an EGL surface and an FBO.
            state_change_tracker_ |= STATE_CHANGED_VIEWPORT_RECT | STATE_CHANGED_SCISSOR_RECT;
            framebuffer_need_reconfigure_ = false;
        }

        return true;
    }

    bool egl_context_es2::prepare_for_draw(drivers::graphics_driver *driver, egl_controller &controller, kernel::process *crr_process,
        const std::int32_t first_index, const std::uint32_t vcount, const drivers::graphics_primitive_mode ) {
        if (!using_program_) {
            // What are you going to see?
            controller.push_error(this, GL_INVALID_OPERATION);
            return false;
        }

        if (!try_configure_framebuffer(driver, controller)) {
            return false;
        }

        flush_state_changes();

        if (!using_program_->prepare_for_draw()) {
            controller.push_error(this, GL_INVALID_OPERATION);
            return false;
        }

        if (!prepare_vertex_attributes(driver, crr_process, first_index, vcount)) {
            controller.push_error(this, GL_INVALID_OPERATION);
            return false;
        }

        for (std::size_t i = 0; i < texture_units_.size(); i++) {
            if (texture_units_[i] != 0) {
                auto *obj = objects_.get(texture_units_[i]);

                if (obj && obj->get()) {
                    if (obj->get()->object_type() != GLES_OBJECT_TEXTURE) {
                        // Probably this texture unit texture was deleted.
                        // Set this to 0 for future
                        texture_units_[i] = 0;
                    } else {
                        cmd_builder_.bind_texture((*obj)->handle_value(), static_cast<int>(i));
                    }
                }
            }
        }

        previous_using_program_ = using_program_;
        return true;
    }

    bool egl_context_es2::prepare_for_clear(drivers::graphics_driver *driver, egl_controller &controller) {
        if (!try_configure_framebuffer(driver, controller)) {
            return false;
        }

        return egl_context_es_shared::prepare_for_clear(driver, controller);
    }

    bool egl_context_es2::prepare_vertex_attributes(drivers::graphics_driver *drv, kernel::process *crr_process, const std::int32_t first_index, const std::int32_t vcount) {
        if (attrib_changed_ || (first_index != previous_first_index_) || (using_program_ != previous_using_program_)) {
            std::vector<drivers::input_descriptor> descs;
            std::vector<drivers::handle> vertex_buffers_alloc;

            drivers::input_descriptor desc_temp;
            drivers::data_format temp_format;

            bool attrib_not_persistent = false;

            std::vector<std::pair<std::uint32_t, std::uint32_t>> attribute_locations;
            const auto *metadata = using_program_->get_readonly_metadata();
            for (std::uint32_t index = 0; index < metadata->get_attribute_count(); index++) {
                std::string name;
                std::int32_t location, array_size;
                drivers::shader_var_type type;
                metadata->get_attribute_info(index, name, location, type, array_size);

                const std::uint32_t guest_location = using_program_->get_routed_attribute_num(location, true).value_or(location);
                const std::uint32_t columns = type == drivers::shader_var_type::mat2 ? 2
                    : type == drivers::shader_var_type::mat3 ? 3
                    : type == drivers::shader_var_type::mat4 ? 4 : 1;
                for (std::uint32_t column = 0; column < columns; column++) {
                    if (guest_location + column < GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
                        attribute_locations.emplace_back(guest_location + column, location + column);
                    }
                }
            }

            // Inactive guest attributes can alias host locations assigned to active attributes.
            for (const auto &[i, location] : attribute_locations) {
                if ((attributes_enabled_ & (1 << i)) == 0) {
                    attributes_[i].use_constant_vcomp_ = true;
                } else {
                    attributes_[i].use_constant_vcomp_ = false;
                }

                if (attributes_[i].use_constant_vcomp_ && attributes_[i].constant_vcomp_count_ == 0) {
                    //LOG_TRACE(HLE_DISPATCHER, "Attribute is disabled but does not have in-context vertex attribute value!");
                    continue;
                }

                if (attributes_[i].client_ask_instanced_ || attributes_[i].use_constant_vcomp_) {
                    desc_temp.set_per_instance(true);
                } else {
                    desc_temp.set_per_instance(false);
                }

                if (!retrieve_vertex_buffer_slot(vertex_buffers_alloc, drv, crr_process, attributes_[i], first_index, vcount, desc_temp.buffer_slot,
                    desc_temp.offset, attrib_not_persistent)) {
                    return false;
                }

                desc_temp.location = location;

                if (attributes_[i].use_constant_vcomp_) {
                    desc_temp.set_normalized(false);
                    desc_temp.stride = attributes_[i].constant_vcomp_count_ * 4;
                    desc_temp.set_format(attributes_[i].constant_vcomp_count_, drivers::data_format::sfloat);
                } else {                    
                    desc_temp.set_normalized(attributes_[i].normalized_);
                    desc_temp.stride = attributes_[i].stride_;
                            
                    gl_enum_to_drivers_data_format(attributes_[i].data_type_, temp_format);
                    desc_temp.set_format(attributes_[i].size_, temp_format);
                }

                descs.push_back(desc_temp);
            }

            if (!input_descs_) {
                input_descs_ = drivers::create_input_descriptors(drv, descs.data(), static_cast<std::uint32_t>(descs.size()));
            } else {
                cmd_builder_.update_input_descriptors(input_descs_, descs.data(), static_cast<std::uint32_t>(descs.size()));
            }

            cmd_builder_.set_vertex_buffers(vertex_buffers_alloc.data(), 0, static_cast<std::uint32_t>(vertex_buffers_alloc.size()));

            if (!attrib_not_persistent) {
                attrib_changed_ = false;
            }

            previous_first_index_ = first_index;
        }
        
        cmd_builder_.bind_input_descriptors(input_descs_);
        return true;
    }

    static std::uint32_t driver_blend_equation_to_gl_enum(const drivers::blend_equation eq) {
        switch (eq) {
        case drivers::blend_equation::sub:
            return GL_FUNC_SUBTRACT_EMU;

        case drivers::blend_equation::isub:
            return GL_FUNC_REVERSE_SUBTRACT_EMU;

        default:
            break;
        }

        return GL_FUNC_ADD_EMU;
    }

    template <typename T>
    bool get_data_impl_es2(egl_context_es2 *ctx, drivers::graphics_driver *drv, std::uint32_t pname, T *params, std::uint32_t scale_factor) {
        switch (pname) {
        case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS_EMU:
            *params = static_cast<T>(GLES2_EMU_MAX_TEXTURE_UNIT_COUNT * 2);
            break;

        case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS_EMU:
        case GL_MAX_TEXTURE_IMAGE_UNITS_EMU:
            *params = static_cast<T>(GLES2_EMU_MAX_TEXTURE_UNIT_COUNT);
            break;

        case GL_MAX_VERTEX_ATTRIBS_EMU:
            *params = static_cast<T>(GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT);
            break;

        // Every supported host GL exposes at least 1024 uniform components
        // per stage and 64 varying components to translated ES shaders.
        case GL_MAX_VERTEX_UNIFORM_VECTORS_EMU:
        case GL_MAX_FRAGMENT_UNIFORM_VECTORS_EMU:
            *params = static_cast<T>(256);
            break;

        case GL_MAX_VARYING_VECTORS_EMU:
            *params = static_cast<T>(15);
            break;

        case GL_NUM_SHADER_BINARY_FORMATS_EMU:
            *params = static_cast<T>(0);
            break;

        case GL_FRAMEBUFFER_BINDING_EMU:
            *params = static_cast<T>(ctx->binded_framebuffer_);
            break;

        case GL_STENCIL_BITS_EMU:
            *params = static_cast<T>(8);
            break;

        case GL_TEXTURE_BINDING_2D_EMU:
            *params = static_cast<T>(ctx->texture_units_[ctx->active_texture_unit_]);
            break;

        case GL_CURRENT_PROGRAM_EMU:
            *params = static_cast<T>(ctx->using_program_ ? ctx->using_program_->client_handle() : 0);
            break;

        // GLES 2.0 has separate RGB and alpha blend state (section 4.1.7).
        case GL_BLEND_SRC_RGB_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->source_blend_factor_rgb_));
            break;

        case GL_BLEND_DST_RGB_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->dest_blend_factor_rgb_));
            break;

        case GL_BLEND_SRC_ALPHA_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->source_blend_factor_a_));
            break;

        case GL_BLEND_DST_ALPHA_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->dest_blend_factor_a_));
            break;

        case GL_BLEND_EQUATION_RGB_EMU:
            *params = static_cast<T>(driver_blend_equation_to_gl_enum(ctx->blend_equation_rgb_));
            break;

        case GL_BLEND_EQUATION_ALPHA_EMU:
            *params = static_cast<T>(driver_blend_equation_to_gl_enum(ctx->blend_equation_a_));
            break;

        default:
            return false;
        }

        return true;
    }

    bool egl_context_es2::get_data(drivers::graphics_driver *drv, const std::uint32_t feature, void *data, gles_get_data_type data_type) {
        if (egl_context_es_shared::get_data(drv, feature, data, data_type)) {
            return true;
        }
        switch (data_type) {
        case GLES_GET_DATA_TYPE_BOOLEAN:
            return get_data_impl_es2<bool>(this, drv, feature, reinterpret_cast<bool*>(data), 1);

        case GLES_GET_DATA_TYPE_FIXED:
            return get_data_impl_es2<gl_fixed>(this, drv, feature, reinterpret_cast<gl_fixed*>(data), 65536);

        case GLES_GET_DATA_TYPE_FLOAT:
            return get_data_impl_es2<float>(this, drv, feature, reinterpret_cast<float*>(data), 1);

        case GLES_GET_DATA_TYPE_INTEGER:
            return get_data_impl_es2<std::uint32_t>(this, drv, feature, reinterpret_cast<std::uint32_t*>(data), 255);

        default:
            break;
        }

        return false;
    }

    void egl_context_es2::init_context_state() {
        if (using_program_ && using_program_->is_linked()) {
            cmd_builder_.use_program(using_program_->handle_value());
        }

        egl_context_es_shared::init_context_state();
    }

    BRIDGE_FUNC_LIBRARY(std::uint32_t, gl_create_shader_emu, const std::uint32_t shader_type) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return 0;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((shader_type != GL_VERTEX_SHADER_EMU) && (shader_type != GL_FRAGMENT_SHADER_EMU)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return 0;
        }

        gles_driver_object_instance empty_shader = std::make_unique<gles_shader_object>(*ctx,
            (shader_type == GL_VERTEX_SHADER_EMU) ? drivers::shader_module_type::vertex : drivers::shader_module_type::fragment);
        gles_shader_object *empty_shader_ptr = reinterpret_cast<gles_shader_object*>(empty_shader.get());

        const std::uint32_t cli_handle = static_cast<std::uint32_t>(ctx->objects_.add(empty_shader));
        empty_shader_ptr->assign_client_handle(cli_handle);

        return cli_handle;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_shader_binary_emu) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        controller.push_error(ctx, GL_INVALID_ENUM);
    }

    static gles_shader_object *get_shader_object_gles(egl_context_es2 *ctx, dispatch::egl_controller &controller, const std::uint32_t obj) {
        auto object_ptr = ctx->objects_.get(obj);
        if (!object_ptr) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return nullptr;
        }

        if (object_ptr->get()->object_type() != GLES_OBJECT_SHADER) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return nullptr;
        }

        return reinterpret_cast<gles_shader_object*>(object_ptr->get());
    }

    static constexpr std::size_t MAXIMUM_UNDELETED_SHADER_MODULE_HANDLE = 15;
    static void cleanup_pending_shader_driver_handle(egl_context_es2 *ctx, drivers::graphics_driver *driver) {
        if (ctx->compiled_shader_cleanup_.size() >= MAXIMUM_UNDELETED_SHADER_MODULE_HANDLE) {
            drivers::graphics_command_builder builder;
            while (!ctx->compiled_shader_cleanup_.empty()) {
                builder.destroy(ctx->compiled_shader_cleanup_.front());
                ctx->compiled_shader_cleanup_.pop();
            }

            drivers::command_list list = builder.retrieve_command_list();
            driver->submit_command_list(list);
        }

        return;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_delete_shader_emu, std::uint32_t shader) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        shader_obj->delete_object();
    }

    BRIDGE_FUNC_LIBRARY(void, gl_shader_source_emu, std::uint32_t shader, std::int32_t count, eka2l1::ptr<const char> *strings,
        const std::int32_t *length) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!strings) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (count <= 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        kernel_system *kern = sys->get_kernel_system();
        process_ptr crr_pr = kern->crr_process();

        std::string concentrated_source;
        std::string temp;

        for (std::int32_t i = 0; i < count; i++) {
            const char *pointer_for_string = strings[i].get(crr_pr);
            if (!length || (length[i] < 0)) {
                temp = pointer_for_string;
            } else {
                temp = std::string(pointer_for_string, pointer_for_string + length[i]);
            }

            concentrated_source += temp;
        }

        shader_obj->set_source(concentrated_source);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_shader_iv_emu, std::uint32_t shader, std::uint32_t pname, std::int32_t *params) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        if (!params) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        switch (pname) {
        case GL_SHADER_SOURCE_LENGTH_EMU: {
            *params = static_cast<std::int32_t>(shader_obj->get_source_length());
            break;

        case GL_SHADER_TYPE_EMU:
            *params = (shader_obj->get_shader_module_type() == drivers::shader_module_type::vertex) ? GL_VERTEX_SHADER_EMU
                : GL_FRAGMENT_SHADER_EMU;

            break;

        case GL_DELETE_STATUS_EMU:
            *params = static_cast<std::int32_t>(shader_obj->is_delete_pending());
            break;

        case GL_COMPILE_STATUS_EMU:
            *params = static_cast<std::int32_t>(shader_obj->is_last_compile_ok());
            break;

        case GL_INFO_LOG_LENGTH_EMU:
            *params = static_cast<std::int32_t>(shader_obj->get_compile_info_length());
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            break;
        }
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_compile_shader_emu, std::uint32_t shader) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();

        cleanup_pending_shader_driver_handle(ctx, drv);
        shader_obj->compile(drv);
    }

    BRIDGE_FUNC_LIBRARY(bool, gl_is_shader_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        gles_driver_object_instance *obj = ctx->objects_.get(name);
        return obj && ((*obj)->object_type() == GLES_OBJECT_SHADER);
    }
    
    BRIDGE_FUNC_LIBRARY(bool, gl_is_program_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        gles_driver_object_instance *obj = ctx->objects_.get(name);
        return obj && ((*obj)->object_type() == GLES_OBJECT_PROGRAM);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_release_shader_compiler_emu) {
        // Intentionally empty
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_shader_source_emu, std::uint32_t shader, std::int32_t buf_size, std::int32_t *actual_length, char *source) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        if (!source) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::int32_t length_to_copy = common::min<std::int32_t>(buf_size, static_cast<std::int32_t>(shader_obj->get_source_length()));
        const std::string &source_std = shader_obj->get_source();

        std::memcpy(source, source_std.data(), length_to_copy);
        if (actual_length) {
            *actual_length = length_to_copy;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_shader_info_log_emu, std::uint32_t shader, std::int32_t max_length, std::int32_t *actual_length, char *info_log) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_shader_object *shader_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_obj) {
            return;
        }

        if (!info_log) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::int32_t length_to_copy = common::min<std::int32_t>(max_length, static_cast<std::int32_t>(shader_obj->get_compile_info_length()));
        const std::string &info_std = shader_obj->get_compile_info();

        std::memcpy(info_log, info_std.data(), length_to_copy);
        if (actual_length) {
            *actual_length = length_to_copy;
        }
    }

    BRIDGE_FUNC_LIBRARY(std::uint32_t, gl_create_program_emu) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return 0;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_driver_object_instance empty_program = std::make_unique<gles_program_object>(*ctx);
        gles_program_object *empty_program_ptr = reinterpret_cast<gles_program_object*>(empty_program.get());

        const std::uint32_t cli_handle = static_cast<std::uint32_t>(ctx->objects_.add(empty_program));
        empty_program_ptr->assign_client_handle(cli_handle);

        return cli_handle;
    }
    
    static gles_program_object *get_program_object_gles(egl_context_es2 *ctx, dispatch::egl_controller &controller, const std::uint32_t obj) {
        auto object_ptr = ctx->objects_.get(obj);
        if (!object_ptr) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return nullptr;
        }

        if (object_ptr->get()->object_type() != GLES_OBJECT_PROGRAM) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return nullptr;
        }

        return reinterpret_cast<gles_program_object*>(object_ptr->get());
    }

    static constexpr std::size_t MAXIMUM_UNDELETED_PROGRAM_HANDLE = 10;
    static void cleanup_linked_program_driver_handle(egl_context_es2 *ctx, drivers::graphics_driver *driver) {
        if (ctx->linked_program_cleanup_.size() >= MAXIMUM_UNDELETED_SHADER_MODULE_HANDLE) {
            drivers::graphics_command_builder builder;
            while (!ctx->linked_program_cleanup_.empty()) {
                builder.destroy(ctx->linked_program_cleanup_.front());
                ctx->linked_program_cleanup_.pop();
            }

            drivers::command_list list = builder.retrieve_command_list();
            driver->submit_command_list(list);
        }

        return;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_attach_shader_emu, std::uint32_t program, std::uint32_t shader) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        gles_shader_object *shader_to_attach_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_to_attach_obj) {
            return;
        }

        if (!program_obj->attach(shader_to_attach_obj)) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_detach_shader_emu, std::uint32_t program, std::uint32_t shader) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        gles_shader_object *shader_to_detach_obj = get_shader_object_gles(ctx, controller, shader);
        if (!shader_to_detach_obj) {
            return;
        }

        if (!program_obj->detach(shader_to_detach_obj)) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_link_program_emu, std::uint32_t program) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();
        cleanup_linked_program_driver_handle(ctx, drv);
        program_obj->link(drv);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_validate_program_emu, std::uint32_t program) {
        // Left empty
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_program_iv_emu, std::uint32_t program, std::uint32_t pname, std::int32_t *params) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        switch (pname) {
        case GL_VALIDATE_STATUS_EMU:
            *params = 1;
            break;

        case GL_LINK_STATUS_EMU:
            *params = static_cast<std::int32_t>(program_obj->is_linked());
            break;

        case GL_DELETE_STATUS_EMU:
            *params = static_cast<std::int32_t>(program_obj->is_delete_pending());
            break;

        case GL_INFO_LOG_LENGTH_EMU:
            *params = program_obj->get_link_log_length();
            break;

        case GL_ATTACHED_SHADERS_EMU:
            *params = program_obj->attached_shaders_count();
            break;

        case GL_ACTIVE_UNIFORMS_EMU:
            *params = program_obj->active_uniforms_count();
            break;

        case GL_ACTIVE_ATTRIBUTES_EMU:
            *params = program_obj->active_attributes_count();
            break;
            
        case GL_ACTIVE_UNIFORM_MAX_LENGTH_EMU:
            *params = program_obj->active_uniform_max_name_length();
            break;

        case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH_EMU:
            *params = program_obj->active_attribute_max_name_length();
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            break;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_program_info_log_emu, std::uint32_t program, std::int32_t max_length, std::int32_t *actual_length, char *info_log) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        auto object_ptr = ctx->objects_.get(program);
        if (!object_ptr) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (object_ptr->get()->object_type() == GLES_OBJECT_SHADER) {
            gl_get_shader_info_log_emu(sys, program, max_length, actual_length, info_log);
            return;
        } else if (object_ptr->get()->object_type() != GLES_OBJECT_PROGRAM) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        gles_program_object *program_obj = reinterpret_cast<gles_program_object*>(object_ptr->get());

        if (!info_log) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::int32_t length_to_copy = common::min<std::int32_t>(max_length, static_cast<std::int32_t>(program_obj->get_link_log_length()));
        const std::string &info_std = program_obj->get_link_log();

        std::memcpy(info_log, info_std.data(), length_to_copy);
        if (actual_length) {
            *actual_length = length_to_copy;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_gen_renderbuffers_emu, std::int32_t count, std::uint32_t *rbs) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
    
        if (count < 0 || !rbs) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (count == 0) {
            return;
        }

        gles_driver_object_instance stub_obj;

        for (std::int32_t i = 0; i < count; i++) {
            stub_obj = std::make_unique<gles_renderbuffer_object>(*ctx);
            rbs[i] = static_cast<std::uint32_t>(ctx->objects_.add(stub_obj));
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_bind_renderbuffer_emu, std::uint32_t target, std::uint32_t rb) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (target != GL_RENDERBUFFER_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->binded_renderbuffer_ = rb;
    }
    
    BRIDGE_FUNC_LIBRARY(bool, gl_is_renderbuffer_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        gles_driver_object_instance *obj = ctx->objects_.get(name);
        return obj && ((*obj)->object_type() == GLES_OBJECT_RENDERBUFFER);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_renderbuffer_storage_emu, std::uint32_t target, std::uint32_t internal_format, std::int32_t width, std::int32_t height) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (target != GL_RENDERBUFFER_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
        
        gles_driver_object_instance *obj = ctx->objects_.get(ctx->binded_renderbuffer_);
        if (!obj || ((*obj)->object_type() != GLES_OBJECT_RENDERBUFFER)) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        // Symbian's reference GLES2 passes the unsized format to the host; 16-bit is the closest we support.
        if (internal_format == GL_DEPTH_COMPONENT_EMU) {
            internal_format = GL_DEPTH_COMPONENT16_EMU;
        }

        gles_renderbuffer_object *rb_obj = reinterpret_cast<gles_renderbuffer_object*>(obj->get());
        const std::uint32_t err = rb_obj->make_storage(sys->get_graphics_driver(), eka2l1::vec2(width, height), internal_format);

        if (err != 0) {
            controller.push_error(ctx, err);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_gen_framebuffers_emu, std::int32_t count, std::uint32_t *names) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
    
        if (count < 0 || !names) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (count == 0) {
            return;
        }

        gles_driver_object_instance stub_obj;

        for (std::int32_t i = 0; i < count; i++) {
            stub_obj = std::make_unique<gles_framebuffer_object>(*ctx);
            names[i] = static_cast<std::uint32_t>(ctx->objects_.add(stub_obj));
        }
    }

    BRIDGE_FUNC_LIBRARY(bool, gl_is_framebuffer_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        gles_driver_object_instance *obj = ctx->objects_.get(name);
        return obj && ((*obj)->object_type() == GLES_OBJECT_FRAMEBUFFER);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_bind_framebuffer_emu, std::uint32_t target, std::uint32_t fb) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (target != GL_FRAMEBUFFER_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (ctx->binded_framebuffer_ != fb) {
            ctx->binded_framebuffer_ = fb;
            ctx->framebuffer_need_reconfigure_ = true;
        }
    }

    static void submit_framebuffer_attachment_gles(system *sys, std::uint32_t target, std::uint32_t attachment_type,
        std::uint32_t attachment_target, std::uint32_t attachment, std::uint32_t target_attachment_target) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_framebuffer_object *fb_obj = get_binded_framebuffer_object_gles(ctx, controller);
        if (!fb_obj) {
            return;
        }

        int face_index = 0;

        if (target_attachment_target == GL_TEXTURE_2D_EMU) {
            if ((attachment_target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU) && (attachment_target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_EMU)) {
                face_index = static_cast<int>(attachment_target - GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU);
            } else if (attachment_target != GL_TEXTURE_2D_EMU) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }
        } else if (attachment_target != target_attachment_target) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        // Name 0 detaches whatever is attached at that point.
        gles_driver_object *attach_obj = nullptr;
        if (attachment != 0) {
            gles_driver_object_instance *obj = ctx->objects_.get(attachment);
            if (!obj) {
                controller.push_error(ctx, GL_INVALID_OPERATION);
                return;
            }

            attach_obj = obj->get();
        }

        std::uint32_t result = fb_obj->set_attachment(attach_obj, attachment_type, face_index);
        if (result != 0) {
            controller.push_error(ctx, result);
            return;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_framebuffer_texture2d_emu, std::uint32_t target, std::uint32_t attachment_type,
        std::uint32_t attachment_target, std::uint32_t attachment) {
        submit_framebuffer_attachment_gles(sys, target, attachment_type, attachment_target, attachment, GL_TEXTURE_2D_EMU);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_framebuffer_renderbuffer_emu, std::uint32_t target, std::uint32_t attachment_type,
        std::uint32_t attachment_target, std::uint32_t attachment) {
        submit_framebuffer_attachment_gles(sys, target, attachment_type, attachment_target, attachment, GL_RENDERBUFFER_EMU);
    }
    
    BRIDGE_FUNC_LIBRARY(std::uint32_t, gl_check_framebuffer_status_emu, std::uint32_t target) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return GL_INVALID_OPERATION;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (target != GL_FRAMEBUFFER_EMU) {
            return GL_INVALID_ENUM;
        }

        if (ctx->binded_framebuffer_ == 0) {
            return GL_FRAMEBUFFER_COMPLETE_EMU;
        }

        gles_framebuffer_object *current_binded = get_binded_framebuffer_object_gles(ctx, controller);
        if (!current_binded) {
            return GL_INVALID_OPERATION;
        }

        return current_binded->completed();
    }

    BRIDGE_FUNC_LIBRARY(void, gl_delete_framebuffers_emu, std::int32_t count, std::uint32_t *names) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        delete_gles_objects_generic(sys, GLES_OBJECT_FRAMEBUFFER, count, names);

        if (count <= 0) {
            return;
        }

        for (std::int32_t i = 0; i < count; i++) {
            if (names[i] == ctx->binded_framebuffer_) {
                ctx->binded_framebuffer_ = 0;
                ctx->framebuffer_need_reconfigure_ = true;
            }
        }
    }

    static std::uint32_t driver_shader_var_type_to_gles_enum(const drivers::shader_var_type var_type) {
        switch (var_type) {
        case drivers::shader_var_type::real:
            return GL_FLOAT_EMU;

        case drivers::shader_var_type::boolean:
            return GL_BOOL_EMU;

        case drivers::shader_var_type::integer:
            return GL_INT_EMU;
        
        case drivers::shader_var_type::bvec2:
            return GL_BOOL_VEC2_EMU;

        case drivers::shader_var_type::bvec3:
            return GL_BOOL_VEC3_EMU;

        case drivers::shader_var_type::bvec4:
            return GL_BOOL_VEC4_EMU;

        case drivers::shader_var_type::ivec2:
            return GL_INT_VEC2_EMU;

        case drivers::shader_var_type::ivec3:
            return GL_INT_VEC3_EMU;

        case drivers::shader_var_type::vec2:
            return GL_FLOAT_VEC2_EMU;

        case drivers::shader_var_type::vec3:
            return GL_FLOAT_VEC3_EMU;

        case drivers::shader_var_type::vec4:
            return GL_FLOAT_VEC4_EMU;

        case drivers::shader_var_type::mat2:
            return GL_FLOAT_MAT2_EMU;

        case drivers::shader_var_type::mat3:
            return GL_FLOAT_MAT3_EMU;

        case drivers::shader_var_type::mat4:
            return GL_FLOAT_MAT4_EMU;

        case drivers::shader_var_type::sampler2d:
            return GL_SAMPLER_2D_EMU;

        case drivers::shader_var_type::sampler_cube:
            return GL_SAMPLER_CUBE_EMU;

        default:
            break;
        }

        return GL_INT_EMU;
    }

    static void get_active_thing_info_gles(system *sys, const bool is_uniform, std::uint32_t program, std::uint32_t index, std::int32_t buf_size,
        std::int32_t *buf_written, std::int32_t *arr_len, std::uint32_t *var_type, char *name_buf) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (buf_size < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        gles_program_object *obj = get_program_object_gles(ctx, controller, program);
        if (!obj) {
            return;
        }

        const drivers::shader_program_metadata *metadata = obj->get_readonly_metadata();
        if (!metadata) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::string name;
        drivers::shader_var_type driver_var_type;

        std::int32_t binding_temp = 0;
        std::int32_t arr_size_driver = 0;

        if (is_uniform) {
            if (!metadata->get_uniform_info(static_cast<int>(index), name, binding_temp, driver_var_type, arr_size_driver)) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
        } else {
            if (!metadata->get_attribute_info(static_cast<int>(index), name, binding_temp, driver_var_type, arr_size_driver)) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
        }

        if (var_type) {
            *var_type = driver_shader_var_type_to_gles_enum(driver_var_type);
        }

        if (arr_len) {
            *arr_len = arr_size_driver;
        }

        if ((buf_size > 0) && name_buf) {
            std::int32_t size_to_copy = common::min<std::int32_t>(buf_size, static_cast<std::int32_t>(name.length()));
            std::memcpy(name_buf, name.data(), size_to_copy);
            name_buf[size_to_copy] = '\0';

            if (buf_written) {
                *buf_written = size_to_copy;
            }
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_active_uniform_emu, std::uint32_t program, std::uint32_t index, std::int32_t buf_size, std::int32_t *buf_written, 
        std::int32_t *arr_len, std::uint32_t *var_type, char *name_buf) {
        get_active_thing_info_gles(sys, true, program, index, buf_size, buf_written, arr_len, var_type, name_buf);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_active_attrib_emu, std::uint32_t program, std::uint32_t index, std::int32_t buf_size, std::int32_t *buf_written,
        std::int32_t *arr_len, std::uint32_t *var_type, char *name_buf) {
        get_active_thing_info_gles(sys, false, program, index, buf_size, buf_written, arr_len, var_type, name_buf);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_attached_shaders_emu, std::uint32_t program, std::int32_t max_buffer_count, std::int32_t *max_buffer_written,
        std::uint32_t *shaders) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((max_buffer_count < 0) || !shaders) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (max_buffer_count == 0) {
            if (max_buffer_written) {
                *max_buffer_written = 0;
            }

            return;
        }

        gles_program_object *obj = get_program_object_gles(ctx, controller, program);
        if (!obj) {
            return;
        }

        std::int32_t current_index = 0;
        if (obj->vertex_shader_handle() != 0) {
            shaders[current_index++] = obj->client_handle();
        }

        if (current_index < max_buffer_count) {
            if (obj->fragment_shader_handle() != 0) {
                shaders[current_index++] = obj->client_handle();
            }
        }

        if (max_buffer_written) {
            *max_buffer_written = current_index;
        }
    }

    static std::int32_t get_variable_location_gles2(system *sys, std::uint32_t program, const char *name, const bool is_uniform) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return -1;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!name) {
            return -1;
        }

        gles_program_object *obj = get_program_object_gles(ctx, controller, program);
        if (!obj) {
            return -1;
        }

        if (!obj->is_linked()) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return -1;
        }

        if (is_uniform) {
            return obj->get_readonly_metadata()->get_uniform_binding(name);
        } else {
            std::int32_t res = obj->get_readonly_metadata()->get_attribute_binding(name);
            if (res < 0) {
                return res;
            }

            std::optional<std::int32_t> res_op = obj->get_routed_attribute_num(res, true);
            if (res_op.has_value()) {
                return res_op.value();
            }

            return res;
        }
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, gl_get_uniform_location_emu, std::uint32_t program, const char *name) {
        return get_variable_location_gles2(sys, program, name, true);
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, gl_get_attrib_location_emu, std::uint32_t program, const char *name) {
        return get_variable_location_gles2(sys, program, name, false);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_use_program_emu, std::uint32_t program) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (program == 0) {
            ctx->using_program_ = nullptr;
        } else {
            gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

            if (!program_obj) {
                return;
            }

            ctx->using_program_ = program_obj;
        }
    }

    static void set_uniform_value_gles2(system *sys, int binding, void *data, std::int32_t total_size,
        std::int32_t count, drivers::shader_var_type var_type, std::uint32_t extra_flags) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!ctx->using_program_) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        // Spec: data for location -1 is silently ignored.
        if (binding == -1) {
            return;
        }

        std::uint32_t res = ctx->using_program_->set_uniform_data(binding, reinterpret_cast<const std::uint8_t*>(data), total_size,
            count, var_type, extra_flags);

        if (res != GL_NO_ERROR) {
            controller.push_error(ctx, res);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_1f_emu, int location, float v0) {
        set_uniform_value_gles2(sys, location, &v0, 4, 1, drivers::shader_var_type::real, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_2f_emu, int location, float v0, float v1) {
        float collection[2] = { v0, v1 };
        set_uniform_value_gles2(sys, location, collection, 8, 1, drivers::shader_var_type::vec2, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_3f_emu, int location, float v0, float v1, float v2) {
        float collection[3] = { v0, v1, v2 };
        set_uniform_value_gles2(sys, location, collection, 12, 1, drivers::shader_var_type::vec3, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_4f_emu, int location, float v0, float v1, float v2, float v3) {
        float collection[4] = { v0, v1, v2, v3 };
        set_uniform_value_gles2(sys, location, collection, 16, 1, drivers::shader_var_type::vec4, 0);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_uniform_1fv_emu, int location, std::int32_t count, float *value) {
        set_uniform_value_gles2(sys, location, value, 4 * count, count, drivers::shader_var_type::real, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_2fv_emu, int location, std::int32_t count, float *value) {
        set_uniform_value_gles2(sys, location, value, 8 * count, count, drivers::shader_var_type::vec2, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_3fv_emu, int location, std::int32_t count, float *value) {
        set_uniform_value_gles2(sys, location, value, 12 * count, count, drivers::shader_var_type::vec3, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_4fv_emu, int location, std::int32_t count, float *value) {
        set_uniform_value_gles2(sys, location, value, 16 * count, count, drivers::shader_var_type::vec4, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_1i_emu, int location, std::int32_t i0) {
        set_uniform_value_gles2(sys, location, &i0, 4, 1, drivers::shader_var_type::integer, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_2i_emu, int location, std::int32_t i0, std::int32_t i1) {
        std::int32_t collection[2] = { i0, i1 };
        set_uniform_value_gles2(sys, location, collection, 8, 1, drivers::shader_var_type::ivec2, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_3i_emu, int location, std::int32_t i0, std::int32_t i1, std::int32_t i2) {
        std::int32_t collection[3] = { i0, i1, i2 };
        set_uniform_value_gles2(sys, location, collection, 12, 1, drivers::shader_var_type::ivec3, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_4i_emu, int location, std::int32_t i0, std::int32_t i1, std::int32_t i2, std::int32_t i3) {
        std::int32_t collection[4] = { i0, i1, i2, i3 };
        set_uniform_value_gles2(sys, location, collection, 16, 1, drivers::shader_var_type::ivec4, 0);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_uniform_1iv_emu, int location, std::int32_t count, std::int32_t *value) {
        set_uniform_value_gles2(sys, location, value, 4 * count, count, drivers::shader_var_type::integer, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_2iv_emu, int location, std::int32_t count, std::int32_t *value) {
        set_uniform_value_gles2(sys, location, value, 8 * count, count, drivers::shader_var_type::ivec2, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_3iv_emu, int location, std::int32_t count, std::int32_t *value) {
        set_uniform_value_gles2(sys, location, value, 12 * count, count, drivers::shader_var_type::ivec3, 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_4iv_emu, int location, std::int32_t count, std::int32_t *value) {
        set_uniform_value_gles2(sys, location, value, 16 * count, count, drivers::shader_var_type::ivec4, 0);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_uniform_matrix_2fv_emu, int location, std::int32_t count, bool transpose, float *value) {
        set_uniform_value_gles2(sys, location, value, 16 * count, count, drivers::shader_var_type::mat2, transpose ? gles_uniform_variable_data_info::EXTRA_FLAG_MATRIX_NEED_TRANSPOSE : 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_matrix_3fv_emu, int location, std::int32_t count, bool transpose, float *value) {
        set_uniform_value_gles2(sys, location, value, 36 * count, count, drivers::shader_var_type::mat3, transpose ? gles_uniform_variable_data_info::EXTRA_FLAG_MATRIX_NEED_TRANSPOSE : 0);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_uniform_matrix_4fv_emu, int location, std::int32_t count, bool transpose, float *value) {
        set_uniform_value_gles2(sys, location, value, 64 * count, count, drivers::shader_var_type::mat4, transpose ? gles_uniform_variable_data_info::EXTRA_FLAG_MATRIX_NEED_TRANSPOSE : 0);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_enable_vertex_attrib_array_emu, int index) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if ((index < 0) || (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT)) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if ((ctx->attributes_enabled_ & (1 << index)) == 0) {
            ctx->attributes_enabled_ |= (1 << index);
            ctx->attrib_changed_ = true;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_disable_vertex_attrib_array_emu, int index) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if ((index < 0) || (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT)) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (ctx->attributes_enabled_ & (1 << index)) {
            ctx->attributes_enabled_ &= ~(1 << index);
            ctx->attrib_changed_ = true;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_1f_emu, std::uint32_t index, float v0) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->attributes_[index].constant_data_[0] = v0;
        ctx->attributes_[index].constant_vcomp_count_ = 1;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_2f_emu, std::uint32_t index, float v0, float v1) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->attributes_[index].constant_data_[0] = v0;
        ctx->attributes_[index].constant_data_[1] = v1;
        ctx->attributes_[index].constant_vcomp_count_ = 2;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_3f_emu, std::uint32_t index, float v0, float v1, float v2) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->attributes_[index].constant_data_[0] = v0;
        ctx->attributes_[index].constant_data_[1] = v1;
        ctx->attributes_[index].constant_data_[2] = v2;
        ctx->attributes_[index].constant_vcomp_count_ = 3;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_4f_emu, std::uint32_t index, float v0, float v1, float v2, float v3) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->attributes_[index].constant_data_[0] = v0;
        ctx->attributes_[index].constant_data_[1] = v1;
        ctx->attributes_[index].constant_data_[2] = v2;
        ctx->attributes_[index].constant_data_[3] = v3;
        ctx->attributes_[index].constant_vcomp_count_ = 4;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_1fv_emu, std::uint32_t index, float *v) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if ((index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) || !v) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->attributes_[index].constant_data_[0] = *v;
        ctx->attributes_[index].constant_vcomp_count_ = 1;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_2fv_emu, std::uint32_t index, float *v) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if ((index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) || !v) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::memcpy(ctx->attributes_[index].constant_data_, v, 8);
        ctx->attributes_[index].constant_vcomp_count_ = 2;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_3fv_emu, std::uint32_t index, float *v) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        if ((index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) || !v) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::memcpy(ctx->attributes_[index].constant_data_, v, 12);
        ctx->attributes_[index].constant_vcomp_count_ = 3;
        ctx->attrib_changed_ = true;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_4fv_emu, std::uint32_t index, float *v) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) || !v) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::memcpy(ctx->attributes_[index].constant_data_, v, 16);
        ctx->attributes_[index].constant_vcomp_count_ = 4;
        ctx->attrib_changed_ = true;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_vertex_attrib_pointer_emu, std::uint32_t index, std::int32_t size, std::uint32_t type, bool normalized,
        std::int32_t stride, address offset) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (!assign_vertex_attrib_gles(ctx->attributes_[index], size, type, stride, offset, ctx->binded_array_buffer_handle_)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->attributes_[index].normalized_ = normalized;
        ctx->attrib_changed_ = true;
    }

    template <typename T>
    static void get_vertex_attrib_gles2(system *sys, std::uint32_t index, std::uint32_t pname, T *params) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (!params) {
            return;
        }

        const gles2_vertex_attrib &attrib = ctx->attributes_[index];

        switch (pname) {
        case GL_VERTEX_ATTRIB_ARRAY_ENABLED_EMU:
            *params = static_cast<T>((ctx->attributes_enabled_ & (1 << index)) ? 1 : 0);
            break;

        case GL_VERTEX_ATTRIB_ARRAY_SIZE_EMU:
            *params = static_cast<T>(attrib.size_);
            break;

        case GL_VERTEX_ATTRIB_ARRAY_STRIDE_EMU:
            *params = static_cast<T>(attrib.stride_);
            break;

        case GL_VERTEX_ATTRIB_ARRAY_TYPE_EMU:
            *params = static_cast<T>(attrib.data_type_);
            break;

        case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED_EMU:
            *params = static_cast<T>(attrib.normalized_ ? 1 : 0);
            break;

        case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING_EMU:
            *params = static_cast<T>(attrib.buffer_obj_);
            break;

        case GL_CURRENT_VERTEX_ATTRIB_EMU:
            // glVertexAttrib{1,2,3}f fill the missing components with 0, 0 and 1,
            // and the initial value is (0, 0, 0, 1).
            for (std::uint32_t i = 0; i < 4; i++) {
                const float value = (i < attrib.constant_vcomp_count_) ? attrib.constant_data_[i] : ((i == 3) ? 1.0f : 0.0f);
                if constexpr (std::is_floating_point_v<T>) {
                    params[i] = value;
                } else {
                    params[i] = static_cast<T>(std::lround(value));
                }
            }
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            break;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_vertex_attrib_iv_emu, std::uint32_t index, std::uint32_t pname, std::int32_t *params) {
        get_vertex_attrib_gles2(sys, index, pname, params);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_vertex_attrib_fv_emu, std::uint32_t index, std::uint32_t pname, float *params) {
        get_vertex_attrib_gles2(sys, index, pname, params);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_vertex_attrib_pointerv_emu, std::uint32_t index, std::uint32_t pname, std::uint32_t *pointer) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (pname != GL_VERTEX_ATTRIB_ARRAY_POINTER_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        // The guest pointer or buffer offset, as given to glVertexAttribPointer.
        if (pointer) {
            *pointer = ctx->attributes_[index].offset_;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_bind_attrib_location_emu, std::uint32_t program, std::uint32_t index, const char *name) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        if ((index >= GLES2_EMU_MAX_VERTEX_ATTRIBS_COUNT) || !name) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        program_obj->bind_attribute_to_index(name, index);
    }
    
    void gles_framebuffer_object::repack_rows(const std::uint8_t *source, std::uint8_t *dest, const eka2l1::vec2 &size,
        std::uint32_t bytes_per_pixel, std::uint32_t pack_alignment) {
        const std::size_t row_size = static_cast<std::size_t>(size.x) * bytes_per_pixel;
        const std::size_t source_stride = common::align(row_size, std::size_t(4));
        const std::size_t dest_stride = common::align(row_size, std::size_t(pack_alignment));
        for (int y = 0; y < size.y; ++y) {
            std::memcpy(dest + y * dest_stride, source + y * source_stride, row_size);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_read_pixels_emu, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height, std::uint32_t format,
        std::uint32_t type, void *data_ptr) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_framebuffer_object *fb_obj = get_binded_framebuffer_object_gles(ctx, controller);

        if (width < 0 || height < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }
        if (!width || !height || !data_ptr) {
            return;
        }

        // Framebuffer handle on driver side still 0 = not drawn anything yet. Don't waste time
        // Maybe we should still read though. No one knows
        if ((!fb_obj && (ctx->binded_framebuffer_ != 0)) || (fb_obj && !fb_obj->handle_value())) {
            return;
        }

        if (fb_obj) {
            std::uint32_t compatible_to_read = fb_obj->format_compatible_for_read(format, type);
            if (compatible_to_read != 0) {
                controller.push_error(ctx, compatible_to_read);
                return;
            }
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();
        drivers::texture_format format_for_read;
        drivers::texture_data_type data_type_for_read;

        if (!gl_enum_to_driver_texture_format_storage_fb(format, format_for_read)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        switch (type) {
        case GL_UNSIGNED_BYTE_EMU:
            data_type_for_read = drivers::texture_data_type::ubyte;
            break;

        case GL_UNSIGNED_SHORT_4_4_4_4_EMU:
            data_type_for_read = drivers::texture_data_type::ushort_4_4_4_4;
            break;

        case GL_UNSIGNED_SHORT_5_6_5_EMU:
            data_type_for_read = drivers::texture_data_type::ushort_5_6_5;
            break;

        case GL_UNSIGNED_SHORT_5_5_5_1_EMU:
            data_type_for_read = drivers::texture_data_type::ushort_5_5_5_1;
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (!fb_obj && ((format_for_read != drivers::texture_format::rgba) || (data_type_for_read != drivers::texture_data_type::ubyte))) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        // Flush all pending operations
        ctx->flush_to_driver(controller, drv, false);

        if (!fb_obj) {
            if (!drivers::read_bitmap(drv, ctx->read_surface_->handle_, eka2l1::point(x, y), eka2l1::vec2(width, height),
                32, reinterpret_cast<std::uint8_t*>(data_ptr))) {
                controller.push_error(ctx, GL_INVALID_OPERATION);
                return;
            }
        } else {
            const eka2l1::vec2 size(width, height);
            if (ctx->pack_alignment_ == 4) {
                drivers::read_framebuffer(drv, fb_obj->handle_value(), eka2l1::vec2(x, y), size,
                    format_for_read, data_type_for_read, data_ptr);
                return;
            }

            const std::uint32_t bytes = (type != GL_UNSIGNED_BYTE_EMU) ? 2 : ((format == GL_RGBA_EMU) ? 4 : 3);
            const std::size_t stride = common::align(static_cast<std::size_t>(width) * bytes, std::size_t(4));
            std::unique_ptr<std::uint8_t[]> buffer(new (std::nothrow) std::uint8_t[stride * height]);
            if (!buffer) {
                controller.push_error(ctx, GL_OUT_OF_MEMORY);
                return;
            }
            drivers::read_framebuffer(drv, fb_obj->handle_value(), eka2l1::vec2(x, y), size,
                format_for_read, data_type_for_read, buffer.get());
            gles_framebuffer_object::repack_rows(buffer.get(), static_cast<std::uint8_t *>(data_ptr), size,
                bytes, ctx->pack_alignment_);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_delete_renderbuffers_emu, std::int32_t n, std::uint32_t *rbs) {
        delete_gles_objects_generic(sys, GLES_OBJECT_RENDERBUFFER, n, rbs);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_delete_program_emu, std::uint32_t program) {
        egl_context_es2 *ctx = get_es2_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_program_object *program_obj = get_program_object_gles(ctx, controller, program);

        if (!program_obj) {
            return;
        }

        program_obj->delete_object();
    }
}