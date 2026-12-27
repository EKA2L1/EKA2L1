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

#pragma once

#include <drivers/graphics/common.h>
#include <drivers/itc.h>

#include <dispatch/libraries/gles1/shaderman.h>
#include <dispatch/libraries/vg/gnuVG_shaderman.hh>

#include <services/window/classes/winuser.h>

#include <common/vecx.h>
#include <common/container.h>

#include <kernel/common.h>
#include <kernel/state_archive.h>
#include <utils/err.h>
#include <utils/reqsts.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <stack>
#include <vector>

namespace eka2l1 {
    class kernel_system;

    namespace epoc {
        struct screen;
        struct canvas_base;
    }

    namespace drivers {
        class graphics_driver;
    }
}

namespace eka2l1::dispatch {
    enum {
        EGL_FALSE = 0,
        EGL_OPENGL_ES1_BIT = 1,
        EGL_OPENVG_BIT = 2,
        EGL_OPENGL_ES2_BIT = 4,
        EGL_OPENGL_BIT = 8,
        EGL_NO_SURFACE_EMU = 0,
        EGL_NO_CONTEXT_EMU = 0,
        EGL_TRUE = 1,
        EGL_PBUFFER_BIT_EMU = 1,
        EGL_PIXMAP_BIT_EMU = 2,
        EGL_WINDOW_BIT_EMU = 4,
        EGL_CORE_NATIVE_ENGINE_EMU = 0x305B,
        EGL_MAJOR_VERSION_EMU = 1,
        EGL_MINOR_VERSION_EMU = 4,
        EGL_SUCCESS = 0x3000,
        EGL_BAD_ACCESS_EMU = 0x3002,
        EGL_BAD_ALLOC_EMU = 0x3003,
        EGL_BAD_ATTRIBUTE_EMU = 0x3004,
        EGL_BAD_CONFIG = 0x3005,
        EGL_BAD_CONTEXT_EMU = 0x3006,
        EGL_BAD_DISPLAY_EMU = 0x3008,
        EGL_BAD_MATCH_EMU = 0x3009,
        EGL_BAD_NATIVE_PIXMAP_EMU = 0x300A,
        EGL_BAD_NATIVE_WINDOW_EMU = 0x300B,
        EGL_BAD_PARAMETER_EMU = 0x300C,
        EGL_BAD_ENDPOINT_NOK_EMU = 0x30D4,
        EGL_BAD_SURFACE_EMU = 0x300D,
        EGL_BUFFER_SIZE_EMU = 0x3020,
        EGL_ALPHA_SIZE_EMU = 0x3021,
        EGL_BLUE_SIZE_EMU = 0x3022,
        EGL_GREEN_SIZE_EMU = 0x3023,
        EGL_RED_SIZE_EMU = 0x3024,
        EGL_DEPTH_SIZE_EMU = 0x3025,
        EGL_STENCIL_SIZE_EMU = 0x3026,
        EGL_CONFIG_CAVEAT_EMU = 0x3027,
        EGL_CONFIG_ID_EMU = 0x3028,
        EGL_LEVEL_EMU = 0x3029,
        EGL_MAX_PBUFFER_HEIGHT_EMU = 0x302A,
        EGL_MAX_PBUFFER_PIXELS_EMU = 0x302B,
        EGL_MAX_PBUFFER_WIDTH_EMU = 0x302C,
        EGL_NATIVE_RENDERABLE_EMU = 0x302D,
        EGL_NATIVE_VISUAL_ID_EMU = 0x302E,
        EGL_NATIVE_VISUAL_TYPE_EMU = 0x302F,
        EGL_SAMPLES_EMU = 0x3031,
        EGL_SAMPLE_BUFFERS_EMU = 0x3032,
        EGL_SURFACE_TYPE_EMU = 0x3033,
        EGL_TRANSPARENT_TYPE_EMU = 0x3034,
        EGL_TRANSPARENT_BLUE_VALUE_EMU = 0x3035,
        EGL_TRANSPARENT_GREEN_VALUE_EMU = 0x3036,
        EGL_TRANSPARENT_RED_VALUE_EMU = 0x3037,
        EGL_NONE_EMU = 0x3038,
        EGL_BIND_TO_TEXTURE_RGB_EMU = 0x3039,
        EGL_BIND_TO_TEXTURE_RGBA_EMU = 0x303A,
        EGL_MIN_SWAP_INTERVAL_EMU = 0x303B,
        EGL_MAX_SWAP_INTERVAL_EMU = 0x303C,
        EGL_LUMINANCE_SIZE_EMU = 0x303D,
        EGL_ALPHA_MASK_SIZE_EMU = 0x303E,
        EGL_COLOR_BUFFER_TYPE_EMU = 0x303F,
        EGL_RENDERABLE_TYPE_EMU = 0x3040,
        EGL_CONFORMANT_EMU = 0x3042,
        EGL_CLIENT_APIS_EMU = 0x308D,
        EGL_RGB_BUFFER_EMU = 0x308E,
        EGL_VENDOR_EMU = 0x3053,
        EGL_VERSION_EMU = 0x3054,
        EGL_EXTENSIONS_EMU = 0x3055,
        EGL_HEIGHT_EMU = 0x3056,
        EGL_WIDTH_EMU = 0x3057,
        EGL_DRAW_EMU = 0x3059,
        EGL_READ_EMU = 0x305A,
        EGL_NO_TEXTURE_EMU = 0x305C,
        EGL_OPENVG_IMAGE_EMU = 0x3096,
        EGL_TEXTURE_RGB_EMU = 0x305D,
        EGL_TEXTURE_RGBA_EMU = 0x305E,
        EGL_TEXTURE_2D_EMU = 0x305F,
        EGL_TEXTURE_FORMAT_EMU = 0x3080,
        EGL_TEXTURE_TARGET_EMU = 0x3081,
        EGL_BACK_BUFFER_EMU = 0x3084,
        EGL_SWAP_BEHAVIOUR = 0x3093,
        EGL_SWAP_BUFFER_PRESERVED = 0x3094,
        EGL_SWAP_BUFFER_DESTROYED = 0x3095,
        EGL_CONTEXT_MAJOR_VERSION_KHR_EMU = 0x3098,
        EGL_OPENGL_ES_API_EMU = 0x30A0,
        EGL_OPENVG_API_EMU = 0x30A1,
        EGL_OPENGL_API_EMU = 0x30A2,
        GL_NO_ERROR = 0,
        GL_ZERO_EMU = 0,
        GL_ONE_EMU = 1,
        GL_POINTS_EMU = 0x0000,
        GL_LINES_EMU = 0x0001,
        GL_LINE_LOOP_EMU = 0x0002,
        GL_LINE_STRIP_EMU = 0x0003,
        GL_TRIANGLES_EMU = 0x0004,
        GL_TRIANGLE_STRIP_EMU = 0x0005,
        GL_TRIANGLE_FAN_EMU = 0x0006,
        GL_NEVER_EMU = 0x0200,
        GL_LESS_EMU = 0x0201,
        GL_EQUAL_EMU = 0x0202,
        GL_LEQUAL_EMU = 0x0203,
        GL_GREATER_EMU = 0x0204,
        GL_NOTEQUAL_EMU = 0x0205,
        GL_GEQUAL_EMU = 0x0206,
        GL_ALWAYS_EMU = 0x0207,
        GL_FRONT_EMU = 0x0404,
        GL_BACK_EMU = 0x0405,
        GL_FRONT_AND_BACK_EMU = 0x0408,
        GL_OUT_OF_MEMORY = 0x0505,
        GL_INVALID_ENUM = 0x0500,
        GL_INVALID_VALUE = 0x0501,
        GL_INVALID_OPERATION = 0x0502,
        GL_STACK_OVERFLOW = 0x0503,
        GL_STACK_UNDERFLOW = 0x0504,
        GL_CLOCKWISE_EMU = 0x0900,
        GL_COUNTER_CLOCKWISE_EMU = 0x0901,
        GL_INVALID_FRAMEBUFFER_OPERATION = 0x0506,
        GL_EXP_EMU = 0x800,
        GL_EXP2_EMU = 0x801,
        GL_POINT_SMOOTH_EMU = 0x0B10,
        GL_LINE_SMOOTH_EMU = 0x0B20,
        GL_CULL_FACE_EMU = 0x0B44,
        GL_LIGHTING_EMU = 0x0B50,
        GL_COLOR_MATERIAL_EMU = 0x0B57,
        GL_FOG_EMU = 0x0B60,
        GL_FOG_DENSITY_EMU = 0x0B62,
        GL_FOG_START_EMU = 0x0B63,
        GL_FOG_END_EMU = 0x0B64,
        GL_FOG_MODE_EMU = 0x0B65,
        GL_FOG_COLOR_EMU = 0x0B66,
        GL_DEPTH_TEST_EMU = 0x0B71,
        GL_STENCIL_TEST_EMU = 0x0B90,
        GL_NORMALIZE_EMU = 0x0BA1,
        GL_ALPHA_TEST_EMU = 0x0BC0,
        GL_ALPHA_TEST_FUNC_EMU = 0x0BC1,
        GL_ALPHA_TEST_REF_EMU = 0x0BC2,
        GL_RESCALE_NORMAL_EMU = 0x803A,
        GL_POLYGON_OFFSET_FILL_EMU = 0x8037,
        GL_RGBA4_EMU = 0x8056,
        GL_RGB5_A1_EMU = 0x8057,
        GL_MULTISAMPLE_EMU = 0x809D,
        GL_SAMPLE_ALPHA_TO_COVERAGE_EMU = 0x809E,
        GL_SAMPLE_ALPHA_TO_ONE_EMU = 0x809F,
        GL_SAMPLE_COVERAGE_EMU = 0x80A0,
        GL_DITHER_EMU = 0x0BD0,
        GL_BLEND_EMU = 0x0BE2,
        GL_COLOR_LOGIC_OP_EMU = 0x0BF2,
        GL_LIGHT_MODEL_AMBIENT_EMU = 0x0B53,
        GL_LIGHT_MODEL_TWO_SIDE_EMU = 0x0B52,
        GL_SCISSOR_TEST_EMU = 0x0C11,
        GL_TEXTURE_2D_EMU = 0x0DE1,
        GL_DEPTH_BUFFER_BIT_EMU = 0x00000100,
        GL_STENCIL_BUFFER_BIT_EMU = 0x00000400,
        GL_COLOR_BUFFER_BIT_EMU = 0x00004000,
        GL_AMBIENT_EMU = 0x1200,
        GL_DIFFUSE_EMU = 0x1201,
        GL_SPECULAR_EMU = 0x1202,
        GL_POSITION_EMU = 0x1203,
        GL_SPOT_DIRECTION_EMU = 0x1204,
        GL_SPOT_EXPONENT_EMU = 0x1205,
        GL_SPOT_CUTOFF_EMU = 0x1206,
        GL_CONSTANT_ATTENUATION_EMU = 0x1207,
        GL_LINEAR_ATTENUATION_EMU = 0x1208,
        GL_QUADRATIC_ATTENUATION_EMU = 0x1209,
        GL_UNSIGNED_BYTE_EMU = 0x1401,
        GL_INT_EMU = 0x1404,
        GL_INVERT_EMU = 0x150A,
        GL_EMISSION_EMU = 0x1600,
        GL_SHININESS_EMU = 0x1601,
        GL_AMBIENT_AND_DIFFUSE_EMU = 0x1602,
        GL_MODELVIEW_EMU = 0x1700,
        GL_PROJECTION_EMU = 0x1701,
        GL_TEXTURE_EMU = 0x1702,
        GL_ALPHA_EMU = 0x1906,
        GL_RGB_EMU = 0x1907,
        GL_RGBA_EMU = 0x1908,
        GL_LUMINANCE_EMU = 0x1909,
        GL_LUMINANCE_ALPHA_EMU = 0x190A,
        GL_FLAT_EMU = 0x1D00,
        GL_SMOOTH_EMU = 0x1D01,
        GL_NEAREST_EMU = 0x2600,
        GL_LINEAR_EMU = 0x2601,
        GL_SRC_COLOR_EMU = 0x0300,
        GL_ONE_MINUS_SRC_COLOR_EMU = 0x0301,
        GL_SRC_ALPHA_EMU = 0x0302,
        GL_ONE_MINUS_SRC_ALPHA_EMU = 0x0303,
        GL_DST_ALPHA_EMU = 0x0304,
        GL_ONE_MINUS_DST_ALPHA_EMU = 0x305,
        GL_DST_COLOR = 0x0306,
        GL_ONE_MINUS_DST_COLOR = 0x0307,
        GL_SRC_ALPHA_SATURATE_EMU = 0x308,
        GL_MODULATE_EMU = 0x2100,
        GL_DECAL_EMU = 0x2101,
        GL_ADD_EMU = 0x0104,
        GL_KEEP_EMU = 0x1E00,
        GL_REPLACE_EMU = 0x1E01,
        GL_INCR_EMU = 0x1E02,
        GL_DECR_EMU = 0x1E03,
        GL_TEX_ENV_MODE_EMU = 0x2200,
        GL_TEX_ENV_COLOR_EMU = 0x2201,
        GL_TEX_ENV_EMU = 0x2300,
        GL_NEAREST_MIPMAP_NEAREST_EMU = 0x2700,
        GL_LINEAR_MIPMAP_NEAREST_EMU = 0x2701,
        GL_NEAREST_MIPMAP_LINEAR_EMU = 0x2702,
        GL_LINEAR_MIPMAP_LINEAR_EMU = 0x2703,
        GL_LIGHT0_EMU = 0x4000,
        GL_LIGHT1_EMU = 0x4001,
        GL_LIGHT2_EMU = 0x4002,
        GL_LIGHT3_EMU = 0x4003,
        GL_LIGHT4_EMU = 0x4004,
        GL_LIGHT5_EMU = 0x4005,
        GL_LIGHT6_EMU = 0x4006,
        GL_LIGHT7_EMU = 0x4007,
        GL_CONSTANT_COLOR_EMU = 0x8001,
        GL_ONE_MINUS_CONSTANT_COLOR_EMU = 0x8002,
        GL_CONSTANT_ALPHA_EMU = 0x8003,
        GL_ONE_MINUS_CONSTANT_ALPHA_EMU = 0x8004,
        GL_BLEND_COLOR_EMU = 0x8005,
        GL_FUNC_ADD_EMU = 0x8006,
        GL_FUNC_SUBTRACT_EMU = 0x800A,
        GL_FUNC_REVERSE_SUBTRACT_EMU = 0x800B,
        GL_BLEND_EQUATION_RGB_EMU = 0x8009,
        GL_BLEND_DST_RGB_EMU = 0x80C8,
        GL_BLEND_SRC_RGB_EMU = 0x80C9,
        GL_BLEND_DST_ALPHA_EMU = 0x80CA,
        GL_BLEND_SRC_ALPHA_EMU = 0x80CB,
        GL_BLEND_EQUATION_ALPHA_EMU = 0x883D,
        GL_UNSIGNED_SHORT_4_4_4_4_EMU = 0x8033,
        GL_UNSIGNED_SHORT_5_5_5_1_EMU = 0x8034,
        GL_UNSIGNED_SHORT_5_6_5_EMU = 0x8363,
        GL_VERTEX_ARRAY_EMU = 0x8074,
        GL_NORMAL_ARRAY_EMU = 0x8075,
        GL_COLOR_ARRAY_EMU = 0x8076,
        GL_TEXTURE_COORD_ARRAY_EMU = 0x8078,
        GL_VERTEX_ARRAY_POINTER_EMU = 0x808E,
        GL_NORMAL_ARRAY_POINTER_EMU = 0x808F,
        GL_COLOR_ARRAY_POINTER_EMU = 0x8090,
        GL_TEXTURE_COORD_ARRAY_POINTER_EMU = 0x8092,
        GL_TEXTURE0_EMU = 0x84C0,
        GL_TEXTURE1_EMU = 0x84C1,
        GL_TEXTURE2_EMU = 0x84C2,
        GL_VERTEX_ATTRIB_ARRAY_ENABLED_EMU = 0x8622,
        GL_VERTEX_ATTRIB_ARRAY_SIZE_EMU = 0x8623,
        GL_VERTEX_ATTRIB_ARRAY_STRIDE_EMU = 0x8624,
        GL_VERTEX_ATTRIB_ARRAY_TYPE_EMU = 0x8625,
        GL_CURRENT_VERTEX_ATTRIB_EMU = 0x8626,
        GL_VERTEX_ATTRIB_ARRAY_POINTER_EMU = 0x8645,
        GL_MAX_VERTEX_ATTRIBS_EMU = 0x8869,
        GL_VERTEX_ATTRIB_ARRAY_NORMALIZED_EMU = 0x886A,
        GL_MAX_TEXTURE_IMAGE_UNITS_EMU = 0x8872,
        GL_ARRAY_BUFFER_EMU = 0x8892,
        GL_ELEMENT_ARRAY_BUFFER_EMU = 0x8893,
        GL_STREAM_DRAW_EMU = 0x88E0,
        GL_STATIC_DRAW_EMU = 0x88E4,
        GL_DYNAMIC_DRAW_EMU = 0x88E8,
        GL_ACTIVE_TEXTURE_EMU = 0x84E0,
        GL_CLIENT_ACTIVE_TEXTURE_EMU = 0x84E1,
        GL_SUBTRACT_EMU = 0x84E7,
        GL_DEPTH_STENCIL_OES_EMU = 0x84F9,
        GL_UNSIGNED_INT_24_8_OES_EMU = 0x84FA,
        GL_TEXTURE_MAX_ANISOTROPHY_EMU = 0x84FE,
        GL_MAX_TEXTURE_MAX_ANISOTROPHY_EMU = 0x84FF,
        GL_TEXTURE_CUBE_MAP_EMU = 0x8513,
        GL_TEXTURE_BINDING_CUBE_MAP_EMU = 0x8514,
        GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU = 0x8515,
        GL_TEXTURE_CUBE_MAP_NEGATIVE_X_EMU = 0x8516,
        GL_TEXTURE_CUBE_MAP_POSITIVE_Y_EMU = 0x8517,
        GL_TEXTURE_CUBE_MAP_NEGATIVE_Y_EMU = 0x8518,
        GL_TEXTURE_CUBE_MAP_POSITIVE_Z_EMU = 0x8519,
        GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_EMU = 0x851A,
        GL_COMBINE_EMU = 0x8570,
        GL_COMBINE_RGB_EMU = 0x8571,
        GL_COMBINE_ALPHA_EMU = 0x8572,
        GL_RGB_SCALE_EMU = 0x8573,
        GL_ADD_SIGNED_EMU = 0x8574,
        GL_INTERPOLATE_EMU = 0x8575,
        GL_CONSTANT_EMU = 0x8576,
        GL_PRIMARY_COLOR_EMU = 0x8577,
        GL_PREVIOUS_EMU = 0x8578,
        GL_OPERAND0_RGB_EMU = 0x8590,
        GL_OPERAND1_RGB_EMU = 0x8591,
        GL_OPERAND2_RGB_EMU = 0x8592,
        GL_OPERAND0_ALPHA_EMU = 0x8598,
        GL_OPERAND1_ALPHA_EMU = 0x8599,
        GL_OPERAND2_ALPHA_EMU = 0x859A,
        GL_ALPHA_SCALE_EMU = 0x0D1C,
        GL_SRC0_RGB_EMU = 0x8580,
        GL_SRC1_RGB_EMU = 0x8581,
        GL_SRC2_RGB_EMU = 0x8582,
        GL_SRC0_ALPHA_EMU = 0x8588,
        GL_SRC1_ALPHA_EMU = 0x8589,
        GL_SRC2_ALPHA_EMU = 0x858A,
        GL_NUM_COMPRESSED_TEXTURE_FORMATS_EMU = 0x86A2,
        GL_COMPRESSED_TEXTURE_FORMATS_EMU = 0x86A3,
        GL_DOT3_RGB_EMU = 0x86AE,
        GL_DOT3_RGBA_EMU = 0x86AF,
        GL_CLIP_PLANE0_EMU = 0x3000,
        GL_CLIP_PLANE1_EMU = 0x3001,
        GL_CLIP_PLANE2_EMU = 0x3002,
        GL_CLIP_PLANE3_EMU = 0x3003,
        GL_CLIP_PLANE4_EMU = 0x3004,
        GL_CLIP_PLANE5_EMU = 0x3005,
        GL_TEXTURE_MAG_FILTER_EMU = 0x2800,
        GL_TEXTURE_MIN_FILTER_EMU = 0x2801,
        GL_TEXTURE_WRAP_S_EMU = 0x2802,
        GL_TEXTURE_WRAP_T_EMU = 0x2803,
        GL_POINT_SIZE_EMU = 0x0B11,
        GL_POINT_SPRITE_OES = 0x8861,
        GL_COORD_REPLACE_OES = 0x8862,
        GL_POINT_SIZE_ARRAY_OES = 0x8B9C,
        GL_POINT_SIZE_ARRAY_TYPE_OES = 0x898A,
        GL_POINT_SIZE_ARRAY_STRIDE_OES = 0x898B,
        GL_POINT_SIZE_ARRAY_POINTER_OES = 0x898C,
        GL_POINT_SIZE_ARRAY_BUFFER_BINDING_OES = 0x8B9F,
        GL_POINT_SIZE_MIN_EMU = 0x8126,
        GL_POINT_SIZE_MAX_EMU = 0x8127,
        GL_POINT_FADE_THRESHOLD_SIZE_EMU = 0x8128,
        GL_POINT_DISTANCE_ATTENUATION_EMU = 0x8129,
        GL_ALIASED_POINT_SIZE_RANGE_EMU = 0x846D,
        GL_GENERATE_MIPMAP_EMU = 0x8191,
        GL_REPEAT_EMU = 0x2901,
        GL_CLAMP_TO_EDGE_EMU = 0x812F,
        GL_MIRRORED_REPEAT_EMU = 0x8370,
        GL_DEPTH_COMPONENT_EMU = 0x1902,
        GL_DEPTH_COMPONENT16_EMU = 0x81A5,
        GL_DEPTH_COMPONENT24_OES = 0x81A6,
        GL_BYTE_EMU = 0x1400,
        GL_SHORT_EMU = 0x1402,
        GL_UNSIGNED_SHORT_EMU = 0x1403,
        GL_FLOAT_EMU = 0x1406,
        GL_FIXED_EMU = 0x140C,
        GL_MATRIX_PALETTE_OES = 0x8840,
        GL_MAX_PALETTE_MATRICES_OES = 0x8842,
        GL_MATRIX_INDEX_ARRAY_OES = 0x8844,
        GL_MATRIX_INDEX_ARRAY_SIZE_OES = 0x8846,
        GL_MATRIX_INDEX_ARRAY_TYPE_OES = 0x8847,
        GL_MATRIX_INDEX_ARRAY_STRIDE_OES = 0x8848,
        GL_DEPTH24_STENCIL8_OES = 0x88F0,
        GL_WEIGHT_ARRAY_TYPE_OES = 0x86A9,
        GL_WEIGHT_ARRAY_STRIDE_OES = 0x86AA,
        GL_WEIGHT_ARRAY_SIZE_OES = 0x86AB,
        GL_WEIGHT_ARRAY_OES = 0x86AD,
        GL_MAX_VERTEX_UNIT_OES = 0x86A4,
        GL_CURRENT_PALETTE_MATRIX_OES = 0x8843,
        GL_ARRAY_BUFFER_BINDING_EMU = 0x8894,
        GL_ELEMENT_ARRAY_BUFFER_BINDING_EMU = 0x8895,
        GL_VERTEX_ARRAY_BUFFER_BINDING_EMU = 0x8896,
        GL_NORMAL_ARRAY_BUFFER_BINDING_EMU = 0x8897,
        GL_COLOR_ARRAY_BUFFER_BINDING_EMU = 0x8898,
        GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING_EMU = 0x889A,
        GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING_EMU = 0x889F,
        GL_MAX_LIGHTS_EMU = 0x0D31,
        GL_MAX_CLIP_PLANES_EMU = 0x0D32,
        GL_MAX_TEXTURE_SIZE_EMU = 0x0D33,
        GL_MAX_MODELVIEW_STACK_DEPTH_EMU = 0x0D36,
        GL_MAX_PROJECTION_STACK_DEPTH_EMU = 0x0D38,
        GL_MAX_TEXTURE_STACK_DEPTH_EMU = 0x0D39,
        GL_MAX_VIEWPORT_DIMS_EMU = 0x0D3A,
        GL_MAX_TEXTURE_UNITS_EMU = 0x84E2,
        GL_BLEND_DST_EMU = 0x0BE0,
        GL_BLEND_SRC_EMU = 0x0BE1,
        GL_TEXTURE_BINDING_2D_EMU = 0x8069,
        GL_VERTEX_ARRAY_SIZE_EMU = 0x807A,
        GL_VERTEX_ARRAY_TYPE_EMU = 0x807B,
        GL_VERTEX_ARRAY_STRIDE_EMU = 0x807C,
        GL_NORMAL_ARRAY_TYPE_EMU = 0x807E,
        GL_NORMAL_ARRAY_STRIDE_EMU = 0x807F,
        GL_COLOR_ARRAY_SIZE_EMU = 0x8081,
        GL_COLOR_ARRAY_TYPE_EMU = 0x8082,
        GL_COLOR_ARRAY_STRIDE_EMU = 0x8083,
        GL_TEXTURE_COORD_ARRAY_SIZE_EMU = 0x8088,
        GL_TEXTURE_COORD_ARRAY_TYPE_EMU = 0x8089,
        GL_TEXTURE_COORD_ARRAY_STRIDE_EMU = 0x808A,
        GL_BGRA_EXT_EMU = 0x80E1,
        GL_COLOR_CLEAR_VALUE_EMU = 0x0C22,
        GL_COLOR_WRITEMASK_EMU = 0x0C23,
        GL_SMOOTH_LINE_WIDTH_RANGE_EMU = 0x0B22,
        GL_CULL_FACE_MODE_EMU = 0x0B45,
        GL_CURRENT_COLOR_EMU = 0x0B00,
        GL_CURRENT_NORMAL_EMU = 0x0B02,
        GL_CURRENT_TEXTURE_COORDS_EMU = 0x0B03,
        GL_DEPTH_WRITEMASK_EMU = 0x0B72,
        GL_DEPTH_RANGE_EMU = 0x0B70,
        GL_DEPTH_FUNC_EMU = 0x0B74,
        GL_FRONT_FACE_EMU = 0x0B46,
        GL_SHADE_MODEL_EMU = 0x0B54,
        GL_SCISSOR_BOX_EMU = 0x0C10,
        GL_POLYGON_OFFSET_FACTOR_EMU = 0x8038,
        GL_POLYGON_OFFSET_UNITS_EMU = 0x2A00,
        GL_DEPTH_CLEAR_EMU = 0x0B73,
        GL_MATRIX_MODE_EMU = 0x0BA0,
        GL_VIEWPORT_EMU = 0x0BA2,
        GL_MODELVIEW_STACK_DEPTH_EMU = 0x0BA3,
        GL_PROJECTION_STACK_DEPTH_EMU = 0xBA4,
        GL_TEXTURE_STACK_DEPTH_EMU = 0xBA5,
        GL_MODELVIEW_MATRIX_EMU = 0xBA6,
        GL_PROJECTION_MATRIX_EMU = 0xBA7,
        GL_TEXTURE_MATRIX_EMU = 0xBA8,
        GL_VENDOR = 0x1F00,
        GL_RENDERER = 0x1F01,
        GL_VERSION = 0x1F02,
        GL_EXTENSIONS = 0x1F03,
        GL_FRAGMENT_SHADER_EMU = 0x8B30,
        GL_VERTEX_SHADER_EMU = 0x8B31,
        GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS_EMU = 0x8B4C,
        GL_MAX_VERTEX_UNIFORM_VECTORS_EMU = 0x8DFB,
        GL_MAX_VARYING_VECTORS_EMU = 0x8DFC,
        GL_MAX_FRAGMENT_UNIFORM_VECTORS_EMU = 0x8DFD,
        GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS_EMU = 0x8B4D,
        GL_SHADER_TYPE_EMU = 0x8B4F,
        GL_FLOAT_VEC2_EMU = 0x8B50,
        GL_FLOAT_VEC3_EMU = 0x8B51,
        GL_FLOAT_VEC4_EMU = 0x8B52,
        GL_INT_VEC2_EMU = 0x8B53,
        GL_INT_VEC3_EMU = 0x8B54,
        GL_INT_VEC4_EMU = 0x8B55,
        GL_BOOL_EMU = 0x8B56,
        GL_BOOL_VEC2_EMU = 0x8B57,
        GL_BOOL_VEC3_EMU = 0x8B58,
        GL_BOOL_VEC4_EMU = 0x8B59,
        GL_FLOAT_MAT2_EMU = 0x8B5A,
        GL_FLOAT_MAT3_EMU = 0x8B5B,
        GL_FLOAT_MAT4_EMU = 0x8B5C,
        GL_SAMPLER_2D_EMU = 0x8B5E,
        GL_SAMPLER_CUBE_EMU = 0x8B60,
        GL_DELETE_STATUS_EMU = 0x8B80,
        GL_COMPILE_STATUS_EMU = 0x8B81,
        GL_LINK_STATUS_EMU = 0x8B82,
        GL_VALIDATE_STATUS_EMU = 0x8B83,
        GL_INFO_LOG_LENGTH_EMU = 0x8B84,
        GL_ATTACHED_SHADERS_EMU = 0x8B85,
        GL_ACTIVE_UNIFORMS_EMU = 0x8B86,
        GL_ACTIVE_UNIFORM_MAX_LENGTH_EMU = 0x8B87,
        GL_ACTIVE_ATTRIBUTES_EMU = 0x8B89,
        GL_ACTIVE_ATTRIBUTE_MAX_LENGTH_EMU = 0x8B8A,
        GL_SHADING_LANGUAGE_VERSION_EMU = 0x8B8C,
        GL_CURRENT_PROGRAM_EMU = 0x8B8D,
        GL_SHADER_SOURCE_LENGTH_EMU = 0x8B88,
        GL_PALETTE4_RGB8_OES_EMU = 0x8B90,
        GL_PALETTE4_RGBA8_OES_EMU = 0x8B91,
        GL_PALETTE4_R5_G6_B5_OES_EMU = 0x8B92,
        GL_PALETTE4_RGBA4_OES_EMU = 0x8B93,
        GL_PALETTE4_RGB5_A1_OES_EMU = 0x8B94,
        GL_PALETTE8_RGB8_OES_EMU = 0x8B95,
        GL_PALETTE8_RGBA8_OES_EMU = 0x8B96,
        GL_PALETTE8_R5_G6_B5_OES_EMU = 0x8B97,
        GL_PALETTE8_RGBA4_OES_EMU = 0x8B98,
        GL_PALETTE8_RGB5_A1_OES_EMU = 0x8B99,
        GL_IMPLEMENTATION_COLOR_READ_TYPE_EMU = 0x8B9A,
        GL_IMPLEMENTATION_COLOR_READ_FORMAT_EMU = 0x8B9B,
        GL_COMPRESSED_RGB_PVRTC_4BPPV1_EMU = 0x8C00,
        GL_COMPRESSED_RGB_PVRTC_2BPPV1_EMU = 0x8C01,
        GL_COMPRESSED_RGBA_PVRTC_4BPPV1_EMU = 0x8C02,
        GL_COMPRESSED_RGBA_PVRTC_2BPPV1_EMU = 0x8C03,
        GL_FRAMEBUFFER_BINDING_EMU = 0x8CA6,
        GL_RENDERBUFFER_BINDING_EMU = 0x8CA7,
        GL_FRAMEBUFFER_COMPLETE_EMU = 0x8CD5,
        GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EMU = 0x8CD6,
        GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EMU = 0x8CD7,
        GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS_EMU = 0x8CD9,
        GL_FRAMEBUFFER_UNSUPPORTED_EMU = 0x8CDD,
        GL_COLOR_ATTACHMENT0_EMU = 0x8CE0,
        GL_DEPTH_ATTACHMENT_EMU = 0x8D00,
        GL_STENCIL_ATTACHMENT_EMU = 0x8D20,
        GL_FRAMEBUFFER_EMU = 0x8D40,
        GL_RENDERBUFFER_EMU = 0x8D41,
        GL_STENCIL_INDEX8_EMU = 0x8D48,
        GL_RGB565_EMU = 0x8D62,
        GL_ETC1_RGB8_OES_EMU = 0x8D64,
        GL_NUM_SHADER_BINARY_FORMATS_EMU = 0x8DF9,
        GL_UNPACK_ALIGNMENT_EMU = 0x0CF5,
        GL_PACK_ALIGNMENT_EMU = 0x0D05,
        GL_SUBPIXEL_BITS_EMU = 0x0D50,
        GL_RED_BITS_EMU = 0x0D52,
        GL_GREEN_BITS_EMU = 0x0D53,
        GL_BLUE_BITS_EMU = 0x0D54,
        GL_ALPHA_BITS_EMU = 0x0D55,
        GL_DEPTH_BITS_EMU = 0x0D56,
        GL_STENCIL_BITS_EMU = 0x0D57,
        GL_MAXIMUM_MODELVIEW_MATRIX_STACK_SIZE = 16,
        GL_MAXIMUM_PROJECTION_MATRIX_STACK_SIZE = 2,
        GL_MAXIMUM_TEXTURE_MATRIX_STACK_SIZE = 2
    };

    static constexpr const char *EGL_STATIC_STRING_VENDOR = "EKA2L1";
    static constexpr const char *EGL_STATIC_STRING_VERSION = "1.4";
    static constexpr const char *EGL_STATIC_STRING_EXTENSION = "EGL_KHR_create_context EGL_NOK_resource_profiling2";
    static constexpr const char *EGL_STATIC_STRING_CLIENT_APIS = "OpenGL_ES OpenVG";
    static constexpr std::uint32_t EGL_TSURFACEID_NOK_EMU = 0x30D3;
    static constexpr std::uint32_t EGL_ENDPOINT_TYPE_CONSUMER_NOK_EMU = 0x30D5;
    static constexpr std::int32_t EGL_ENDPOINT_READY_NOK_EMU = 0x30D6;
    static constexpr std::int32_t EGL_DELAY_NOK_EMU = 0x30D7;
    static constexpr std::uint32_t EGL_PROF_QUERY_GLOBAL_BIT_NOK_EMU = 0x0001;
    static constexpr std::uint32_t EGL_PROF_QUERY_MEMORY_USAGE_BIT_NOK_EMU = 0x0002;
    static constexpr std::int32_t EGL_PROF_TOTAL_MEMORY_NOK_EMU = 0x3070;
    static constexpr std::int32_t EGL_PROF_USED_MEMORY_NOK_EMU = 0x3071;
    static constexpr std::uint32_t MAX_EGL_FB_WIDTH = 2048;
    static constexpr std::uint32_t MAX_EGL_FB_HEIGHT = 2048;

    using egl_display = std::uint32_t;
    using egl_boolean = std::uint32_t;
    using gl_fixed = std::int32_t;

    struct egl_config {
        enum surface_type {
            EGL_SURFACE_TYPE_WINDOW = 0,
            EGL_SURFACE_TYPE_PBUFFER = 1
        };

        enum target_context_version {
            EGL_TARGET_CONTEXT_ES11 = 0,
            EGL_TARGET_CONTEXT_ES2 = 1,
            EGL_TARGET_CONTEXT_VG = 2
        };

        std::uint32_t config_;

        explicit egl_config(const std::uint32_t config)
            : config_(config) {
        }

        void set_buffer_size(const std::uint8_t buffer_size);

        std::uint8_t buffer_size() const;
        std::uint8_t red_bits() const;
        std::uint8_t green_bits() const;
        std::uint8_t blue_bits() const;
        std::uint8_t alpha_bits() const;
        std::uint8_t depth_bits() const { return (config_ & 0x20) ? 16 : 24; }
        std::uint8_t stencil_bits() const { return (config_ & 0x20) ? 0 : 8; }

        target_context_version get_target_context_version();
        void set_target_context_version(const target_context_version ver);
    };

    enum egl_context_type {
        EGL_GLES1_CONTEXT,
        EGL_GLES2_CONTEXT,
        EGL_VG_CONTEXT
    };

    using egl_context_handle = std::uint32_t;
    using egl_surface_handle = std::uint32_t;

    struct egl_context;

    // Never reused, unlike the address of a context or a surface
    std::uint64_t next_egl_object_id();

    struct egl_surface : public epoc::canvas_observer {
        const std::uint64_t unique_id_ = next_egl_object_id();

        drivers::handle handle_;
        std::shared_ptr<epoc::window_surface> presented_;
        egl_config config_;

        epoc::screen *backed_screen_;
        epoc::canvas_base *backed_window_;

        eka2l1::vec2 dimension_;
        kernel::uid associated_thread_uid_;
        bool dead_pending_;

        float current_scale_;
        egl_context *bounded_context_;
        bool is_pbuffer_ = false;
        bool wait_for_vsync_ = true;
        address standalone_window_ = 0;
        std::uint32_t texture_format_ = EGL_NO_TEXTURE_EMU;
        std::shared_ptr<std::function<void()>> pixmap_readback_;
        std::function<void()> pixmap_upload_;
        // Client buffer whose storage handle_ belongs to; the surface keeps it alive but never frees handle_.
        std::shared_ptr<void> client_buffer_;

        explicit egl_surface(epoc::canvas_base *backed_window, epoc::screen *screen, eka2l1::vec2 dim,
            drivers::handle h, egl_config config);
        ~egl_surface();

        void set_swap_interval(std::int32_t interval) {
            wait_for_vsync_ = interval > 0;
        }

        void release_bitmap(drivers::graphics_command_builder &builder);
        void scale_and_bind(egl_context *context, drivers::graphics_driver *drv);
        void scale(egl_context *context, drivers::graphics_driver *drv);
        void on_window_size_changed(epoc::canvas_interface *obj) override;
        void on_window_destroyed(epoc::canvas_interface *obj) override;

        void snapshot_state(kernel::state_archive &ar);
    };

    struct egl_controller;

    struct egl_texture_slot {
        drivers::handle *handle_;
        drivers::object_copy::kind kind_ = drivers::object_copy::kind_texture;
    };

    struct egl_context {
        const std::uint64_t unique_id_ = next_egl_object_id();

        drivers::graphics_command_builder cmd_builder_;

        egl_surface *read_surface_;
        egl_surface *draw_surface_;

        egl_surface_handle read_surface_handle_;
        egl_surface_handle draw_surface_handle_;

        kernel::uid associated_thread_uid_;
        egl_context_handle my_id_;

        bool dead_pending_;

        explicit egl_context();
        virtual ~egl_context() = default;

        virtual void destroy(drivers::graphics_driver *driver, drivers::graphics_command_builder &builder);
        virtual void flush_to_driver(egl_controller &controller, drivers::graphics_driver *driver, const bool is_frame_swap_flush = false) = 0;
        virtual egl_context_type context_type() const = 0;
        virtual void init_context_state() = 0;
        virtual void on_surface_changed(drivers::graphics_driver *driver, egl_surface *prev_read, egl_surface *prev_draw) {}

        // The current draw surface was reallocated at a new size (window resize or display rescale).
        virtual void on_draw_surface_resized(drivers::graphics_driver *driver) {}
        virtual void on_being_set_current() {}
        virtual void snapshot_state(kernel::state_archive &ar);

        // Textures only this context knows of. Loading the state gives the saved ones in the saved order, first.
        virtual std::vector<egl_texture_slot> snapshot_textures() { return {}; }
        virtual void on_restored(egl_controller &controller, drivers::graphics_driver *driver) { init_context_state(); }
    };

    // An EGLImage taken from an endpoint: a snapshot of the source surface, bottom-up like
    // every EGL surface and VGImage.
    struct egl_image {
        drivers::graphics_driver *driver_ = nullptr;
        drivers::handle bitmap_ = 0;
        eka2l1::vec2 size_;

        ~egl_image();
    };

    struct egl_endpoint {
        std::shared_ptr<epoc::window_surface> surface_;
        std::uint64_t acquired_revision_ = 0;
        std::int32_t delay_ = 0;
        bool streaming_ = false;
        epoc::notify_info notify_;
    };

    using egl_context_instance = std::unique_ptr<egl_context>;
    using egl_surface_instance = std::unique_ptr<egl_surface>;
    class egl_snapshot;

    struct egl_controller {
    private:
        std::vector<std::uint64_t> snapshot_shape() const;
        bool apply_snapshot(egl_snapshot &snapshot);

        common::identity_container<egl_context_instance> contexts_;
        common::identity_container<egl_surface_instance> dsurfaces_;

        std::map<kernel::uid, egl_context *> active_context_;
        std::map<kernel::uid, std::uint32_t> error_map_;
        std::map<kernel::uid, std::uint32_t> egl_error_map_;

        std::map<std::uint32_t, std::unique_ptr<egl_endpoint>> endpoints_;
        std::map<std::uint32_t, std::shared_ptr<egl_image>> images_;
        std::uint32_t next_endpoint_handle_ = 1;
        std::uint32_t next_image_handle_ = 1;

        gles1_shaderman es1_shaderman_;
        gnuVG::ShaderMan vg_shaderman_;

        drivers::graphics_driver *driver_;

    public:
        explicit egl_controller(drivers::graphics_driver *driver);
        ~egl_controller();

        void set_graphics_driver(drivers::graphics_driver *driver);
        void shutdown();

        gles1_shaderman &get_es1_shaderman() {
            return es1_shaderman_;
        }

        gnuVG::ShaderMan &get_vg_shaderman() {
            return vg_shaderman_;
        }

        std::uint32_t add_managed_surface(egl_surface_instance &inst);
        void destroy_managed_surface(const std::uint32_t handle);
        void remove_managed_surface_from_management(const egl_surface *surface);

        egl_surface *get_managed_surface(const std::uint32_t managed_handle);

        std::uint32_t add_endpoint(std::unique_ptr<egl_endpoint> endpoint);
        egl_endpoint *get_endpoint(const std::uint32_t handle);
        void remove_endpoint(const std::uint32_t handle);
        void notify_endpoints(const epoc::window_surface *surface, kernel_system *kern);

        std::uint32_t add_image(std::shared_ptr<egl_image> image);
        std::shared_ptr<egl_image> get_image(const std::uint32_t handle);
        bool remove_image(const std::uint32_t handle);

        bool make_current(kernel::uid thread_id, const egl_context_handle handle);
        void clear_current(kernel::uid thread_id);

        egl_context_handle add_context(egl_context_instance &instance);
        void remove_context(const egl_context_handle handle);

        egl_context *current_context(kernel::uid thread_id);
        void wait_gl(kernel::uid thread_id);
        egl_context *get_context(const egl_context_handle handle);

        void push_error(kernel::uid thread_id, const std::uint32_t error);
        std::uint32_t pop_error(kernel::uid thread_id);

        void push_error(egl_context *context, const std::uint32_t error);
        std::uint32_t pop_error(egl_context *context);

        void push_egl_error(kernel::uid thread_id, const std::uint32_t error);
        std::uint32_t pop_egl_error(kernel::uid thread_id);

        // Null when a living thread uses a client API whose state can't be captured.
        std::shared_ptr<egl_snapshot> capture_snapshot();
        bool can_restore(const egl_snapshot &snapshot) const;
        bool restore_snapshot(egl_snapshot &snapshot);
    };
}
