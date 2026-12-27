/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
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

#include <drivers/graphics/backend/ogl/common_ogl.h>
#include <drivers/graphics/backend/ogl/texture_ogl.h>
#include <drivers/graphics/backend/ogl/graphics_ogl.h>

#include <common/platform.h>
#if EKA2L1_PLATFORM(IOS)
#include <drivers/graphics/backend/ogl/ios_gl_loader.h>
#else
#include <glad/glad.h>
#endif

#include <common/algorithm.h>
#include <common/bytes.h>
#include <common/log.h>
#include <drivers/graphics/texture_upload.h>
#include <cassert>
#include <limits>

void decompressBlockETC2(unsigned int block_part1, unsigned int block_part2, std::uint8_t *img, int width, int height, int startx, int starty);
uint32_t PVRTDecompressPVRTC(const void *compressedData, uint32_t do2bitMode, uint32_t xDim, uint32_t yDim, uint32_t doPvrtType, uint8_t *outResultImage);

namespace eka2l1::drivers {
    static GLint to_gl_tex_dim(const int dim) {
        switch (dim) {
        case 1:
            return GL_TEXTURE_1D;

        case 2:
            return GL_TEXTURE_2D;

        case 3:
            return GL_TEXTURE_3D;

        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
            return GL_TEXTURE_CUBE_MAP;

        default:
            break;
        }

        return 0;
    }

    static void decode_rgb_etc2_texture(std::vector<std::uint8_t> &dest, const std::uint8_t *source, const std::int32_t width, const std::int32_t height) {
        dest.resize(3 * width * height);

        std::uint32_t block_read = 0;
        const std::uint32_t *source_u32 = reinterpret_cast<const std::uint32_t*>(source);

        for (std::int32_t y = 0; y < height / 4; y++) {
            for (std::int32_t x = 0; x < width / 4; x++) {
                std::uint32_t block_part1 = common::byte_swap(source_u32[block_read++]);
                std::uint32_t block_part2 = common::byte_swap(source_u32[block_read++]);

                decompressBlockETC2(block_part1, block_part2, dest.data(), width, height, 4 * x, 4 * y);
            } 
        }
    }

    static bool convert_bgra_upload(std::vector<std::uint8_t> &dest, const void *data, const std::size_t data_size,
        const vec3 &size, const int dimensions, const std::size_t row_length, const std::uint32_t alignment) {
        const int height = dimensions == 1 ? 1 : size.y;
        const int depth = dimensions == 3 ? size.z : 1;
        if (size.x < 0 || height < 0 || depth < 0) {
            return false;
        }
        if (size.x == 0 || height == 0 || depth == 0) {
            dest.clear();
            return true;
        }
        if (static_cast<std::size_t>(height) > std::numeric_limits<std::size_t>::max() / depth) {
            return false;
        }
        return bgra8888_to_rgba(dest, data, data_size, size.x, static_cast<std::size_t>(height) * depth, row_length, alignment);
    }

    ogl_texture::image *ogl_texture::find_image(const int dim, const int level) {
        for (auto &img : images) {
            if ((img.dimensions == dim) && (img.level == level)) {
                return &img;
            }
        }

        return nullptr;
    }

    ogl_texture::image &ogl_texture::define_image(const int dim, const int level) {
        image *img = find_image(dim, level);

        if (!img) {
            img = &images.emplace_back();
            img->dimensions = dim;
            img->level = level;
        }

        return *img;
    }

    void ogl_texture::update_compressed_copy(image *img, const vec3 &offset, const vec3 &size, const void *data, const std::size_t data_size) {
        if (!img || !data) {
            return;
        }

        const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(data);

        if ((offset.x == 0) && (offset.y == 0) && (size.x == img->size.x) && (size.y == img->size.y)) {
            img->compressed_data.assign(bytes, bytes + data_size);
            return;
        }

        // Only the 4x4 blocks of ETC2 can be replaced separately
        static constexpr std::size_t BLOCK_SIZE = 8;

        const std::size_t image_blocks_per_row = (img->size.x + 3) / 4;
        const std::size_t blocks_per_row = (size.x + 3) / 4;
        const std::size_t row_count = (size.y + 3) / 4;

        for (std::size_t row = 0; row < row_count; row++) {
            const std::size_t dest = ((offset.y / 4 + row) * image_blocks_per_row + offset.x / 4) * BLOCK_SIZE;
            const std::size_t source = row * blocks_per_row * BLOCK_SIZE;
            const std::size_t length = blocks_per_row * BLOCK_SIZE;

            if ((dest + length <= img->compressed_data.size()) && (source + length <= data_size)) {
                std::copy(bytes + source, bytes + source + length, img->compressed_data.begin() + dest);
            }
        }
    }

    bool ogl_texture::create(graphics_driver *driver, const int dim, const int miplvl, const vec3 &size, const texture_format internal_format,
        const texture_format format, const texture_data_type data_type, void *data, const std::size_t total_size, const std::size_t ppl,
        const std::uint32_t unpack_alignment) {
        if (!texture)
            glGenTextures(1, &texture);

        dimensions = dim;
        tex_size = size;
        tex_data_type = data_type;
        pixels_per_line = ppl;

        bind(driver, 0);

        this->internal_format = internal_format;
        this->format = format;

        bool res = true;

        drivers::texture_format converted_internal_format = internal_format;
        drivers::texture_format converted_format = format;
        drivers::texture_data_type converted_data_type = tex_data_type;

        auto *ogl_driver = static_cast<ogl_graphics_driver *>(driver);
#if EKA2L1_PLATFORM(IOS)
        const bool use_bgra_internal_format = false;
#else
        const bool use_bgra_internal_format = ogl_driver->is_stricted() && !ogl_driver->convert_bgra_uploads();
#endif
        if (converted_internal_format == texture_format::bgra && !use_bgra_internal_format) {
            converted_internal_format = texture_format::rgba;
        }

        std::size_t upload_row_length = ppl;
        std::uint32_t upload_alignment = unpack_alignment;

        std::vector<std::uint8_t> converted_data;
        if (converted_format == texture_format::bgra && ogl_driver->convert_bgra_uploads()) {
            converted_format = texture_format::rgba;
            if (data) {
                if (data_type != texture_data_type::ubyte || !convert_bgra_upload(converted_data, data, total_size,
                        size, dimensions, ppl, unpack_alignment)) {
                    LOG_ERROR(DRIVER_GRAPHICS, "Invalid BGRA8888 texture upload");
                    unbind(driver);
                    return false;
                }
                data = converted_data.data();
                upload_row_length = 0;
                upload_alignment = 4;
            }
        }

        if (tex_data_type == drivers::texture_data_type::compressed) {
            if (internal_format == drivers::texture_format::etc2_rgb8 && !ogl_driver->get_supported_feature(OGL_FEATURE_SUPPORT_ETC2)) {
                converted_data_type = drivers::texture_data_type::ubyte;
                converted_internal_format = drivers::texture_format::rgb;
                converted_format = drivers::texture_format::rgb;

                decode_rgb_etc2_texture(converted_data, reinterpret_cast<std::uint8_t*>(data), size.x, size.y);

                data = converted_data.data();
            } else if (((internal_format == drivers::texture_format::pvrtc_4bppv1_rgba) || (internal_format == drivers::texture_format::pvrtc_2bppv1_rgba) || (internal_format == drivers::texture_format::pvrtc_4bppv1_rgb) ||
                (internal_format == drivers::texture_format::pvrtc_2bppv1_rgb)) && !ogl_driver->get_supported_feature(OGL_FEATURE_SUPPORT_PVRTC)) {
                converted_data_type = drivers::texture_data_type::ubyte;
                converted_internal_format = drivers::texture_format::rgba;
                converted_format = drivers::texture_format::rgba;

                std::uint32_t is_2bit = ((internal_format == drivers::texture_format::pvrtc_2bppv1_rgba) || (internal_format == drivers::texture_format::pvrtc_2bppv1_rgb));

                converted_data.resize(4 * size.x * size.y);
                PVRTDecompressPVRTC(data, is_2bit, size.x, size.y, 0, converted_data.data());

                data = converted_data.data();
            }
        }

        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(upload_row_length));
        glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(upload_alignment));

        if (converted_data_type == drivers::texture_data_type::compressed) {
            switch (dimensions) {
            case 1:
                glCompressedTexImage1D(GL_TEXTURE_1D, miplvl, texture_format_to_gl_enum(internal_format), tex_size.x, 0, static_cast<GLsizei>(total_size), data);
                break;

            case 2:
                glCompressedTexImage2D(GL_TEXTURE_2D, miplvl, texture_format_to_gl_enum(internal_format), tex_size.x, tex_size.y, 0, static_cast<GLsizei>(total_size), data);
                break;

            case 3:
                glCompressedTexImage3D(GL_TEXTURE_3D, miplvl, texture_format_to_gl_enum(internal_format), tex_size.x, tex_size.y, tex_size.z, 0, static_cast<GLsizei>(total_size), data);
                break;

            case 4:
            case 5:
            case 6:
            case 7:
            case 8:
            case 9:
                glCompressedTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (dimensions - 4), miplvl, texture_format_to_gl_enum(internal_format), tex_size.x, tex_size.y, 0, static_cast<GLsizei>(total_size), data);
                break;

            default: {
                res = false;
                break;
            }
            }
        } else {
            switch (dimensions) {
            case 1:
                glTexImage1D(GL_TEXTURE_1D, miplvl, texture_format_to_gl_enum(converted_internal_format), tex_size.x, 0, texture_format_to_gl_enum(converted_format),
                    texture_data_type_to_gl_enum(converted_data_type), data);

                break;

            case 2:
                glTexImage2D(GL_TEXTURE_2D, miplvl, texture_format_to_gl_enum(converted_internal_format), tex_size.x, tex_size.y, 0, texture_format_to_gl_enum(converted_format),
                    texture_data_type_to_gl_enum(converted_data_type), data);

                break;

            case 3:
                glTexImage3D(GL_TEXTURE_3D, miplvl, texture_format_to_gl_enum(converted_internal_format), tex_size.x, tex_size.y, tex_size.z, 0, texture_format_to_gl_enum(converted_format),
                    texture_data_type_to_gl_enum(converted_data_type), data);

                break;

            case 4:
            case 5:
            case 6:
            case 7:
            case 8:
            case 9:
                glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (dimensions - 4), miplvl, texture_format_to_gl_enum(converted_internal_format), tex_size.x, tex_size.y, 0, texture_format_to_gl_enum(converted_format),
                    texture_data_type_to_gl_enum(converted_data_type), data);

                break;

            default: {
                res = false;
                break;
            }
            }
        }

        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        unbind(driver);

        if (!res) {
            glDeleteTextures(1, &texture);
            return res;
        }

        image &img = define_image(dim, miplvl);
        img.size = size;
        img.internal_format = converted_internal_format;
        img.format = converted_format;
        img.data_type = converted_data_type;
        img.compressed_data.clear();

        if ((converted_data_type == drivers::texture_data_type::compressed) && data) {
            const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(data);
            img.compressed_data.assign(bytes, bytes + total_size);
        }

        return res;
    }

    ogl_texture::~ogl_texture() {
        if (texture) {
            glDeleteTextures(1, &texture);
        }
    }

    void ogl_texture::set_filter_minmag(const bool min, const filter_option op) {
        bind(nullptr, 0);
        glTexParameteri(to_gl_tex_dim(dimensions), (min ? GL_TEXTURE_MIN_FILTER : GL_TEXTURE_MAG_FILTER), to_filter_option(op));
        unbind(nullptr);
    }

    void ogl_texture::set_addressing_mode(const addressing_direction dir, const addressing_option op) {
        bind(nullptr, 0);
        glTexParameteri(to_gl_tex_dim(dimensions), to_tex_parameter_enum(dir), to_tex_wrapping_enum(op));
        unbind(nullptr);
    }

    void ogl_texture::generate_mips() {
        bind(nullptr, 0);
        glGenerateMipmap(to_gl_tex_dim(dimensions));

        GLint max_level = 0;
        glGetTexParameteriv(to_gl_tex_dim(dimensions), GL_TEXTURE_MAX_LEVEL, &max_level);

        unbind(nullptr);

        const std::vector<image> bases = images;

        for (const image &base : bases) {
            if ((base.level != 0) || (base.data_type == texture_data_type::compressed)) {
                continue;
            }

            vec3 level_size = base.size;

            for (int level = 1; (level <= max_level) && ((level_size.x > 1) || (level_size.y > 1)); level++) {
                level_size.x = common::max(level_size.x / 2, 1);
                level_size.y = common::max(level_size.y / 2, 1);

                image &img = define_image(base.dimensions, level);
                img = base;
                img.level = level;
                img.size = level_size;
            }
        }
    }

    static GLint translate_hal_swizzle_to_gl_swizzle(channel_swizzle swizz) {
        switch (swizz) {
        case channel_swizzle::red:
            return GL_RED;

        case channel_swizzle::blue:
            return GL_BLUE;

        case channel_swizzle::green:
            return GL_GREEN;

        case channel_swizzle::alpha:
            return GL_ALPHA;

        case channel_swizzle::one:
            return GL_ONE;

        case channel_swizzle::zero:
            return GL_ZERO;

        default:
            break;
        }

        assert(false && "UNREACHABLE");
        return GL_ONE;
    }

    void ogl_texture::set_channel_swizzle(channel_swizzles swizz) {
        GLint swizz_gl[4];

        for (int i = 0; i < 4; i++) {
            swizz_gl[i] = translate_hal_swizzle_to_gl_swizzle(swizz[i]);
        }

        GLenum bind_point = to_gl_tex_dim(dimensions);

        bind(nullptr, 0);
        glTexParameteri(bind_point, GL_TEXTURE_SWIZZLE_R, swizz_gl[0]);
        glTexParameteri(bind_point, GL_TEXTURE_SWIZZLE_G, swizz_gl[1]);
        glTexParameteri(bind_point, GL_TEXTURE_SWIZZLE_B, swizz_gl[2]);
        glTexParameteri(bind_point, GL_TEXTURE_SWIZZLE_A, swizz_gl[3]);
        unbind(nullptr);
    }

    static GLenum get_binding_enum_dim(const int dim) {
        switch (dim) {
        case 1: {
            return GL_TEXTURE_BINDING_1D;
        }

        case 2: {
            return GL_TEXTURE_BINDING_2D;
        }

        case 3: {
            return GL_TEXTURE_BINDING_3D;
        }

        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
            return GL_TEXTURE_BINDING_CUBE_MAP;

        default:
            break;
        }

        return GL_TEXTURE_BINDING_2D;
    }

    void ogl_texture::bind(graphics_driver *driver, const int binding) {
        glGetIntegerv(GL_ACTIVE_TEXTURE, &last_active);
        last_binding = GL_TEXTURE0 + binding;
        glActiveTexture(last_binding);
        glGetIntegerv(get_binding_enum_dim(dimensions), &last_tex);
        glBindTexture(to_gl_tex_dim(dimensions), texture);
    }

    void ogl_texture::unbind(graphics_driver *driver) {
        glActiveTexture(last_binding);
        glBindTexture(to_gl_tex_dim(dimensions), last_tex);
        glActiveTexture(last_active);
        last_tex = 0;
    }

    void ogl_texture::update_data(graphics_driver *driver, const int mip_lvl, const vec3 &offset, const vec3 &size, const std::size_t pixels_per_line,
        const texture_format data_format, const texture_data_type data_type, const void *data, const std::size_t data_size, const std::uint32_t alg) {
        bind(driver, 0);

        drivers::texture_format converted_format = data_format;
        drivers::texture_data_type converted_data_type = data_type;

        std::size_t upload_row_length = pixels_per_line;
        std::uint32_t upload_alignment = alg;
        std::vector<std::uint8_t> converted_data;
        auto *ogl_driver = static_cast<ogl_graphics_driver *>(driver);
        if (converted_format == texture_format::bgra && ogl_driver->convert_bgra_uploads()) {
            if (data_type != texture_data_type::ubyte || !convert_bgra_upload(converted_data, data, data_size,
                    size, dimensions, pixels_per_line, alg)) {
                LOG_ERROR(DRIVER_GRAPHICS, "Invalid BGRA8888 texture update");
                unbind(driver);
                return;
            }
            converted_format = texture_format::rgba;
            data = converted_data.data();
            upload_row_length = 0;
            upload_alignment = 4;
        }
        if (data_type == drivers::texture_data_type::compressed) {
            if (!ogl_driver->get_supported_feature(OGL_FEATURE_SUPPORT_ETC2)) {
                converted_data_type = drivers::texture_data_type::ubyte;
                converted_format = drivers::texture_format::rgb;

                decode_rgb_etc2_texture(converted_data, reinterpret_cast<const std::uint8_t*>(data), size.x, size.y);

                data = converted_data.data();
            }
        }
    
        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(upload_row_length));
        glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(upload_alignment));

        if (converted_data_type == texture_data_type::compressed) {
            switch (dimensions) {
            case 1:
                glCompressedTexSubImage1D(GL_TEXTURE_1D, mip_lvl, offset.x, size.x, texture_format_to_gl_enum(data_format), static_cast<GLsizei>(data_size), data);
                break;

            case 2: {
                glCompressedTexSubImage2D(GL_TEXTURE_2D, mip_lvl, offset.x, offset.y, size.x, size.y, texture_format_to_gl_enum(data_format), static_cast<GLsizei>(data_size), data);
                update_compressed_copy(find_image(2, mip_lvl), offset, size, data, data_size);
                break;
            }

            case 3:
                glCompressedTexSubImage3D(GL_TEXTURE_3D, mip_lvl, offset.x, offset.y, offset.z, size.x, size.y, size.z, texture_format_to_gl_enum(data_format),
                    static_cast<GLsizei>(data_size), data);

                break;

            default:
                break;
            }
        } else {
            switch (dimensions) {
            case 1:
                glTexSubImage1D(GL_TEXTURE_1D, mip_lvl, offset.x, size.x, texture_format_to_gl_enum(converted_format), texture_data_type_to_gl_enum(converted_data_type), data);
                break;

            case 2: {
                glTexSubImage2D(GL_TEXTURE_2D, mip_lvl, offset.x, offset.y, size.x, size.y, texture_format_to_gl_enum(converted_format), texture_data_type_to_gl_enum(converted_data_type), data);
                break;
            }

            case 3:
                glTexSubImage3D(GL_TEXTURE_3D, mip_lvl, offset.x, offset.y, offset.z, size.x, size.y, size.z, texture_format_to_gl_enum(converted_format),
                    texture_data_type_to_gl_enum(converted_data_type), data);

                break;

            default:
                break;
            }
        }

        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        unbind(driver);
    }

    void ogl_texture::set_max_mip_level(const std::uint32_t max_mip) {
        bind(nullptr, 0);
        glTexParameteri(to_gl_tex_dim(dimensions), GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(max_mip));
        unbind(nullptr);
    }
    
    // Blits whole images between a pair of throwaway framebuffers, leaving every other binding as found.
    class image_blitter {
        GLuint fbs_[2];
        GLint last_read_fb_;
        GLint last_draw_fb_;
        GLboolean scissor_;

        static GLenum attachment_of(const texture_format format) {
            switch (format) {
            case texture_format::depth16:
            case texture_format::depth24:
            case texture_format::depth_component:
                return GL_DEPTH_ATTACHMENT;

            case texture_format::stencil8:
                return GL_STENCIL_ATTACHMENT;

            case texture_format::depth_stencil:
            case texture_format::depth24_stencil8:
                return GL_DEPTH_STENCIL_ATTACHMENT;

            default:
                return GL_COLOR_ATTACHMENT0;
            }
        }

        static void detach(const GLenum fb_target) {
            for (const GLenum attachment : { GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT }) {
                glFramebufferRenderbuffer(fb_target, attachment, GL_RENDERBUFFER, 0);
            }
        }

        bool blit(const GLenum attachment, const int width, const int height) {
            GLbitfield mask = 0;

            switch (attachment) {
            case GL_DEPTH_ATTACHMENT:
                mask = GL_DEPTH_BUFFER_BIT;
                break;

            case GL_STENCIL_ATTACHMENT:
                mask = GL_STENCIL_BUFFER_BIT;
                break;

            case GL_DEPTH_STENCIL_ATTACHMENT:
                mask = GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
                break;

            default:
                mask = GL_COLOR_BUFFER_BIT;
                break;
            }

            const GLenum color = (mask == GL_COLOR_BUFFER_BIT) ? GL_COLOR_ATTACHMENT0 : GL_NONE;
            glReadBuffer(color);
            glDrawBuffers(1, &color);

            const bool complete = (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
                && (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

            if (complete) {
                glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, mask, GL_NEAREST);
            }

            detach(GL_READ_FRAMEBUFFER);
            detach(GL_DRAW_FRAMEBUFFER);

            return complete;
        }

    public:
        explicit image_blitter() {
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &last_read_fb_);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &last_draw_fb_);
            scissor_ = glIsEnabled(GL_SCISSOR_TEST);

            glGenFramebuffers(2, fbs_);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs_[0]);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbs_[1]);
            glDisable(GL_SCISSOR_TEST);
        }

        ~image_blitter() {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, last_read_fb_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, last_draw_fb_);
            glDeleteFramebuffers(2, fbs_);

            if (scissor_) {
                glEnable(GL_SCISSOR_TEST);
            }
        }

        bool copy_texture_image(const GLenum target, const GLuint source, const GLuint dest, const int level, const texture_format format,
            const int width, const int height) {
            const GLenum attachment = attachment_of(format);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, attachment, target, source, level);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, target, dest, level);

            return blit(attachment, width, height);
        }

        bool copy_renderbuffer(const GLuint source, const GLuint dest, const texture_format format, const int width, const int height) {
            const GLenum attachment = attachment_of(format);
            glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, attachment, GL_RENDERBUFFER, source);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, attachment, GL_RENDERBUFFER, dest);

            return blit(attachment, width, height);
        }
    };

    static void set_level_range(ogl_texture &tex, const GLenum target, const GLint base, const GLint max) {
        tex.bind(nullptr, 0);
        glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, base);
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, max);
        tex.unbind(nullptr);
    }

    bool ogl_texture::copy_from(graphics_driver *driver, drivers::texture &source_base) {
        ogl_texture &source = static_cast<ogl_texture &>(source_base);

        if (&source == this) {
            return true;
        }

        const GLenum target = to_gl_tex_dim(source.dimensions);

        if (!source.texture || ((target != GL_TEXTURE_2D) && (target != GL_TEXTURE_CUBE_MAP))) {
            return false;
        }

        const bool stale_image = std::any_of(images.begin(), images.end(), [&](const image &img) {
            return !source.find_image(img.dimensions, img.level);
        });

        // A GL name can neither change its target nor drop an image
        if (texture && (stale_image || (static_cast<GLenum>(to_gl_tex_dim(dimensions)) != target))) {
            glDeleteTextures(1, &texture);
            texture = 0;
        }

        if (!texture) {
            glGenTextures(1, &texture);
        }

        dimensions = source.dimensions;
        tex_size = source.tex_size;
        internal_format = source.internal_format;
        format = source.format;
        tex_data_type = source.tex_data_type;
        pixels_per_line = source.pixels_per_line;
        images = source.images;

        static const GLenum PARAMETERS[] = {
            GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T,
            GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B, GL_TEXTURE_SWIZZLE_A,
            GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL
        };
        static constexpr std::size_t PARAMETER_COUNT = sizeof(PARAMETERS) / sizeof(PARAMETERS[0]);

        GLint values[PARAMETER_COUNT] = {};
        GLfloat anisotrophy = 1.0f;
        const bool has_anisotrophy = driver->support_extension(graphics_driver_extension_anisotrophy_filtering);

        source.bind(driver, 0);

        for (std::size_t i = 0; i < PARAMETER_COUNT; i++) {
            glGetTexParameteriv(target, PARAMETERS[i], &values[i]);
        }

        if (has_anisotrophy) {
            glGetTexParameterfv(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, &anisotrophy);
        }

        source.unbind(driver);
        bind(driver, 0);

        for (std::size_t i = 0; i < PARAMETER_COUNT; i++) {
            glTexParameteri(target, PARAMETERS[i], values[i]);
        }

        if (has_anisotrophy) {
            glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, anisotrophy);
        }

        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

        for (const image &img : images) {
            const GLenum image_target = (img.dimensions == 2) ? GL_TEXTURE_2D : (GL_TEXTURE_CUBE_MAP_POSITIVE_X + img.dimensions - 4);

            if (img.data_type == texture_data_type::compressed) {
                glCompressedTexImage2D(image_target, img.level, texture_format_to_gl_enum(img.internal_format), img.size.x, img.size.y, 0,
                    static_cast<GLsizei>(img.compressed_data.size()), img.compressed_data.data());
            } else {
                glTexImage2D(image_target, img.level, texture_format_to_gl_enum(img.internal_format), img.size.x, img.size.y, 0,
                    texture_format_to_gl_enum(img.format), texture_data_type_to_gl_enum(img.data_type), nullptr);
            }
        }

        unbind(driver);

        const GLint base_level = values[PARAMETER_COUNT - 2];
        const GLint max_level = values[PARAMETER_COUNT - 1];

        image_blitter blitter;
        bool result = true;

        for (const image &img : images) {
            if ((img.data_type == texture_data_type::compressed) || (img.size.x <= 0) || (img.size.y <= 0)) {
                continue;
            }

            const GLenum image_target = (img.dimensions == 2) ? GL_TEXTURE_2D : (GL_TEXTURE_CUBE_MAP_POSITIVE_X + img.dimensions - 4);

            // An image outside of a complete mipmap chain is only attachable while it is the base level
            set_level_range(source, target, img.level, img.level);
            set_level_range(*this, target, img.level, img.level);

            if (!blitter.copy_texture_image(image_target, source.texture, texture, img.level, img.internal_format, img.size.x, img.size.y)) {
                LOG_ERROR(DRIVER_GRAPHICS, "Unable to copy texture image (format={}, level={}, size={}x{})", static_cast<int>(img.internal_format),
                    img.level, img.size.x, img.size.y);
                result = false;
            }
        }

        set_level_range(source, target, base_level, max_level);
        set_level_range(*this, target, base_level, max_level);

        return result;
    }

    void ogl_renderbuffer::bind(graphics_driver *driver, const int binding) {
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &last_renderbuffer);
        glBindRenderbuffer(GL_RENDERBUFFER, handle);
    }

    void ogl_renderbuffer::unbind(graphics_driver *driver) {
        glBindRenderbuffer(GL_RENDERBUFFER, last_renderbuffer);
        last_renderbuffer = 0;
    }

    bool ogl_renderbuffer::create(graphics_driver *driver, const vec2 &size, const texture_format format) {
        if (!handle) {
            glGenRenderbuffers(1, &handle);
        }

        this->internal_format = format;
        this->tex_size = size;

        bind(nullptr, 0);
        glRenderbufferStorage(GL_RENDERBUFFER, texture_format_to_gl_enum(format), size.x, size.y);
        unbind(nullptr);

        return true;
    }

    bool ogl_renderbuffer::copy_from(graphics_driver *driver, renderbuffer &source_base) {
        ogl_renderbuffer &source = static_cast<ogl_renderbuffer &>(source_base);

        if (&source == this) {
            return true;
        }

        if (!source.handle || !create(driver, source.tex_size, source.internal_format)) {
            return false;
        }

        if ((tex_size.x <= 0) || (tex_size.y <= 0)) {
            return true;
        }

        image_blitter blitter;
        return blitter.copy_renderbuffer(source.handle, handle, internal_format, tex_size.x, tex_size.y);
    }

    ogl_renderbuffer::ogl_renderbuffer() {
    }

    ogl_renderbuffer::~ogl_renderbuffer() {
        if (handle) {
            glDeleteRenderbuffers(1, &handle);
        }
    }
}
