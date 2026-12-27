/*
 * gnuVG - a free Vector Graphics library
 * Copyright (C) 2016 by Anton Persson
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Lesser General Public License as
 *  published by the Free Software Foundation, either version 3 of
 *  the License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <dispatch/libraries/vg/gnuVG_image.hh>
#include <dispatch/libraries/vg/gnuVG_emuutils.hh>

namespace gnuVG {
	Image::Image(Context* ctx, const GraphicState &state, VGImageFormat format,
		     VGint width, VGint height,
		     VGbitfield allowedQuality)
		: Object(ctx) {
		if ((width <= 0) || (height <= 0)
			|| (width > ctx->vgGeti(VG_MAX_IMAGE_WIDTH)) || (height > ctx->vgGeti(VG_MAX_IMAGE_HEIGHT))
			|| (static_cast<std::int64_t>(width) * height > ctx->vgGeti(VG_MAX_IMAGE_PIXELS))) {
			ctx->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
			throw FailedToCreateImageException();
		}

		framebuffer = new Context::FrameBuffer;
		if (!ctx->create_framebuffer(state, framebuffer, format, width, height, allowedQuality, true)) {
			delete framebuffer;
			throw FailedToCreateImageException();
		}

		// New images are transparent black, but the texture (often recycled from the pool) starts out undefined.
		// A zero stride repeats the one cleared row down the whole image.
		const std::vector<std::uint8_t> transparent_row(static_cast<std::size_t>(width) * 4);
		ctx->copy_memory_to_framebuffer(state, framebuffer, nullptr, transparent_row.data(), 0, format, 0, 0, width, height);
	}

	Image::Image(Context *ctx, Image *parent, int subx, int suby, int width, int height)
		: Object(ctx)
		, parent(parent) {
		int parent_height = (parent->parent) ? parent->subset_info.subset_height : parent->framebuffer->height;
		int parent_width = (parent->parent) ? parent->subset_info.subset_width : parent->framebuffer->width;

		if ((subx < 0) || ((subx + width) > parent_width)) {
			throw FailedToCreateImageException();
		}
		
		if ((suby < 0) || ((suby + height) > parent_height)) {
			throw FailedToCreateImageException();
		}

		subset_info.subset_x = subx + ((parent->parent) ? parent->subset_info.subset_x : 0);
		subset_info.subset_y = suby + ((parent->parent) ? parent->subset_info.subset_y : 0);
		subset_info.original_subset_x = subx;
		subset_info.original_subset_y = suby;
		subset_info.subset_width = width;
		subset_info.subset_height = height;

		framebuffer = parent->framebuffer;
		framebuffer->ref_count++;

		parent->child_list.push(&child_link);
    }

	Image::Image(Context *ctx, eka2l1::drivers::handle color_buffer, VGImageFormat format, VGint width, VGint height,
		std::shared_ptr<void> owner)
		: Object(ctx)
		, external_owner(std::move(owner)) {
		framebuffer = new Context::FrameBuffer;
		framebuffer->color_buffer = color_buffer;
		framebuffer->external_color_buffer = true;
		framebuffer->width = width;
		framebuffer->height = height;
		framebuffer->format = format;
	}

	eka2l1::drivers::handle Image::share_as_bitmap(const GraphicState &state, std::uint32_t depth_bits) {
		// EGL rejects child images, parents and images already bound to a buffer.
		if (!context || parent || !child_list.empty() || framebuffer->external_color_buffer
			|| framebuffer->color_buffer_is_bitmap) {
			return 0;
		}

		eka2l1::drivers::handle bitmap = eka2l1::drivers::create_bitmap(state.driver,
			eka2l1::vec2(framebuffer->width, framebuffer->height), 32, depth_bits);
		if (!bitmap) {
			return 0;
		}

		Context::FrameBuffer shared;
		shared.color_buffer = bitmap;
		shared.color_buffer_is_bitmap = true;
		shared.width = framebuffer->width;
		shared.height = framebuffer->height;
		shared.format = framebuffer->format;

		context->copy_framebuffer_to_framebuffer(state, &shared, framebuffer, 0, 0, 0, 0,
			framebuffer->width, framebuffer->height);

		Context::FrameBuffer previous = *framebuffer;
		framebuffer->framebuffer = shared.framebuffer;
		framebuffer->color_buffer = shared.color_buffer;
		framebuffer->stencil_buffer = shared.stencil_buffer;
		framebuffer->scale_factor = -1.0f;
		framebuffer->color_buffer_is_bitmap = true;

		context->delete_framebuffer(state, &previous);
		return bitmap;
	}

	void Image::free_resources(const GraphicState &state) {
		framebuffer->ref_count--;
		if (context && (framebuffer->ref_count == 0)) {
			context->delete_framebuffer(state, framebuffer);
			delete framebuffer;
		}
	}

	void Image::snapshot_state(eka2l1::kernel::state_archive &ar) {
		context->snapshot_framebuffer(ar, *framebuffer);
	}

	eka2l1::drivers::handle *Image::snapshot_texture() {
		// The pixels of an EGLImage never change, and its owner keeps them alive.
		return framebuffer->external_color_buffer ? nullptr : &framebuffer->color_buffer;
	}

	Image::~Image() {
		while (!child_list.empty()) {
			Image *child = E_LOFF(child_list.first()->deque(), Image, child_link);
			child->parent = nullptr;
		}

		if (parent != nullptr) {
			child_link.deque();
		}
	}

	void Image::vgClearImage(const GraphicState &state, VGint x, VGint y, VGint width, VGint height) {
		if(context) {
			context->save_current_framebuffer();
			context->render_to_framebuffer(state, framebuffer);
			context->clear(state, x, y, width, height);
			context->restore_current_framebuffer(state);
		}
	}

	void Image::vgImageSubData(const GraphicState &state, const void * data, VGint dataStride,
				   VGImageFormat dataFormat,
				   VGint x, VGint y, VGint width, VGint height) {
		if(context) {
			context->copy_memory_to_framebuffer(
				state,
				framebuffer,
				&subset_info,
				data, dataStride,
				dataFormat,
				x, y,
				width, height);
		}
	}

	void Image::vgGetImageSubData(const GraphicState &state, void * data, VGint dataStride,
				      VGImageFormat dataFormat,
				      VGint x, VGint y,
				      VGint width, VGint height) {
		if (context) {
			context->copy_framebuffer_to_memory(
				state,
				framebuffer,
				&subset_info,
				data, dataStride,
				dataFormat,
				x, y,
				width, height);
		}
	}

	VGImage Image::vgChildImage(VGint x, VGint y, VGint width, VGint height) {
		// Check if there was a child that match this same property or not
		auto beg = child_list.first();
		auto end = child_list.end();

		while (beg != end) {
			Image *child = E_LOFF(beg, Image, child_link);
			if (context->is_registered(child) && (child->subset_info.original_subset_x == x) && (child->subset_info.original_subset_y == y) &&
				(child->subset_info.subset_width == width) && (child->subset_info.subset_height == height)) {
				return child->get_handle();
			}

			beg = beg->next;
		}

		auto registered = context->create<Image>(this, x, y, width, height);
		if (registered) {
			return registered->get_handle();
		}

		return VG_OUT_OF_MEMORY_ERROR;
	}

	Image* Image::vgGetParent() {
		return parent;
	}

	void Image::vgCopyImage(const GraphicState &state, 
				VGint dx, VGint dy,
				std::shared_ptr<Image> src, VGint sx, VGint sy,
				VGint width, VGint height,
				VGboolean dither) {
		if (context) {
			context->copy_framebuffer_to_framebuffer(
				state,
				framebuffer, src->framebuffer,
				dx, dy, sx, sy, width, height,
				&subset_info, &src->subset_info);
		}
	}

	void Image::vgDrawImage(const GraphicState &state, const bool for_glyph) {
		if(context) {
			const bool paint_alpha = framebuffer->format == VG_A_8
				&& context->vgGeti(VG_IMAGE_MODE) != VG_DRAW_IMAGE_NORMAL;
			context->trivial_render_framebuffer(state, framebuffer, 1, 1, VG_TILE_FILL, &subset_info, for_glyph, paint_alpha);
		}
	}

	void Image::vgSetPixels(const GraphicState &state, VGint dx, VGint dy,
				VGint sx, VGint sy,
				VGint width, VGint height) {
		if (context) {
			auto fbuf = context->get_internal_framebuffer(Context::GNUVG_CURRENT_FRAMEBUFFER);
			context->copy_framebuffer_to_framebuffer(state,
				fbuf, framebuffer,
				dx, dy, sx, sy, width, height,
				nullptr, &subset_info);
		}
	}

	void Image::vgGetPixels(const GraphicState &state, VGint dx, VGint dy,
				VGint sx, VGint sy,
				VGint width, VGint height) {
		if (context) {
			auto fbuf = context->get_internal_framebuffer(Context::GNUVG_CURRENT_FRAMEBUFFER);
			context->copy_framebuffer_to_framebuffer(state,
				framebuffer, fbuf,
				dx, dy, sx, sy, width, height,
				&subset_info, nullptr);
		}
	}

	/* inherited virtual interface */
	void Image::vgSetParameterf(VGint paramType, VGfloat value) {
	}

	void Image::vgSetParameteri(VGint paramType, VGint value) {
	}

	void Image::vgSetParameterfv(VGint paramType, VGint count, const VGfloat *values) {
	}

	void Image::vgSetParameteriv(VGint paramType, VGint count, const VGint *values) {
	}


	VGfloat Image::vgGetParameterf(VGint paramType) {
		context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
		return 0.0f;
	}

	VGint Image::vgGetParameteri(VGint paramType) {
		switch(paramType) {
		case VG_IMAGE_FORMAT:
			return framebuffer->format;
		case VG_IMAGE_WIDTH:
			return framebuffer->width;
		case VG_IMAGE_HEIGHT:
			return framebuffer->height;
		}
		context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
		return -1;
	}


	VGint Image::vgGetParameterVectorSize(VGint paramType) {
		return 1;
	}


	void Image::vgGetParameterfv(VGint paramType, VGint count, VGfloat *values) {
		context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
	}

	void Image::vgGetParameteriv(VGint paramType, VGint count, VGint *values) {
		if(count != 1)
			context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
		switch(paramType) {
		case VG_IMAGE_FORMAT:
		case VG_IMAGE_WIDTH:
		case VG_IMAGE_HEIGHT:
			values[0] = vgGetParameteri(paramType);
			return;
		}
		context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
	}

};

using namespace gnuVG;

namespace eka2l1::dispatch {
	BRIDGE_FUNC_LIBRARY(VGImage, vg_create_image_emu, VGImageFormat format, VGint width, VGint height,
		VGbitfield allowedQuality) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if(context) {
			try {
				auto image = context->create<Image>(state, format, width, height, allowedQuality);
				return (VGImage)image->get_handle();
			} catch(Image::FailedToCreateImageException e) {
				GNUVG_ERROR("vgCreateImage() - Failed to prepare framebuffer.\n");
			}
		} else {
			GNUVG_ERROR("vgCreateImage() - No valid context available.\n");
		}

		return VG_INVALID_HANDLE;
	}

	BRIDGE_FUNC_LIBRARY(void, vg_destroy_image_emu, VGImage image) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		context->dereference(state, image);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_clear_image_emu, VGImage image, VGint x, VGint y, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(image);
		if(i)
			i->vgClearImage(state, x, y, width, height);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_image_subdata_emu, VGImage image, const void * data, VGint dataStride,
		VGImageFormat dataFormat, VGint x, VGint y, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(image);
		if(i)
			i->vgImageSubData(state, data, dataStride, dataFormat, x, y, width, height);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_get_image_subdata_emu, VGImage image, void * data, VGint dataStride,
		VGImageFormat dataFormat, VGint x, VGint y, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(image);
		if(i)
			i->vgGetImageSubData(state, data, dataStride, dataFormat, x, y, width, height);
	}

	// What the fuck is this
	BRIDGE_FUNC_LIBRARY(VGImage, vg_child_image_emu, VGImage parent, VGint x, VGint y, VGint width, VGint height) {
		Context *context = gnuVG::get_active_context(sys);

		if (!context) {
			return VG_INVALID_HANDLE;
		}

		auto i = context->get<Image>(parent);
		if(i) {
			return i->vgChildImage(x, y, width, height);
		}

		return VG_INVALID_HANDLE;
	}

	BRIDGE_FUNC_LIBRARY(VGImage, vg_get_parent_emu, VGImage image) {
		Context *context = gnuVG::get_active_context(sys);

		if (!context) {
			return VG_NO_CONTEXT_ERROR;
		}

		auto i = context->get<Image>(image);
		if (i) {
			Image *parent = i->vgGetParent();
            if (parent) {
				return parent->get_handle();
			}

			return image;
		}

		return VG_BAD_HANDLE_ERROR;
	}

	BRIDGE_FUNC_LIBRARY(void, vg_copy_image_emu, VGImage dst, VGint dx, VGint dy,
		VGImage src, VGint sx, VGint sy, VGint width, VGint height, VGboolean dither) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto d = context->get<Image>(dst);
		auto s = context->get<Image>(src);
		if(d && s)
			d->vgCopyImage(state, dx, dy, s, sx, sy, width, height, dither);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_draw_image_emu, VGImage image) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(image);
		if(i)
			i->vgDrawImage(state);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_set_pixels_emu, VGint dx, VGint dy, VGImage src, VGint sx, VGint sy,
		VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(src);
		if(i)
			i->vgSetPixels(state, dx, dy, sx, sy, width, height);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_get_pixels_emu, VGImage dst, VGint dx, VGint dy,
		VGint sx, VGint sy, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (!context) {
			return;
		}

		auto i = context->get<Image>(dst);
		if(i)
			i->vgGetPixels(state, dx, dy, sx, sy, width, height);
	}

	BRIDGE_FUNC_LIBRARY(void, vg_write_pixels_emu, const void * data, VGint dataStride, VGImageFormat dataFormat,
		VGint dx, VGint dy, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (context) {
			auto fbuf = context->get_internal_framebuffer(Context::GNUVG_CURRENT_FRAMEBUFFER);
			context->copy_memory_to_framebuffer(
				state,
				fbuf,
				nullptr,
				data, dataStride,
				dataFormat,
				dx, dy,
				width, height);
		}
	}

	BRIDGE_FUNC_LIBRARY(void, vg_read_pixels_emu, void * data, VGint dataStride,
		VGImageFormat dataFormat, VGint sx, VGint sy, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (context) {
			auto fbuf = context->get_internal_framebuffer(Context::GNUVG_CURRENT_FRAMEBUFFER);
			context->copy_framebuffer_to_memory(
				state,
				fbuf,
				nullptr,
				data, dataStride,
				dataFormat,
				sx, sy,
				width, height);
		}
	}

	BRIDGE_FUNC_LIBRARY(void, vg_copy_pixels_emu, VGint dx, VGint dy, VGint sx, VGint sy, VGint width, VGint height) {
		GraphicState state;
		Context *context = gnuVG::get_active_context(sys, &state);

		if (context) {
			if ((width <= 0) || (height <= 0)) {
				context->set_error(VG_ILLEGAL_ARGUMENT_ERROR);
				return;
			}

			auto fbuf = context->get_internal_framebuffer(Context::GNUVG_CURRENT_FRAMEBUFFER);
			context->copy_framebuffer_to_framebuffer(state, fbuf, fbuf, dx, dy, sx, sy, width, height);
		}
	}
}
