#ifndef GL_LOAD_H
#define GL_LOAD_H

#include <GL/gl.h>

/* OpenGL loader for Windows.
 *
 * Windows' opengl32.dll exports only the GL 1.1 entry points.  Every GL
 * 1.2+ / 2.x / 3.x function used by the renderer must be fetched from the
 * driver at runtime via wglGetProcAddress (SDL_GL_GetProcAddress).  On
 * Windows the code is compiled WITHOUT -DGL_GLEXT_PROTOTYPES (so glext.h
 * provides constants + typedefs only), and the macros below redirect every
 * such call to a function pointer that gl_load() fills after the context is
 * created.  On Linux GL_GLEXT_PROTOTYPES provides the declarations and the
 * driver exports the symbols, so gl_load() is a no-op. */

#if defined(_WIN32)

#include <GL/glext.h>

/* -- GL 1.2+ / 2.0 / 3.x functions used by gl.c and tex.c ---------------- */
extern PFNGLACTIVETEXTUREPROC pfn_glActiveTexture;
extern PFNGLATTACHSHADERPROC pfn_glAttachShader;
extern PFNGLBINDBUFFERPROC pfn_glBindBuffer;
extern PFNGLBINDFRAMEBUFFERPROC pfn_glBindFramebuffer;
extern PFNGLBINDVERTEXARRAYPROC pfn_glBindVertexArray;
extern PFNGLBLITFRAMEBUFFERPROC pfn_glBlitFramebuffer;
extern PFNGLBUFFERDATAPROC pfn_glBufferData;
extern PFNGLCOMPILESHADERPROC pfn_glCompileShader;
extern PFNGLCOMPRESSEDTEXIMAGE2DPROC pfn_glCompressedTexImage2D;
extern PFNGLCREATEPROGRAMPROC pfn_glCreateProgram;
extern PFNGLCREATESHADERPROC pfn_glCreateShader;
extern PFNGLDELETEBUFFERSPROC pfn_glDeleteBuffers;
extern PFNGLDELETEFRAMEBUFFERSPROC pfn_glDeleteFramebuffers;
extern PFNGLDELETEPROGRAMPROC pfn_glDeleteProgram;
extern PFNGLDELETESHADERPROC pfn_glDeleteShader;
extern PFNGLDELETEVERTEXARRAYSPROC pfn_glDeleteVertexArrays;
extern PFNGLENABLEVERTEXATTRIBARRAYPROC pfn_glEnableVertexAttribArray;
extern PFNGLFRAMEBUFFERTEXTURE2DPROC pfn_glFramebufferTexture2D;
extern PFNGLGENBUFFERSPROC pfn_glGenBuffers;
extern PFNGLGENFRAMEBUFFERSPROC pfn_glGenFramebuffers;
extern PFNGLGENVERTEXARRAYSPROC pfn_glGenVertexArrays;
extern PFNGLGETPROGRAMINFOLOGPROC pfn_glGetProgramInfoLog;
extern PFNGLGETPROGRAMIVPROC pfn_glGetProgramiv;
extern PFNGLGETSHADERINFOLOGPROC pfn_glGetShaderInfoLog;
extern PFNGLGETSHADERIVPROC pfn_glGetShaderiv;
extern PFNGLGETSTRINGIPROC pfn_glGetStringi;
extern PFNGLGETUNIFORMLOCATIONPROC pfn_glGetUniformLocation;
extern PFNGLLINKPROGRAMPROC pfn_glLinkProgram;
extern PFNGLSHADERSOURCEPROC pfn_glShaderSource;
extern PFNGLUNIFORM1FPROC pfn_glUniform1f;
extern PFNGLUNIFORM1IPROC pfn_glUniform1i;
extern PFNGLUNIFORM3FPROC pfn_glUniform3f;
extern PFNGLUNIFORM4FPROC pfn_glUniform4f;
extern PFNGLUNIFORMMATRIX3FVPROC pfn_glUniformMatrix3fv;
extern PFNGLUNIFORMMATRIX4FVPROC pfn_glUniformMatrix4fv;
extern PFNGLUSEPROGRAMPROC pfn_glUseProgram;
extern PFNGLVERTEXATTRIBPOINTERPROC pfn_glVertexAttribPointer;

/* Redirect the calls in the renderer to the loaded pointers. */
#define glActiveTexture pfn_glActiveTexture
#define glAttachShader pfn_glAttachShader
#define glBindBuffer pfn_glBindBuffer
#define glBindFramebuffer pfn_glBindFramebuffer
#define glBindVertexArray pfn_glBindVertexArray
#define glBlitFramebuffer pfn_glBlitFramebuffer
#define glBufferData pfn_glBufferData
#define glCompileShader pfn_glCompileShader
#define glCompressedTexImage2D pfn_glCompressedTexImage2D
#define glCreateProgram pfn_glCreateProgram
#define glCreateShader pfn_glCreateShader
#define glDeleteBuffers pfn_glDeleteBuffers
#define glDeleteFramebuffers pfn_glDeleteFramebuffers
#define glDeleteProgram pfn_glDeleteProgram
#define glDeleteShader pfn_glDeleteShader
#define glDeleteVertexArrays pfn_glDeleteVertexArrays
#define glEnableVertexAttribArray pfn_glEnableVertexAttribArray
#define glFramebufferTexture2D pfn_glFramebufferTexture2D
#define glGenBuffers pfn_glGenBuffers
#define glGenFramebuffers pfn_glGenFramebuffers
#define glGenVertexArrays pfn_glGenVertexArrays
#define glGetProgramInfoLog pfn_glGetProgramInfoLog
#define glGetProgramiv pfn_glGetProgramiv
#define glGetShaderInfoLog pfn_glGetShaderInfoLog
#define glGetShaderiv pfn_glGetShaderiv
#define glGetStringi pfn_glGetStringi
#define glGetUniformLocation pfn_glGetUniformLocation
#define glLinkProgram pfn_glLinkProgram
#define glShaderSource pfn_glShaderSource
#define glUniform1f pfn_glUniform1f
#define glUniform1i pfn_glUniform1i
#define glUniform3f pfn_glUniform3f
#define glUniform4f pfn_glUniform4f
#define glUniformMatrix3fv pfn_glUniformMatrix3fv
#define glUniformMatrix4fv pfn_glUniformMatrix4fv
#define glUseProgram pfn_glUseProgram
#define glVertexAttribPointer pfn_glVertexAttribPointer

/* Load all pointers above through SDL_GL_GetProcAddress.  Must be called
 * once, after the GL context is current and before any GL 1.2+ call.
 * Returns 1 when every symbol resolved. */
int gl_load(void);

#else /* !_WIN32 */

static inline int gl_load(void) { return 1; }

#endif /* _WIN32 */

#endif /* GL_LOAD_H */

