#pragma once
#include <vitaGL.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void *(*GLADloadproc)(const char *name);
typedef void (*GLADpostcallback)(const char *name, void *funcptr, int len_args, ...);
static inline int gladLoadGL(void) { return 1; }
static inline int gladLoadGLLoader(GLADloadproc load) { (void)load; return 1; }
static inline int gladLoadGLES2Loader(GLADloadproc load) { (void)load; return 1; }
static inline void glad_set_post_callback(GLADpostcallback cb) { (void)cb; }

#define glad_glGetError glGetError
#define glad_glLineWidth glLineWidth

struct gladGLversionStruct {
    int major;
    int minor;
};
static const struct gladGLversionStruct GLVersion = { 2, 0 };

/* Standard Khronos GL / GLES3 enums missing from vitaGL.h */
#ifndef GL_COPY_READ_BUFFER
#define GL_COPY_READ_BUFFER 0x8F36
#endif
#ifndef GL_COPY_WRITE_BUFFER
#define GL_COPY_WRITE_BUFFER 0x8F37
#endif
#ifndef GL_UNSIGNED_INT_24_8
#define GL_UNSIGNED_INT_24_8 0x84FA
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_RGB565
#define GL_RGB565 0x8D62
#endif
#ifndef GL_DEPTH_STENCIL
#define GL_DEPTH_STENCIL 0x84F9
#endif
#ifndef GL_COMPRESSED_RGB8_ETC2
#define GL_COMPRESSED_RGB8_ETC2 0x9274
#endif
#ifndef GL_IMPLEMENTATION_COLOR_READ_TYPE
#define GL_IMPLEMENTATION_COLOR_READ_TYPE 0x8B9A
#endif
#ifndef GL_IMPLEMENTATION_COLOR_READ_FORMAT
#define GL_IMPLEMENTATION_COLOR_READ_FORMAT 0x8B9B
#endif
#ifndef GL_SAMPLE_ALPHA_TO_ONE
#define GL_SAMPLE_ALPHA_TO_ONE 0x809F
#endif
#ifndef GL_SAMPLE_ALPHA_TO_COVERAGE
#define GL_SAMPLE_ALPHA_TO_COVERAGE 0x809E
#endif
#ifndef GL_SAMPLE_COVERAGE
#define GL_SAMPLE_COVERAGE 0x80A0
#endif
#ifndef GL_LINE_SMOOTH
#define GL_LINE_SMOOTH 0x0B20
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif
#ifndef GL_DITHER
#define GL_DITHER 0x0BD0
#endif
#ifndef GL_CONSTANT_COLOR
#define GL_CONSTANT_COLOR 0x8001
#endif
#ifndef GL_ONE_MINUS_CONSTANT_COLOR
#define GL_ONE_MINUS_CONSTANT_COLOR 0x8002
#endif
#ifndef GL_CONSTANT_ALPHA
#define GL_CONSTANT_ALPHA 0x8003
#endif
#ifndef GL_ONE_MINUS_CONSTANT_ALPHA
#define GL_ONE_MINUS_CONSTANT_ALPHA 0x8004
#endif
#ifndef GL_ALIASED_POINT_SIZE_RANGE
#define GL_ALIASED_POINT_SIZE_RANGE 0x846D
#endif
#ifndef GL_ALIASED_LINE_WIDTH_RANGE
#define GL_ALIASED_LINE_WIDTH_RANGE 0x846E
#endif
#ifndef GL_PACK_ROW_LENGTH
#define GL_PACK_ROW_LENGTH 0x0D02
#endif
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_GEOMETRY_SHADER
#define GL_GEOMETRY_SHADER 0x8DD9
#endif
#ifndef GL_BOOL
#define GL_BOOL 0x8B56
#endif
#ifndef GL_BOOL_VEC2
#define GL_BOOL_VEC2 0x8B57
#endif
#ifndef GL_BOOL_VEC3
#define GL_BOOL_VEC3 0x8B58
#endif
#ifndef GL_BOOL_VEC4
#define GL_BOOL_VEC4 0x8B59
#endif
#ifndef GL_SAMPLER_1D
#define GL_SAMPLER_1D 0x8B5D
#endif
#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_TEXTURE_BASE_LEVEL
#define GL_TEXTURE_BASE_LEVEL 0x813C
#endif
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
#ifndef GL_TEXTURE_SWIZZLE_R
#define GL_TEXTURE_SWIZZLE_R 0x8E42
#endif
#ifndef GL_TEXTURE_SWIZZLE_G
#define GL_TEXTURE_SWIZZLE_G 0x8E43
#endif
#ifndef GL_TEXTURE_SWIZZLE_B
#define GL_TEXTURE_SWIZZLE_B 0x8E44
#endif
#ifndef GL_TEXTURE_SWIZZLE_A
#define GL_TEXTURE_SWIZZLE_A 0x8E45
#endif
#ifndef GL_TEXTURE_BINDING_1D
#define GL_TEXTURE_BINDING_1D 0x8068
#endif
#ifndef GL_TEXTURE_BINDING_3D
#define GL_TEXTURE_BINDING_3D 0x806A
#endif

/* Stub functions for GL3 / ES3 entry points not exposed by vitaGL */
static inline void glCopyBufferSubData(GLenum rt, GLenum wt, GLintptr ro, GLintptr wo, GLsizeiptr sz) {
    (void)rt; (void)wt; (void)ro; (void)wo; (void)sz;
}
static inline void glDrawBuffer(GLenum buf) { (void)buf; }
static inline void glDrawBuffers(GLsizei n, const GLenum *bufs) { (void)n; (void)bufs; }
static inline void glUniform1ui(GLint loc, GLuint v0) { glUniform1i(loc, (GLint)v0); }
static inline void glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { (void)r; (void)g; (void)b; (void)a; }
static inline void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params) { (void)target; (void)pname; if (params) *params = 0.0f; }
static inline void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params) {
    (void)target; (void)pname; if (params) *params = 0;
}
static inline void glCompressedTexImage1D(GLenum t, GLint lvl, GLenum ifmt, GLsizei w, GLint b, GLsizei isz, const void *d) {
    (void)t; (void)lvl; (void)ifmt; (void)w; (void)b; (void)isz; (void)d;
}
static inline void glCompressedTexImage3D(GLenum t, GLint lvl, GLenum ifmt, GLsizei w, GLsizei h, GLsizei dep, GLint b, GLsizei isz, const void *d) {
    (void)t; (void)lvl; (void)ifmt; (void)w; (void)h; (void)dep; (void)b; (void)isz; (void)d;
}
static inline void glCompressedTexSubImage1D(GLenum t, GLint lvl, GLint x, GLsizei w, GLenum fmt, GLsizei isz, const void *d) {
    (void)t; (void)lvl; (void)x; (void)w; (void)fmt; (void)isz; (void)d;
}
static inline void glCompressedTexSubImage2D(GLenum t, GLint lvl, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLsizei isz, const void *d) {
    (void)t; (void)lvl; (void)x; (void)y; (void)w; (void)h; (void)fmt; (void)isz; (void)d;
}
static inline void glCompressedTexSubImage3D(GLenum t, GLint lvl, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei dep, GLenum fmt, GLsizei isz, const void *d) {
    (void)t; (void)lvl; (void)x; (void)y; (void)z; (void)w; (void)h; (void)dep; (void)fmt; (void)isz; (void)d;
}
static inline void glTexImage3D(GLenum t, GLint lvl, GLint ifmt, GLsizei w, GLsizei h, GLsizei dep, GLint b, GLenum fmt, GLenum type, const void *d) {
    (void)t; (void)lvl; (void)ifmt; (void)w; (void)h; (void)dep; (void)b; (void)fmt; (void)type; (void)d;
}
static inline void glTexSubImage3D(GLenum t, GLint lvl, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei dep, GLenum fmt, GLenum type, const void *d) {
    (void)t; (void)lvl; (void)x; (void)y; (void)z; (void)w; (void)h; (void)dep; (void)fmt; (void)type; (void)d;
}

#ifdef __cplusplus
}
#endif
