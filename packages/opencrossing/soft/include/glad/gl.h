/* The GL names the port calls, served by the software renderer (softgl.c).
 * Found ahead of lib/glad on the include path when PC_SOFT is on. */
#ifndef PC_SOFTGL_GL_H
#define PC_SOFTGL_GL_H

#include <SDL.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef double GLdouble;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef char GLchar;
typedef void GLvoid;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_NO_ERROR 0
#define GL_INVALID_ENUM 0x0500
#define GL_ZERO 0
#define GL_ONE 1
#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_TRIANGLE_FAN 0x0006
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207
#define GL_SRC_COLOR 0x0300
#define GL_ONE_MINUS_SRC_COLOR 0x0301
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_DST_ALPHA 0x0304
#define GL_ONE_MINUS_DST_ALPHA 0x0305
#define GL_DST_COLOR 0x0306
#define GL_ONE_MINUS_DST_COLOR 0x0307
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_VIEWPORT 0x0BA2
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_SHORT 0x1403
#define GL_FLOAT 0x1406
#define GL_RED 0x1903
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_REPEAT 0x2901
#define GL_FUNC_ADD 0x8006
#define GL_FUNC_REVERSE_SUBTRACT 0x800B
#define GL_RGBA8 0x8058
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_MULTISAMPLE 0x809D
#define GL_BLEND_DST_RGB 0x80C8
#define GL_BLEND_SRC_RGB 0x80C9
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_NUM_EXTENSIONS 0x821D
#define GL_R8 0x8229
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT 0x8257
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_MIRRORED_REPEAT 0x8370
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#define GL_TEXTURE0 0x84C0
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#define GL_PROGRAM_BINARY_LENGTH 0x8741
#define GL_STREAM_DRAW 0x88E0
#define GL_STATIC_DRAW 0x88E4
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT 0x0004
#define GL_MAP_UNSYNCHRONIZED_BIT 0x0020

void glEnable(GLenum cap);
void glDisable(GLenum cap);
GLboolean glIsEnabled(GLenum cap);
void glGetIntegerv(GLenum pname, GLint* out);
const GLubyte* glGetString(GLenum name);
const GLubyte* glGetStringi(GLenum name, GLuint index);
GLenum glGetError(void);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glDepthRange(GLdouble n, GLdouble f);
void glDepthFunc(GLenum func);
void glDepthMask(GLboolean on);
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void glCullFace(GLenum face);
void glBlendFunc(GLenum src, GLenum dst);
void glBlendEquation(GLenum eq);
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glClearDepth(GLdouble d);
void glClear(GLbitfield mask);
void glPixelStorei(GLenum pname, GLint v);
void glPointSize(GLfloat s);
void glLineWidth(GLfloat w);
void glFlush(void);

void glGenTextures(GLsizei n, GLuint* ids);
void glDeleteTextures(GLsizei n, const GLuint* ids);
void glBindTexture(GLenum target, GLuint id);
void glActiveTexture(GLenum unit);
void glTexParameteri(GLenum target, GLenum pname, GLint v);
void glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                  GLenum fmt, GLenum type, const void* data);
void glCompressedTexImage2D(GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h,
                            GLint border, GLsizei size, const void* data);

void glGenBuffers(GLsizei n, GLuint* ids);
void glDeleteBuffers(GLsizei n, const GLuint* ids);
void glBindBuffer(GLenum target, GLuint id);
void glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage);
void glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void* data);
void* glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access);
GLboolean glUnmapBuffer(GLenum target);
void glGenVertexArrays(GLsizei n, GLuint* ids);
void glDeleteVertexArrays(GLsizei n, const GLuint* ids);
void glBindVertexArray(GLuint id);
void glEnableVertexAttribArray(GLuint index);
void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean norm, GLsizei stride,
                           const void* off);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices);
void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices,
                              GLint base);

void glGenFramebuffers(GLsizei n, GLuint* ids);
void glDeleteFramebuffers(GLsizei n, const GLuint* ids);
void glBindFramebuffer(GLenum target, GLuint id);
void glFramebufferTexture2D(GLenum target, GLenum attach, GLenum textarget, GLuint tex, GLint level);
void glGenRenderbuffers(GLsizei n, GLuint* ids);
void glDeleteRenderbuffers(GLsizei n, const GLuint* ids);
void glBindRenderbuffer(GLenum target, GLuint id);
void glRenderbufferStorage(GLenum target, GLenum ifmt, GLsizei w, GLsizei h);
void glFramebufferRenderbuffer(GLenum target, GLenum attach, GLenum rbtarget, GLuint rb);
void glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1,
                       GLint dy1, GLbitfield mask, GLenum filter);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void* out);

/* shaders: a program is only a tag saying which pipeline its draws take */
GLuint glCreateShader(GLenum type);
void glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lens);
void glCompileShader(GLuint shader);
void glGetShaderiv(GLuint shader, GLenum pname, GLint* out);
void glGetShaderInfoLog(GLuint shader, GLsizei max, GLsizei* len, GLchar* log);
void glDeleteShader(GLuint shader);
GLuint glCreateProgram(void);
void glAttachShader(GLuint prog, GLuint shader);
void glBindAttribLocation(GLuint prog, GLuint index, const GLchar* name);
void glLinkProgram(GLuint prog);
void glGetProgramiv(GLuint prog, GLenum pname, GLint* out);
void glGetProgramInfoLog(GLuint prog, GLsizei max, GLsizei* len, GLchar* log);
void glDeleteProgram(GLuint prog);
void glUseProgram(GLuint prog);
GLint glGetUniformLocation(GLuint prog, const GLchar* name);
void glUniform1i(GLint loc, GLint v);
void glUniform1f(GLint loc, GLfloat v);
void glUniform2i(GLint loc, GLint a, GLint b);
void glUniform4i(GLint loc, GLint a, GLint b, GLint c, GLint d);
void glUniform4f(GLint loc, GLfloat a, GLfloat b, GLfloat c, GLfloat d);
void glUniform3iv(GLint loc, GLsizei n, const GLint* v);
void glUniform4iv(GLint loc, GLsizei n, const GLint* v);
void glUniform3fv(GLint loc, GLsizei n, const GLfloat* v);
void glUniform4fv(GLint loc, GLsizei n, const GLfloat* v);
void glUniformMatrix3fv(GLint loc, GLsizei n, GLboolean transpose, const GLfloat* v);
void glUniformMatrix4fv(GLint loc, GLsizei n, GLboolean transpose, const GLfloat* v);

typedef void* (*GLADloadfunc)(const char* name);
static inline int gladLoadGL(GLADloadfunc load) { (void)load; return 1; }

/* The window is a plain SDL window; the "context" is an SDL_Renderer with one
 * streaming texture the frame is copied to. */
SDL_GLContext softgl_create_context(SDL_Window* win);
void softgl_delete_context(SDL_GLContext ctx);
void softgl_swap_window(SDL_Window* win);
void softgl_get_drawable_size(SDL_Window* win, int* w, int* h);
/* a GX draw, from g_gx: prim is a GX primitive, quad_idx six indices a quad */
void softgl_gx_flush(int prim, int count, const unsigned short* quad_idx);

#define SDL_WINDOW_OPENGL 0
static inline int softgl_ignore(int a, int b) { (void)a; (void)b; return 0; }
#define SDL_GL_SetAttribute(attr, value) softgl_ignore((int)(attr), (int)(value))
#define SDL_GL_SetSwapInterval(interval) softgl_ignore((int)(interval), 0)
#define SDL_GL_CreateContext(win) softgl_create_context(win)
#define SDL_GL_DeleteContext(ctx) softgl_delete_context(ctx)
#define SDL_GL_SwapWindow(win) softgl_swap_window(win)
#define SDL_GL_GetDrawableSize(win, w, h) softgl_get_drawable_size(win, w, h)

#ifdef __cplusplus
}
#endif

#endif
