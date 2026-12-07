/* ============================================================
 *  hxu_gl.h -- the slice of OpenGL ES 2.0 hxui uses, declared here so
 *  nothing needs GL headers. Functions are loaded at run time into
 *  hxu_gl (gfx_gles2.c). The values are the Khronos registry's.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_GL_H
#define HXU_GL_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define HXU_GLAPI __stdcall
#else
#define HXU_GLAPI
#endif

typedef unsigned int  GLenum, GLuint, GLbitfield;
typedef int           GLint, GLsizei;
typedef unsigned char GLboolean, GLubyte;
typedef float         GLfloat;
typedef char          GLchar;
typedef ptrdiff_t     GLsizeiptr, GLintptr;

#define GL_FALSE                 0
#define GL_TRUE                  1
#define GL_TRIANGLES             0x0004
#define GL_ONE                   1
#define GL_ONE_MINUS_SRC_ALPHA   0x0303
#define GL_CULL_FACE             0x0B44
#define GL_DEPTH_TEST            0x0B71
#define GL_BLEND                 0x0BE2
#define GL_SCISSOR_TEST          0x0C11
#define GL_UNPACK_ALIGNMENT      0x0CF5
#define GL_PACK_ALIGNMENT        0x0D05
#define GL_TEXTURE_2D            0x0DE1
#define GL_UNSIGNED_BYTE         0x1401
#define GL_UNSIGNED_SHORT        0x1403
#define GL_FLOAT                 0x1406
#define GL_ALPHA                 0x1906
#define GL_RGBA                  0x1908
#define GL_VENDOR                0x1F00
#define GL_RENDERER              0x1F01
#define GL_VERSION               0x1F02
#define GL_LINEAR                0x2601
#define GL_TEXTURE_MAG_FILTER    0x2800
#define GL_TEXTURE_MIN_FILTER    0x2801
#define GL_TEXTURE_WRAP_S        0x2802
#define GL_TEXTURE_WRAP_T        0x2803
#define GL_COLOR_BUFFER_BIT      0x4000
#define GL_CLAMP_TO_EDGE         0x812F
#define GL_TEXTURE0              0x84C0
#define GL_ARRAY_BUFFER          0x8892
#define GL_ELEMENT_ARRAY_BUFFER  0x8893
#define GL_STREAM_DRAW           0x88E0
#define GL_STATIC_DRAW           0x88E4
#define GL_FRAGMENT_SHADER       0x8B30
#define GL_VERTEX_SHADER         0x8B31
#define GL_COMPILE_STATUS        0x8B81
#define GL_LINK_STATUS           0x8B82
#define GL_FRAMEBUFFER_COMPLETE  0x8CD5
#define GL_COLOR_ATTACHMENT0     0x8CE0
#define GL_FRAMEBUFFER           0x8D40
#define GL_FRONT                 0x0404
#define GL_BACK                  0x0405
#define GL_ALWAYS                0x0207
#define GL_EQUAL                 0x0202
#define GL_NOTEQUAL              0x0205
#define GL_KEEP                  0x1E00
#define GL_ZERO                  0
#define GL_INCR                  0x1E02
#define GL_INVERT                0x150A
#define GL_INCR_WRAP             0x8507
#define GL_DECR_WRAP             0x8508
#define GL_STENCIL_TEST          0x0B90
#define GL_STENCIL_BITS          0x0D57
#define GL_STENCIL_BUFFER_BIT    0x0400
#define GL_RENDERBUFFER          0x8D41
#define GL_STENCIL_INDEX8        0x8D48
#define GL_DEPTH24_STENCIL8      0x88F0
#define GL_STENCIL_ATTACHMENT    0x8D20
#define GL_DEPTH_ATTACHMENT      0x8D00

#define HXU_GL_FUNCS(X) \
    X(void,   ActiveTexture, (GLenum)) \
    X(void,   AttachShader, (GLuint, GLuint)) \
    X(void,   BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void,   BindBuffer, (GLenum, GLuint)) \
    X(void,   BindFramebuffer, (GLenum, GLuint)) \
    X(void,   BindTexture, (GLenum, GLuint)) \
    X(void,   BlendFunc, (GLenum, GLenum)) \
    X(void,   BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void,   BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void,   Clear, (GLbitfield)) \
    X(void,   ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void,   ClearStencil, (GLint)) \
    X(void,   ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void,   CompileShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void,   DeleteBuffers, (GLsizei, const GLuint *)) \
    X(void,   DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void,   DeleteProgram, (GLuint)) \
    X(void,   DeleteRenderbuffers, (GLsizei, const GLuint *)) \
    X(void,   DeleteShader, (GLuint)) \
    X(void,   DeleteTextures, (GLsizei, const GLuint *)) \
    X(void,   Disable, (GLenum)) \
    X(void,   DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void,   DrawElements, (GLenum, GLsizei, GLenum, const void *)) \
    X(void,   Enable, (GLenum)) \
    X(void,   EnableVertexAttribArray, (GLuint)) \
    X(void,   FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(void,   FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void,   GenBuffers, (GLsizei, GLuint *)) \
    X(void,   GenFramebuffers, (GLsizei, GLuint *)) \
    X(void,   GenRenderbuffers, (GLsizei, GLuint *)) \
    X(void,   GenTextures, (GLsizei, GLuint *)) \
    X(void,   GetIntegerv, (GLenum, GLint *)) \
    X(void,   GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void,   GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void,   GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void,   GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(GLint,  GetUniformLocation, (GLuint, const GLchar *)) \
    X(void,   LinkProgram, (GLuint)) \
    X(void,   PixelStorei, (GLenum, GLint)) \
    X(void,   BindRenderbuffer, (GLenum, GLuint)) \
    X(void,   RenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void,   ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(void,   Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void,   ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void,   StencilFunc, (GLenum, GLint, GLuint)) \
    X(void,   StencilMask, (GLuint)) \
    X(void,   StencilOp, (GLenum, GLenum, GLenum)) \
    X(void,   StencilOpSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void,   TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void,   TexParameteri, (GLenum, GLenum, GLint)) \
    X(void,   TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void,   Uniform1f, (GLint, GLfloat)) \
    X(void,   Uniform1i, (GLint, GLint)) \
    X(void,   Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void,   Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void,   UseProgram, (GLuint)) \
    X(void,   VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void,   Viewport, (GLint, GLint, GLsizei, GLsizei))

/* the renderer: a platform with a current GLES2 context calls init with a
 * function loader, then sets ui->gfx = &hxu_gles2 */
struct hxu;
int  hxu_gles2_init(struct hxu *ui, void *(*getproc)(const char *name));
void hxu_gles2_done(struct hxu *ui);
const char *hxu_gles2_renderer(struct hxu *ui);
/* draw frames into a texture instead of the window, for a platform that reads
   them back (Windows' layered windows); gfx->read then gives the frame */
void hxu_gles2_offscreen(struct hxu *ui, int on);
extern const struct hxu_gfx hxu_gles2;

#endif
