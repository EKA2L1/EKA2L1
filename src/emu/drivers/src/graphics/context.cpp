/*
 * Copyright (c) 2021 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project.
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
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

#include <drivers/graphics/context.h>
#include <common/platform.h>

#if defined(__vita__)
#include <vitaGL.h>
#endif

#if EKA2L1_PLATFORM(WIN32)
#include "backend/context_wgl.h"
#elif EKA2L1_PLATFORM(IOS)
#include "backend/context_eagl.h"
#elif EKA2L1_PLATFORM(MACOS)
#include "backend/context_agl.h"
#elif EKA2L1_PLATFORM(ANDROID)
#include "backend/context_egl_android.h"
#elif EKA2L1_PLATFORM(UNIX)
#include "backend/context_wayland.h"
#include "backend/context_glx.h"
#endif

namespace eka2l1::drivers::graphics {

#if defined(__vita__)
    class gl_context_vita final : public gl_context {
    public:
        gl_context_vita() {
            m_opengl_mode = mode::opengl_es;
            m_backbuffer_width = 960;
            m_backbuffer_height = 544;

            vglSetCircularPoolSize(8 * 1024 * 1024);

            vglInitWithCustomSizes(
                8 * 1024 * 1024,
                960,
                544,
                8 * 1024 * 1024,
                32 * 1024 * 1024,
                16 * 1024 * 1024,
                0,
                SCE_GXM_MULTISAMPLE_NONE
            );
            vglApplyProfile(VGL_PROFILE_COMPAT);
        }

        bool make_current() override {
            return true;
        }

        bool clear_current() override {
            return true;
        }

        void swap_buffers() override {
            vglSwapBuffers(GL_FALSE);
        }

        void update(std::uint32_t width,
                    std::uint32_t height) override {
            m_backbuffer_width = 960;
            m_backbuffer_height = 544;
        }

        void set_swap_interval(std::int32_t interval) override {
            (void)interval;
        }

        bool is_headless() const override {
            return false;
        }

        std::unique_ptr<gl_context>
        create_shared_context() override {
            return nullptr;
        }
    };
#endif

    const std::array<std::pair<int, int>, 11> gl_context::s_desktop_opengl_versions = {
        {{4, 6}, {4, 5}, {4, 4}, {4, 3}, {4, 2}, {4, 1}, {4, 0}, {3, 3}, {3, 2}, {3, 1}, {3, 0} }};

    std::unique_ptr<gl_context> make_gl_context(const drivers::window_system_info &system_info, const bool stereo, const bool core) {
#if defined(__vita__)
        return std::make_unique<gl_context_vita>();
#elif EKA2L1_PLATFORM(WIN32)
        return std::make_unique<gl_context_wgl>(system_info, stereo, core);
#elif EKA2L1_PLATFORM(IOS)
        return std::make_unique<gl_context_eagl>(system_info, stereo, core);
#elif EKA2L1_PLATFORM(MACOS)
        return std::make_unique<gl_context_agl>(system_info, stereo, core);
#elif EKA2L1_PLATFORM(ANDROID)
        return std::make_unique<gl_context_egl_android>(system_info, stereo, core);
#elif EKA2L1_PLATFORM(UNIX)
        if (system_info.type == window_system_type::wayland) {
            return std::make_unique<gl_context_egl_wayland>(system_info, stereo, core);
        } else {
            return std::make_unique<gl_context_glx>(system_info, stereo, core);
        }
#else
        return nullptr;
#endif
    }
}
