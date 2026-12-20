// Minimal hand-rolled OpenGL 4.6 core loader (Windows).
// Loads only the subset of GL used by this engine's renderer. The engine still targets a small,
// conservative slice of the API — the 4.6 context mainly buys guaranteed KHR_debug, core
// anisotropic filtering, and headroom for future features — so this stays deliberately short.
#pragma once
#if __has_include("CoreApi.h")
#include "CoreApi.h"
#else
#define TARTARUS_CORE_API
#endif
#include <cstddef>

#define GL_TRUE 1
#define GL_FALSE 0
#define GL_DEPTH_TEST 0x0B71
#define GL_DEPTH_WRITEMASK 0x0B72
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_NO_ERROR 0
#define GL_CULL_FACE 0x0B44
#define GL_BACK 0x0405
#define GL_FRONT 0x0404
#define GL_CCW 0x0901
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_TRIANGLES 0x0004
#define GL_LINES 0x0001
#define GL_FLOAT 0x1406
#define GL_INT 0x1404
#define GL_UNSIGNED_INT 0x1405
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_SHORT 0x1403
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STATIC_DRAW 0x88E4
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
// Program binaries (GL 4.1 core / ARB_get_program_binary): ProgramBinaryCache.
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT 0x8257
#define GL_PROGRAM_BINARY_LENGTH 0x8741
#define GL_NUM_PROGRAM_BINARY_FORMATS 0x87FE
#ifndef GL_VENDOR
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#endif
#define GL_ACTIVE_UNIFORMS 0x8B86
#define GL_ACTIVE_UNIFORM_MAX_LENGTH 0x8B87
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_LEQUAL 0x0203
#define GL_LESS 0x0201
#define GL_DEPTH_FUNC 0x0B74

// #104 - ShaderLab render state (Cull / ZTest / Blend) and saving/restoring it around a draw.
#ifndef GL_NEVER
#define GL_NEVER 0x0200
#endif
#ifndef GL_EQUAL
#define GL_EQUAL 0x0202
#endif
#ifndef GL_LEQUAL
#define GL_LEQUAL 0x0203
#endif
#ifndef GL_GREATER
#define GL_GREATER 0x0204
#endif
#ifndef GL_NOTEQUAL
#define GL_NOTEQUAL 0x0205
#endif
#ifndef GL_GEQUAL
#define GL_GEQUAL 0x0206
#endif
#ifndef GL_ALWAYS
#define GL_ALWAYS 0x0207
#endif
#ifndef GL_ZERO
#define GL_ZERO 0
#endif
#ifndef GL_SRC_COLOR
#define GL_SRC_COLOR 0x0300
#endif
#ifndef GL_ONE_MINUS_SRC_COLOR
#define GL_ONE_MINUS_SRC_COLOR 0x0301
#endif
#ifndef GL_SRC_ALPHA
#define GL_SRC_ALPHA 0x0302
#endif
#ifndef GL_DST_ALPHA
#define GL_DST_ALPHA 0x0304
#endif
#ifndef GL_ONE_MINUS_DST_ALPHA
#define GL_ONE_MINUS_DST_ALPHA 0x0305
#endif
#ifndef GL_DST_COLOR
#define GL_DST_COLOR 0x0306
#endif
#ifndef GL_ONE_MINUS_DST_COLOR
#define GL_ONE_MINUS_DST_COLOR 0x0307
#endif
#ifndef GL_CULL_FACE_MODE
#define GL_CULL_FACE_MODE 0x0B45
#endif
#ifndef GL_BLEND_DST_RGB
#define GL_BLEND_DST_RGB 0x80C8
#endif
#ifndef GL_BLEND_SRC_RGB
#define GL_BLEND_SRC_RGB 0x80C9
#endif
#ifndef GL_BLEND_DST_ALPHA
#define GL_BLEND_DST_ALPHA 0x80CA
#endif
#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA 0x80CB
#endif
#define GL_POLYGON_OFFSET_FILL 0x8037
#define GL_FILL 0x1B02
#define GL_LINE 0x1B01
#define GL_FRONT_AND_BACK 0x0408
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE0 0x84C0
#define GL_RGBA 0x1908
#define GL_RGB 0x1907
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_LOD_BIAS 0x8501
// Anisotropic filtering — an extension since 2000, promoted to core in GL 4.6.
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
// #156 - block-compressed texture formats. RGTC (BC4/BC5) is core; S3TC (BC1/BC3) and its sRGB
// variants come from EXT_texture_compression_s3tc / EXT_texture_sRGB, present on every desktop GPU.
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT 0x8C4C
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT 0x8C4F
#define GL_COMPRESSED_RED_RGTC1 0x8DBB
#define GL_COMPRESSED_RG_RGTC2 0x8DBD
#ifndef GL_EXTENSIONS
#define GL_EXTENSIONS 0x1F03
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#define GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF
#ifndef GL_MAX_TEXTURE_IMAGE_UNITS
#define GL_MAX_TEXTURE_IMAGE_UNITS 0x8872
#endif
#ifndef GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#endif
#define GL_LINEAR 0x2601
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_NEAREST_MIPMAP_LINEAR 0x2702
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_REPEAT 0x2901
#define GL_SRGB8 0x8C41
#define GL_SRGB8_ALPHA8 0x8C43
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_BLEND 0x0BE2
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_MULTISAMPLE 0x809D
#define GL_SCISSOR_TEST 0x0C11
#define GL_STENCIL_TEST 0x0B90
#define GL_PRIMITIVE_RESTART 0x8F9D
#define GL_FUNC_ADD 0x8006
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_VERSION 0x1F02
#define GL_RGB8 0x8051
#define GL_RGBA8 0x8058
#define GL_RED 0x1903
#define GL_R8 0x8229
// #94 — two-channel textures + channel swizzles (guarded: GL 1.1 names may already come from
// the system <GL/gl.h> that GLFW pulls in).
#ifndef GL_ONE
#define GL_ONE 1
#endif
#ifndef GL_GREEN
#define GL_GREEN 0x1904
#endif
#ifndef GL_BLUE
#define GL_BLUE 0x1905
#endif
#ifndef GL_ALPHA
#define GL_ALPHA 0x1906
#endif
#define GL_RG 0x8227
#define GL_RG8 0x822B
#define GL_TEXTURE_SWIZZLE_R 0x8E42
#define GL_TEXTURE_SWIZZLE_G 0x8E43
#define GL_TEXTURE_SWIZZLE_B 0x8E44
#define GL_TEXTURE_SWIZZLE_A 0x8E45
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_NEAREST 0x2600
#define GL_VIEWPORT 0x0BA2
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_DEPTH_STENCIL 0x84F9
#define GL_UNSIGNED_INT_24_8 0x84FA
#define GL_RENDERBUFFER 0x8D41
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_MAX_SAMPLES 0x8D57

// ---- Lighting / HDR overhaul: extended core (GL 4.3-4.6) --------------------------------
// Buffer objects for UBO/SSBO light data + immutable (DSA) storage.
#define GL_UNIFORM_BUFFER 0x8A11
#define GL_SHADER_STORAGE_BUFFER 0x90D2
// Program interface queries (GL 4.3): GpuScene::FragmentBlocks counts the model fragment's SSBO blocks.
#define GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS 0x90DA
#define GL_MAX_UNIFORM_BLOCK_SIZE 0x8A30
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34
#define GL_SHADER_STORAGE_BLOCK 0x92E6
#define GL_ACTIVE_RESOURCES 0x92F5
#define GL_REFERENCED_BY_FRAGMENT_SHADER 0x930A
#define GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT 0x90DF
#define GL_MAP_READ_BIT 0x0001
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_PERSISTENT_BIT 0x0040
#define GL_MAP_COHERENT_BIT 0x0080
#define GL_DYNAMIC_STORAGE_BIT 0x0100
// Floating-point / HDR internal formats.
#define GL_RGBA16F 0x881A
#define GL_RGBA32F 0x8814
#define GL_RGB16F 0x881B
#define GL_RGB32F 0x8815
#define GL_RG16F 0x822F
#define GL_R16F 0x822D
#define GL_R11F_G11F_B10F 0x8C3A
#define GL_HALF_FLOAT 0x140B
#define GL_DEPTH_COMPONENT32F 0x8CAC
// Multisample + layered texture targets (MSAA HDR target, shadow-map arrays, cubemaps).
#define GL_TEXTURE_2D_MULTISAMPLE 0x9100
#define GL_TEXTURE_2D_ARRAY 0x8C1A
#define GL_TEXTURE_CUBE_MAP_ARRAY 0x9009
#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP 0x8513 // IBL probes (#196); Windows' GL 1.1 gl.h stops before 1.3
#endif
#define GL_TEXTURE_CUBE_MAP_SEAMLESS 0x884F
#define GL_TEXTURE_MAX_LEVEL 0x813D
#define GL_TEXTURE_WRAP_R 0x8072
#define GL_CLAMP_TO_BORDER 0x812D
#define GL_TEXTURE_BORDER_COLOR 0x1004
#define GL_TEXTURE_COMPARE_MODE 0x884C
#define GL_TEXTURE_COMPARE_FUNC 0x884D
#define GL_COMPARE_REF_TO_TEXTURE 0x884E
#define GL_NONE 0
#define GL_DEPTH_COMPONENT 0x1902
// Extra colour attachments for the future G-buffer-ish passes (bloom, SSAO, motion).
#define GL_COLOR_ATTACHMENT1 0x8CE1
#define GL_COLOR_ATTACHMENT2 0x8CE2
#define GL_COLOR_ATTACHMENT3 0x8CE3
#define GL_FRAMEBUFFER_SRGB 0x8DB9

// Compute shaders + memory barriers — clustered light-culling pass (#120).
#define GL_COMPUTE_SHADER 0x91B9
#define GL_SHADER_STORAGE_BARRIER_BIT 0x00002000
#define GL_BUFFER_UPDATE_BARRIER_BIT 0x00000200
#define GL_ALL_BARRIER_BITS 0xFFFFFFFF
// Image load/store + 3D textures (the physical sky's compute passes).
#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_READ_ONLY
#define GL_READ_ONLY 0x88B8
#endif
#ifndef GL_WRITE_ONLY
#define GL_WRITE_ONLY 0x88B9
#endif
#ifndef GL_READ_WRITE
#define GL_READ_WRITE 0x88BA
#endif
#ifndef GL_R32F
#define GL_R32F 0x822E
#endif
#ifndef GL_MIRRORED_REPEAT
#define GL_MIRRORED_REPEAT 0x8370
#endif
#ifndef GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
#define GL_SHADER_IMAGE_ACCESS_BARRIER_BIT 0x00000020
#endif
#ifndef GL_TEXTURE_FETCH_BARRIER_BIT
#define GL_TEXTURE_FETCH_BARRIER_BIT 0x00000008
#endif
#define GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS 0x90EB

// GPU timer queries — Profiler's GPU-side timing (#197).
#define GL_TIME_ELAPSED 0x88BF
#define GL_TIMESTAMP 0x8E28
#define GL_QUERY_RESULT 0x8866
#define GL_QUERY_RESULT_AVAILABLE 0x8867

// Async pixel readback (PBO) — adaptive HUD contrast sampling without a GPU stall (#178).
#define GL_PIXEL_PACK_BUFFER 0x88EB
#define GL_READ_ONLY 0x88B8
#define GL_STREAM_READ 0x88E1

// Fence sync + buffer-to-buffer copy — single-value GPU->CPU readback deferred a few
// dispatches so it never stalls the frame (PERF-203: cluster light-list overflow flag).
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT 0x00000001
#define GL_ALREADY_SIGNALED 0x911A
#define GL_TIMEOUT_EXPIRED 0x911B
#define GL_CONDITION_SATISFIED 0x911C
#define GL_WAIT_FAILED 0x911D

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;
typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef unsigned long long GLuint64;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef float GLfloat;
typedef double GLdouble;
typedef unsigned int GLbitfield;
typedef struct __GLsync* GLsync; // opaque fence-sync handle (PERF-203)

// --- core GL (already exported by opengl32.dll on Windows) ---
extern "C" {
void __stdcall glClear(GLbitfield mask);
void __stdcall glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void __stdcall glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void __stdcall glEnable(GLenum cap);
void __stdcall glDisable(GLenum cap);
void __stdcall glDepthFunc(GLenum func);
void __stdcall glDepthMask(GLboolean flag);
void __stdcall glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void __stdcall glCullFace(GLenum mode);
void __stdcall glPolygonOffset(GLfloat factor, GLfloat units);
void __stdcall glFrontFace(GLenum mode);
void __stdcall glDrawArrays(GLenum mode, GLint first, GLsizei count);
void __stdcall glPolygonMode(GLenum face, GLenum mode);
void __stdcall glBlendFunc(GLenum sfactor, GLenum dfactor);
void __stdcall glGenTextures(GLsizei n, GLuint* textures);
void __stdcall glBindTexture(GLenum target, GLuint texture);
void __stdcall glTexParameteri(GLenum target, GLenum pname, GLint param);
void __stdcall glTexParameterf(GLenum target, GLenum pname, GLfloat param);
void __stdcall glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels);
void __stdcall glDeleteTextures(GLsizei n, const GLuint* textures);
void __stdcall glGetIntegerv(GLenum pname, GLint* data);
GLboolean __stdcall glIsEnabled(GLenum cap);
GLenum __stdcall glGetError(void);
void __stdcall glGetBooleanv(GLenum pname, GLboolean* data);
const GLubyte* __stdcall glGetString(GLenum name);
void __stdcall glPixelStorei(GLenum pname, GLint param);
void __stdcall glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void __stdcall glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels);
void __stdcall glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
}

// --- functions requiring wglGetProcAddress (GL >= 1.2 extras used here) ---
typedef void (__stdcall* PFNGLGENVERTEXARRAYSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLBINDVERTEXARRAYPROC)(GLuint);
typedef void (__stdcall* PFNGLDELETEVERTEXARRAYSPROC)(GLsizei, const GLuint*);
typedef void (__stdcall* PFNGLGENBUFFERSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLBINDBUFFERPROC)(GLenum, GLuint);
typedef void (__stdcall* PFNGLBUFFERDATAPROC)(GLenum, GLsizeiptr, const void*, GLenum);
typedef void (__stdcall* PFNGLBUFFERSUBDATAPROC)(GLenum, GLintptr, GLsizeiptr, const void*);
typedef void (__stdcall* PFNGLDELETEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void (__stdcall* PFNGLVERTEXATTRIBPOINTERPROC)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
typedef void (__stdcall* PFNGLVERTEXATTRIBIPOINTERPROC)(GLuint, GLint, GLenum, GLsizei, const void*);
typedef void (__stdcall* PFNGLENABLEVERTEXATTRIBARRAYPROC)(GLuint);
typedef GLuint (__stdcall* PFNGLCREATESHADERPROC)(GLenum);
typedef void (__stdcall* PFNGLSHADERSOURCEPROC)(GLuint, GLsizei, const GLchar* const*, const GLint*);
typedef void (__stdcall* PFNGLCOMPILESHADERPROC)(GLuint);
typedef void (__stdcall* PFNGLGETSHADERIVPROC)(GLuint, GLenum, GLint*);
typedef void (__stdcall* PFNGLGETSHADERINFOLOGPROC)(GLuint, GLsizei, GLsizei*, GLchar*);
typedef void (__stdcall* PFNGLDELETESHADERPROC)(GLuint);
typedef GLuint (__stdcall* PFNGLCREATEPROGRAMPROC)(void);
typedef void (__stdcall* PFNGLATTACHSHADERPROC)(GLuint, GLuint);
typedef void (__stdcall* PFNGLLINKPROGRAMPROC)(GLuint);
typedef void (__stdcall* PFNGLGETPROGRAMIVPROC)(GLuint, GLenum, GLint*);
typedef void (__stdcall* PFNGLGETPROGRAMINTERFACEIVPROC)(GLuint, GLenum, GLenum, GLint*);
typedef void (__stdcall* PFNGLGETPROGRAMRESOURCEIVPROC)(GLuint, GLenum, GLuint, GLsizei, const GLenum*, GLsizei, GLsizei*, GLint*);
typedef void (__stdcall* PFNGLGETPROGRAMBINARYPROC)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
typedef void (__stdcall* PFNGLPROGRAMBINARYPROC)(GLuint, GLenum, const void*, GLsizei);
typedef void (__stdcall* PFNGLPROGRAMPARAMETERIPROC)(GLuint, GLenum, GLint);
typedef void (__stdcall* PFNGLGETPROGRAMINFOLOGPROC)(GLuint, GLsizei, GLsizei*, GLchar*);
typedef void (__stdcall* PFNGLUSEPROGRAMPROC)(GLuint);
typedef void (__stdcall* PFNGLDELETEPROGRAMPROC)(GLuint);
typedef GLint (__stdcall* PFNGLGETUNIFORMLOCATIONPROC)(GLuint, const GLchar*);
typedef GLboolean (__stdcall* PFNGLISPROGRAMPROC)(GLuint);
typedef void (__stdcall* PFNGLGETACTIVEUNIFORMPROC)(GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*);
typedef void (__stdcall* PFNGLGETUNIFORMIVPROC)(GLuint, GLint, GLint*);
typedef void (__stdcall* PFNGLUNIFORMMATRIX4FVPROC)(GLint, GLsizei, GLboolean, const GLfloat*);
typedef void (__stdcall* PFNGLUNIFORM2FPROC)(GLint, GLfloat, GLfloat);
typedef void (__stdcall* PFNGLUNIFORM1IPROC)(GLint, GLint);
typedef void (__stdcall* PFNGLUNIFORM1FPROC)(GLint, GLfloat);
typedef void (__stdcall* PFNGLUNIFORM3FPROC)(GLint, GLfloat, GLfloat, GLfloat);
typedef void (__stdcall* PFNGLUNIFORM3FVPROC)(GLint, GLsizei, const GLfloat*);
typedef void (__stdcall* PFNGLUNIFORM1FVPROC)(GLint, GLsizei, const GLfloat*);
typedef void (__stdcall* PFNGLUNIFORM1IVPROC)(GLint, GLsizei, const GLint*);
typedef void (__stdcall* PFNGLUNIFORM4FPROC)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (__stdcall* PFNGLACTIVETEXTUREPROC)(GLenum);
typedef void (__stdcall* PFNGLGENERATEMIPMAPPROC)(GLenum);
typedef void (__stdcall* PFNGLDRAWELEMENTSPROC)(GLenum, GLsizei, GLenum, const void*);
typedef void (__stdcall* PFNGLDRAWELEMENTSBASEVERTEXPROC)(GLenum, GLsizei, GLenum, const void*, GLint);
typedef GLint (__stdcall* PFNGLGETATTRIBLOCATIONPROC)(GLuint, const GLchar*);
typedef void (__stdcall* PFNGLDETACHSHADERPROC)(GLuint, GLuint);
typedef void (__stdcall* PFNGLBINDSAMPLERPROC)(GLuint, GLuint);
typedef void (__stdcall* PFNGLBLENDEQUATIONPROC)(GLenum);
typedef void (__stdcall* PFNGLBLENDEQUATIONSEPARATEPROC)(GLenum, GLenum);
typedef void (__stdcall* PFNGLBLENDFUNCSEPARATEPROC)(GLenum, GLenum, GLenum, GLenum);
typedef void (__stdcall* PFNGLGENFRAMEBUFFERSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLBINDFRAMEBUFFERPROC)(GLenum, GLuint);
typedef void (__stdcall* PFNGLFRAMEBUFFERTEXTURE2DPROC)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum (__stdcall* PFNGLCHECKFRAMEBUFFERSTATUSPROC)(GLenum);
typedef void (__stdcall* PFNGLDELETEFRAMEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void (__stdcall* PFNGLGENRENDERBUFFERSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLBINDRENDERBUFFERPROC)(GLenum, GLuint);
typedef void (__stdcall* PFNGLRENDERBUFFERSTORAGEPROC)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (__stdcall* PFNGLFRAMEBUFFERRENDERBUFFERPROC)(GLenum, GLenum, GLenum, GLuint);
typedef void (__stdcall* PFNGLDELETERENDERBUFFERSPROC)(GLsizei, const GLuint*);
typedef void (__stdcall* PFNGLBLITFRAMEBUFFERPROC)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);

// ---- Lighting / HDR overhaul: extended entry points -----------------------------------
typedef const GLubyte* (__stdcall* PFNGLGETSTRINGIPROC)(GLenum, GLuint);
typedef void (__stdcall* PFNGLBINDBUFFERBASEPROC)(GLenum, GLuint, GLuint);
typedef void (__stdcall* PFNGLBINDBUFFERRANGEPROC)(GLenum, GLuint, GLuint, GLintptr, GLsizeiptr);
typedef void (__stdcall* PFNGLDRAWBUFFERSPROC)(GLsizei, const GLenum*);
typedef void (__stdcall* PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void (__stdcall* PFNGLTEXIMAGE2DMULTISAMPLEPROC)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean);
// Direct State Access (GL 4.5) — buffers.
typedef void (__stdcall* PFNGLCREATEBUFFERSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLNAMEDBUFFERSTORAGEPROC)(GLuint, GLsizeiptr, const void*, GLbitfield);
typedef void (__stdcall* PFNGLNAMEDBUFFERSUBDATAPROC)(GLuint, GLintptr, GLsizeiptr, const void*);
typedef void (__stdcall* PFNGLNAMEDBUFFERDATAPROC)(GLuint, GLsizeiptr, const void*, GLenum);
typedef void (__stdcall* PFNGLVERTEXARRAYBINDINGDIVISORPROC)(GLuint, GLuint, GLuint);
typedef void (__stdcall* PFNGLDRAWARRAYSINSTANCEDBASEINSTANCEPROC)(GLenum, GLint, GLsizei, GLsizei, GLuint);
typedef void (__stdcall* PFNGLDRAWELEMENTSINSTANCEDPROC)(GLenum, GLsizei, GLenum, const void*, GLsizei);
typedef void (__stdcall* PFNGLGETNAMEDBUFFERSUBDATAPROC)(GLuint, GLintptr, GLsizeiptr, void*);
// DSA — textures.
typedef void (__stdcall* PFNGLCREATETEXTURESPROC)(GLenum, GLsizei, GLuint*);
typedef void (__stdcall* PFNGLTEXTURESTORAGE2DPROC)(GLuint, GLsizei, GLenum, GLsizei, GLsizei);
typedef void (__stdcall* PFNGLTEXTURESTORAGE3DPROC)(GLuint, GLsizei, GLenum, GLsizei, GLsizei, GLsizei);
typedef void (__stdcall* PFNGLTEXTURESTORAGE2DMULTISAMPLEPROC)(GLuint, GLsizei, GLenum, GLsizei, GLsizei, GLboolean);
typedef void (__stdcall* PFNGLTEXTURESUBIMAGE2DPROC)(GLuint, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void (__stdcall* PFNGLCOMPRESSEDTEXTURESUBIMAGE2DPROC)(GLuint, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void*);
typedef void (__stdcall* PFNGLTEXTURESUBIMAGE3DPROC)(GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void (__stdcall* PFNGLCOMPRESSEDTEXTURESUBIMAGE3DPROC)(GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLsizei, const void*);
typedef void (__stdcall* PFNGLTEXTUREPARAMETERIPROC)(GLuint, GLenum, GLint);
typedef void (__stdcall* PFNGLTEXTUREPARAMETERFVPROC)(GLuint, GLenum, const GLfloat*);
typedef void (__stdcall* PFNGLGENERATETEXTUREMIPMAPPROC)(GLuint);
typedef void (__stdcall* PFNGLBINDTEXTUREUNITPROC)(GLuint, GLuint);
// DSA — framebuffers.
typedef void (__stdcall* PFNGLCREATEFRAMEBUFFERSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLNAMEDFRAMEBUFFERTEXTUREPROC)(GLuint, GLenum, GLuint, GLint);
typedef void (__stdcall* PFNGLNAMEDFRAMEBUFFERTEXTURELAYERPROC)(GLuint, GLenum, GLuint, GLint, GLint);
typedef void (__stdcall* PFNGLNAMEDFRAMEBUFFERRENDERBUFFERPROC)(GLuint, GLenum, GLenum, GLuint);
typedef void (__stdcall* PFNGLNAMEDFRAMEBUFFERDRAWBUFFERSPROC)(GLuint, GLsizei, const GLenum*);
typedef GLenum (__stdcall* PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC)(GLuint, GLenum);
typedef void (__stdcall* PFNGLBLITNAMEDFRAMEBUFFERPROC)(GLuint, GLuint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
typedef void (__stdcall* PFNGLCLEARNAMEDFRAMEBUFFERFVPROC)(GLuint, GLenum, GLint, const GLfloat*);
// DSA — vertex arrays (GL 4.5). Used by ModelMesh so building a mesh mid-frame no longer
// binds/mutates the renderer's current VAO + array/element-buffer state (#97).
typedef void (__stdcall* PFNGLCREATEVERTEXARRAYSPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLENABLEVERTEXARRAYATTRIBPROC)(GLuint, GLuint);
typedef void (__stdcall* PFNGLVERTEXARRAYATTRIBFORMATPROC)(GLuint, GLuint, GLint, GLenum, GLboolean, GLuint);
typedef void (__stdcall* PFNGLVERTEXARRAYATTRIBIFORMATPROC)(GLuint, GLuint, GLint, GLenum, GLuint);
typedef void (__stdcall* PFNGLVERTEXARRAYATTRIBBINDINGPROC)(GLuint, GLuint, GLuint);
typedef void (__stdcall* PFNGLVERTEXARRAYVERTEXBUFFERPROC)(GLuint, GLuint, GLuint, GLintptr, GLsizei);
typedef void (__stdcall* PFNGLVERTEXARRAYELEMENTBUFFERPROC)(GLuint, GLuint);
// Compute dispatch + memory barrier (GL 4.3) — clustered light culling (#120).
typedef void (__stdcall* PFNGLDISPATCHCOMPUTEPROC)(GLuint, GLuint, GLuint);
typedef void (__stdcall* PFNGLMEMORYBARRIERPROC)(GLbitfield);
typedef void (__stdcall* PFNGLTEXTUREBARRIERPROC)(void);
typedef void (__stdcall* PFNGLUNIFORM2IPROC)(GLint, GLint, GLint);
typedef void (__stdcall* PFNGLBINDIMAGETEXTUREPROC)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);

extern TARTARUS_CORE_API PFNGLGENVERTEXARRAYSPROC glGenVertexArrays;
extern TARTARUS_CORE_API PFNGLBINDVERTEXARRAYPROC glBindVertexArray;
extern TARTARUS_CORE_API PFNGLDELETEVERTEXARRAYSPROC glDeleteVertexArrays;
extern TARTARUS_CORE_API PFNGLGENBUFFERSPROC glGenBuffers;
extern TARTARUS_CORE_API PFNGLBINDBUFFERPROC glBindBuffer;
extern TARTARUS_CORE_API PFNGLBUFFERDATAPROC glBufferData;
extern TARTARUS_CORE_API PFNGLBUFFERSUBDATAPROC glBufferSubData;
extern TARTARUS_CORE_API PFNGLDELETEBUFFERSPROC glDeleteBuffers;
extern TARTARUS_CORE_API PFNGLVERTEXATTRIBPOINTERPROC glVertexAttribPointer;
extern TARTARUS_CORE_API PFNGLVERTEXATTRIBIPOINTERPROC glVertexAttribIPointer;
extern TARTARUS_CORE_API PFNGLENABLEVERTEXATTRIBARRAYPROC glEnableVertexAttribArray;
extern TARTARUS_CORE_API PFNGLCREATESHADERPROC glCreateShader;
extern TARTARUS_CORE_API PFNGLSHADERSOURCEPROC glShaderSource;
extern TARTARUS_CORE_API PFNGLCOMPILESHADERPROC glCompileShader;
extern TARTARUS_CORE_API PFNGLGETSHADERIVPROC glGetShaderiv;
extern TARTARUS_CORE_API PFNGLGETSHADERINFOLOGPROC glGetShaderInfoLog;
extern TARTARUS_CORE_API PFNGLDELETESHADERPROC glDeleteShader;
extern TARTARUS_CORE_API PFNGLCREATEPROGRAMPROC glCreateProgram;
extern TARTARUS_CORE_API PFNGLATTACHSHADERPROC glAttachShader;
extern TARTARUS_CORE_API PFNGLLINKPROGRAMPROC glLinkProgram;
extern TARTARUS_CORE_API PFNGLGETPROGRAMIVPROC glGetProgramiv;
extern TARTARUS_CORE_API PFNGLGETPROGRAMINTERFACEIVPROC glGetProgramInterfaceiv;
extern TARTARUS_CORE_API PFNGLGETPROGRAMRESOURCEIVPROC glGetProgramResourceiv;
extern TARTARUS_CORE_API PFNGLGETPROGRAMINFOLOGPROC glGetProgramInfoLog;
// Optional (GLLoader_Init doesn't fail without them): null means no program binary cache.
extern TARTARUS_CORE_API PFNGLGETPROGRAMBINARYPROC glGetProgramBinary;
extern TARTARUS_CORE_API PFNGLPROGRAMBINARYPROC glProgramBinary;
extern TARTARUS_CORE_API PFNGLPROGRAMPARAMETERIPROC glProgramParameteri;
// GL_ARB_bindless_texture (optional: null without the extension; Renderer/Bindless checks).
typedef GLuint64 (__stdcall* PFNGLGETTEXTUREHANDLEARBPROC)(GLuint);
typedef void (__stdcall* PFNGLMAKETEXTUREHANDLERESIDENTARBPROC)(GLuint64);
typedef void (__stdcall* PFNGLMAKETEXTUREHANDLENONRESIDENTARBPROC)(GLuint64);
typedef GLboolean (__stdcall* PFNGLISTEXTUREHANDLERESIDENTARBPROC)(GLuint64);
extern TARTARUS_CORE_API PFNGLGETTEXTUREHANDLEARBPROC glGetTextureHandleARB;
extern TARTARUS_CORE_API PFNGLMAKETEXTUREHANDLERESIDENTARBPROC glMakeTextureHandleResidentARB;
extern TARTARUS_CORE_API PFNGLMAKETEXTUREHANDLENONRESIDENTARBPROC glMakeTextureHandleNonResidentARB;
extern TARTARUS_CORE_API PFNGLISTEXTUREHANDLERESIDENTARBPROC glIsTextureHandleResidentARB;
extern TARTARUS_CORE_API PFNGLUSEPROGRAMPROC glUseProgram;
extern TARTARUS_CORE_API PFNGLDELETEPROGRAMPROC glDeleteProgram;
extern TARTARUS_CORE_API PFNGLGETUNIFORMLOCATIONPROC glGetUniformLocation;
extern TARTARUS_CORE_API PFNGLISPROGRAMPROC glIsProgram;
extern TARTARUS_CORE_API PFNGLGETACTIVEUNIFORMPROC glGetActiveUniform;
extern TARTARUS_CORE_API PFNGLGETUNIFORMIVPROC glGetUniformiv;
extern TARTARUS_CORE_API PFNGLUNIFORMMATRIX4FVPROC glUniformMatrix4fv;
extern TARTARUS_CORE_API PFNGLUNIFORM2FPROC glUniform2f;
extern TARTARUS_CORE_API PFNGLUNIFORM1IPROC glUniform1i;
extern TARTARUS_CORE_API PFNGLUNIFORM1FPROC glUniform1f;
extern TARTARUS_CORE_API PFNGLUNIFORM3FPROC glUniform3f;
extern TARTARUS_CORE_API PFNGLUNIFORM3FVPROC glUniform3fv;
extern TARTARUS_CORE_API PFNGLUNIFORM1FVPROC glUniform1fv;
extern TARTARUS_CORE_API PFNGLUNIFORM1IVPROC glUniform1iv;
extern TARTARUS_CORE_API PFNGLUNIFORM4FPROC glUniform4f;
extern TARTARUS_CORE_API PFNGLACTIVETEXTUREPROC glActiveTexture;
extern TARTARUS_CORE_API PFNGLGENERATEMIPMAPPROC glGenerateMipmap;
extern TARTARUS_CORE_API PFNGLDRAWELEMENTSPROC glDrawElements;
extern TARTARUS_CORE_API PFNGLDRAWELEMENTSBASEVERTEXPROC glDrawElementsBaseVertex;
extern TARTARUS_CORE_API PFNGLGETATTRIBLOCATIONPROC glGetAttribLocation;
extern TARTARUS_CORE_API PFNGLDETACHSHADERPROC glDetachShader;
extern TARTARUS_CORE_API PFNGLBINDSAMPLERPROC glBindSampler;
extern TARTARUS_CORE_API PFNGLBLENDEQUATIONPROC glBlendEquation;
extern TARTARUS_CORE_API PFNGLBLENDEQUATIONSEPARATEPROC glBlendEquationSeparate;
extern TARTARUS_CORE_API PFNGLBLENDFUNCSEPARATEPROC glBlendFuncSeparate;
extern TARTARUS_CORE_API PFNGLGENFRAMEBUFFERSPROC glGenFramebuffers;
extern TARTARUS_CORE_API PFNGLBINDFRAMEBUFFERPROC glBindFramebuffer;
extern TARTARUS_CORE_API PFNGLFRAMEBUFFERTEXTURE2DPROC glFramebufferTexture2D;
extern TARTARUS_CORE_API PFNGLCHECKFRAMEBUFFERSTATUSPROC glCheckFramebufferStatus;
extern TARTARUS_CORE_API PFNGLDELETEFRAMEBUFFERSPROC glDeleteFramebuffers;
extern TARTARUS_CORE_API PFNGLGENRENDERBUFFERSPROC glGenRenderbuffers;
extern TARTARUS_CORE_API PFNGLBINDRENDERBUFFERPROC glBindRenderbuffer;
extern TARTARUS_CORE_API PFNGLRENDERBUFFERSTORAGEPROC glRenderbufferStorage;
extern TARTARUS_CORE_API PFNGLFRAMEBUFFERRENDERBUFFERPROC glFramebufferRenderbuffer;
extern TARTARUS_CORE_API PFNGLDELETERENDERBUFFERSPROC glDeleteRenderbuffers;
extern TARTARUS_CORE_API PFNGLBLITFRAMEBUFFERPROC glBlitFramebuffer;

// ---- Lighting / HDR overhaul: extended entry points -----------------------------------
extern TARTARUS_CORE_API PFNGLGETSTRINGIPROC glGetStringi;
extern TARTARUS_CORE_API PFNGLBINDBUFFERBASEPROC glBindBufferBase;
extern TARTARUS_CORE_API PFNGLBINDBUFFERRANGEPROC glBindBufferRange;
extern TARTARUS_CORE_API PFNGLDRAWBUFFERSPROC glDrawBuffers;
extern TARTARUS_CORE_API PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC glRenderbufferStorageMultisample;
extern TARTARUS_CORE_API PFNGLTEXIMAGE2DMULTISAMPLEPROC glTexImage2DMultisample;
extern TARTARUS_CORE_API PFNGLCREATEBUFFERSPROC glCreateBuffers;
extern TARTARUS_CORE_API PFNGLNAMEDBUFFERSTORAGEPROC glNamedBufferStorage;
extern TARTARUS_CORE_API PFNGLNAMEDBUFFERSUBDATAPROC glNamedBufferSubData;
extern TARTARUS_CORE_API PFNGLNAMEDBUFFERDATAPROC glNamedBufferData;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYBINDINGDIVISORPROC glVertexArrayBindingDivisor;
extern TARTARUS_CORE_API PFNGLDRAWARRAYSINSTANCEDBASEINSTANCEPROC glDrawArraysInstancedBaseInstance;
extern TARTARUS_CORE_API PFNGLDRAWELEMENTSINSTANCEDPROC glDrawElementsInstanced;
extern TARTARUS_CORE_API PFNGLGETNAMEDBUFFERSUBDATAPROC glGetNamedBufferSubData;
extern TARTARUS_CORE_API PFNGLCREATETEXTURESPROC glCreateTextures;
extern TARTARUS_CORE_API PFNGLTEXTURESTORAGE2DPROC glTextureStorage2D;
extern TARTARUS_CORE_API PFNGLTEXTURESTORAGE3DPROC glTextureStorage3D;
extern TARTARUS_CORE_API PFNGLTEXTURESTORAGE2DMULTISAMPLEPROC glTextureStorage2DMultisample;
extern TARTARUS_CORE_API PFNGLTEXTURESUBIMAGE2DPROC glTextureSubImage2D;
extern TARTARUS_CORE_API PFNGLCOMPRESSEDTEXTURESUBIMAGE2DPROC glCompressedTextureSubImage2D; // #156
extern TARTARUS_CORE_API PFNGLTEXTURESUBIMAGE3DPROC glTextureSubImage3D;
extern TARTARUS_CORE_API PFNGLCOMPRESSEDTEXTURESUBIMAGE3DPROC glCompressedTextureSubImage3D; // the blood / FX texture arrays (BC3, BC5)
extern TARTARUS_CORE_API PFNGLTEXTUREPARAMETERIPROC glTextureParameteri;
extern TARTARUS_CORE_API PFNGLTEXTUREPARAMETERFVPROC glTextureParameterfv;
extern TARTARUS_CORE_API PFNGLGENERATETEXTUREMIPMAPPROC glGenerateTextureMipmap;
extern TARTARUS_CORE_API PFNGLBINDTEXTUREUNITPROC glBindTextureUnit;
extern TARTARUS_CORE_API PFNGLCREATEFRAMEBUFFERSPROC glCreateFramebuffers;
extern TARTARUS_CORE_API PFNGLNAMEDFRAMEBUFFERTEXTUREPROC glNamedFramebufferTexture;
extern TARTARUS_CORE_API PFNGLNAMEDFRAMEBUFFERTEXTURELAYERPROC glNamedFramebufferTextureLayer;
extern TARTARUS_CORE_API PFNGLNAMEDFRAMEBUFFERRENDERBUFFERPROC glNamedFramebufferRenderbuffer;
extern TARTARUS_CORE_API PFNGLNAMEDFRAMEBUFFERDRAWBUFFERSPROC glNamedFramebufferDrawBuffers;
extern TARTARUS_CORE_API PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC glCheckNamedFramebufferStatus;
extern TARTARUS_CORE_API PFNGLBLITNAMEDFRAMEBUFFERPROC glBlitNamedFramebuffer;
extern TARTARUS_CORE_API PFNGLCLEARNAMEDFRAMEBUFFERFVPROC glClearNamedFramebufferfv;
extern TARTARUS_CORE_API PFNGLCREATEVERTEXARRAYSPROC glCreateVertexArrays;
extern TARTARUS_CORE_API PFNGLENABLEVERTEXARRAYATTRIBPROC glEnableVertexArrayAttrib;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYATTRIBFORMATPROC glVertexArrayAttribFormat;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYATTRIBIFORMATPROC glVertexArrayAttribIFormat;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYATTRIBBINDINGPROC glVertexArrayAttribBinding;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYVERTEXBUFFERPROC glVertexArrayVertexBuffer;
extern TARTARUS_CORE_API PFNGLVERTEXARRAYELEMENTBUFFERPROC glVertexArrayElementBuffer;
extern TARTARUS_CORE_API PFNGLDISPATCHCOMPUTEPROC glDispatchCompute;
extern TARTARUS_CORE_API PFNGLMEMORYBARRIERPROC glMemoryBarrier;
extern TARTARUS_CORE_API PFNGLTEXTUREBARRIERPROC glTextureBarrier;
extern TARTARUS_CORE_API PFNGLBINDIMAGETEXTUREPROC glBindImageTexture;
extern TARTARUS_CORE_API PFNGLUNIFORM2IPROC glUniform2i;

// GPU timer queries — Profiler's GPU-side timing (#197).
typedef void (__stdcall* PFNGLGENQUERIESPROC)(GLsizei, GLuint*);
typedef void (__stdcall* PFNGLDELETEQUERIESPROC)(GLsizei, const GLuint*);
typedef void (__stdcall* PFNGLBEGINQUERYPROC)(GLenum, GLuint);
typedef void (__stdcall* PFNGLENDQUERYPROC)(GLenum);
typedef void (__stdcall* PFNGLGETQUERYOBJECTIVPROC)(GLuint, GLenum, GLint*);
typedef void (__stdcall* PFNGLGETQUERYOBJECTUI64VPROC)(GLuint, GLenum, GLuint64*);
extern TARTARUS_CORE_API PFNGLGENQUERIESPROC glGenQueries;
extern TARTARUS_CORE_API PFNGLDELETEQUERIESPROC glDeleteQueries;
extern TARTARUS_CORE_API PFNGLBEGINQUERYPROC glBeginQuery;
extern TARTARUS_CORE_API PFNGLENDQUERYPROC glEndQuery;
extern TARTARUS_CORE_API PFNGLGETQUERYOBJECTIVPROC glGetQueryObjectiv;
extern TARTARUS_CORE_API PFNGLGETQUERYOBJECTUI64VPROC glGetQueryObjectui64v;
// GPU-driven draws (InstanceBatch.h, MeshArena.h): meshes at a base vertex of shared buffers, many draws per call.
#define GL_STREAM_DRAW 0x88E0
#define GL_DRAW_INDIRECT_BUFFER 0x8F3F
#define GL_COMMAND_BARRIER_BIT 0x00000040
typedef void (__stdcall* PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC)(GLenum, GLsizei, GLenum, const void*, GLsizei, GLint);
typedef void (__stdcall* PFNGLMULTIDRAWELEMENTSINDIRECTPROC)(GLenum, GLenum, const void*, GLsizei, GLsizei);
extern TARTARUS_CORE_API PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC glDrawElementsInstancedBaseVertex;
extern TARTARUS_CORE_API PFNGLMULTIDRAWELEMENTSINDIRECTPROC glMultiDrawElementsIndirect;
typedef void (__stdcall* PFNGLDRAWARRAYSINDIRECTPROC)(GLenum, const void*);
extern TARTARUS_CORE_API PFNGLDRAWARRAYSINDIRECTPROC glDrawArraysIndirect; // GrassRenderer
// Viewport arrays (GL 4.1): the sun's layered cascades scissor each layer on its own (CascadedShadowMap).
typedef void (__stdcall* PFNGLVIEWPORTINDEXEDFPROC)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (__stdcall* PFNGLSCISSORINDEXEDPROC)(GLuint, GLint, GLint, GLsizei, GLsizei);
extern TARTARUS_CORE_API PFNGLVIEWPORTINDEXEDFPROC glViewportIndexedf;
extern TARTARUS_CORE_API PFNGLSCISSORINDEXEDPROC glScissorIndexed;
// Timestamp queries nest, unlike GL_TIME_ELAPSED (#147 GPU profiler).
typedef void (__stdcall* PFNGLQUERYCOUNTERPROC)(GLuint, GLenum);
extern TARTARUS_CORE_API PFNGLQUERYCOUNTERPROC glQueryCounter;

// Async pixel readback (PBO) — adaptive HUD contrast sampling without a GPU stall (#178).
typedef void* (__stdcall* PFNGLMAPNAMEDBUFFERPROC)(GLuint, GLenum);
typedef GLboolean (__stdcall* PFNGLUNMAPNAMEDBUFFERPROC)(GLuint);
extern TARTARUS_CORE_API PFNGLMAPNAMEDBUFFERPROC glMapNamedBuffer;
typedef void* (__stdcall* PFNGLMAPNAMEDBUFFERRANGEPROC)(GLuint, GLintptr, GLsizeiptr, GLbitfield);
extern TARTARUS_CORE_API PFNGLMAPNAMEDBUFFERRANGEPROC glMapNamedBufferRange;
extern TARTARUS_CORE_API PFNGLUNMAPNAMEDBUFFERPROC glUnmapNamedBuffer;

// Fence sync + buffer-to-buffer copy — deferred cluster-overflow readback (PERF-203).
typedef void (__stdcall* PFNGLCOPYNAMEDBUFFERSUBDATAPROC)(GLuint, GLuint, GLintptr, GLintptr, GLsizeiptr);
typedef GLsync (__stdcall* PFNGLFENCESYNCPROC)(GLenum, GLbitfield);
typedef GLenum (__stdcall* PFNGLCLIENTWAITSYNCPROC)(GLsync, GLbitfield, GLuint64);
typedef void (__stdcall* PFNGLDELETESYNCPROC)(GLsync);
extern TARTARUS_CORE_API PFNGLCOPYNAMEDBUFFERSUBDATAPROC glCopyNamedBufferSubData;
extern TARTARUS_CORE_API PFNGLFENCESYNCPROC glFenceSync;
extern TARTARUS_CORE_API PFNGLCLIENTWAITSYNCPROC glClientWaitSync;
extern TARTARUS_CORE_API PFNGLDELETESYNCPROC glDeleteSync;

// GPU-side buffer clear (GL 4.5): zeroing a header that an earlier dispatch may still be reading,
// without an upload (ClusterGrid).
#define GL_R32UI 0x8236
#define GL_RED_INTEGER 0x8D94
typedef void (__stdcall* PFNGLCLEARNAMEDBUFFERSUBDATAPROC)(GLuint, GLenum, GLintptr, GLsizeiptr, GLenum, GLenum, const void*);
extern TARTARUS_CORE_API PFNGLCLEARNAMEDBUFFERSUBDATAPROC glClearNamedBufferSubData;

// Texture-to-texture copy (GL 4.3) - growing the decal texture arrays keeps the resident pages
// without re-decoding them (DecalTextureArrays).
typedef void (__stdcall* PFNGLCOPYIMAGESUBDATAPROC)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint,
                                                    GLint, GLint, GLsizei, GLsizei, GLsizei);
extern TARTARUS_CORE_API PFNGLCOPYIMAGESUBDATAPROC glCopyImageSubData;
// GL 4.5: a region of a texture read back (decompressed when asked for an uncompressed format) - the runtime decals'
// maps re-packed from the Knife libraries (BloodRenderer::KnifeMaps).
typedef void (__stdcall* PFNGLGETTEXTURESUBIMAGEPROC)(GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum,
                                                      GLsizei, void*);
extern TARTARUS_CORE_API PFNGLGETTEXTURESUBIMAGEPROC glGetTextureSubImage;
// The Graffiti Designer's compositor (src/Graffiti/GraffitiCompositor.cpp): immutable 2D storage,
// per-attachment blending and clears, instanced splats, and PBO readback of the bake.
#ifndef GL_TRIANGLE_STRIP
#define GL_TRIANGLE_STRIP 0x0005
#endif
#ifndef GL_PACK_ALIGNMENT
#define GL_PACK_ALIGNMENT 0x0D05
#endif
#ifndef GL_COLOR
#define GL_COLOR 0x1800
#endif
extern "C" {
void __stdcall glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels);
void __stdcall glTexParameterfv(GLenum target, GLenum pname, const GLfloat* params);
void __stdcall glReadBuffer(GLenum mode);
void __stdcall glFlush(void);
}
typedef void (__stdcall* PFNGLTEXSTORAGE2DPROC)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void (__stdcall* PFNGLCLEARBUFFERFVPROC)(GLenum, GLint, const GLfloat*);
typedef void (__stdcall* PFNGLVERTEXATTRIBDIVISORPROC)(GLuint, GLuint);
typedef void (__stdcall* PFNGLBLENDFUNCIPROC)(GLuint, GLenum, GLenum);
typedef void (__stdcall* PFNGLDRAWARRAYSINSTANCEDPROC)(GLenum, GLint, GLsizei, GLsizei);
typedef void* (__stdcall* PFNGLMAPBUFFERRANGEPROC)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
typedef GLboolean (__stdcall* PFNGLUNMAPBUFFERPROC)(GLenum);
typedef void (__stdcall* PFNGLUNIFORM1UIPROC)(GLint, GLuint);
typedef void (__stdcall* PFNGLUNIFORM4IVPROC)(GLint, GLsizei, const GLint*);
typedef void (__stdcall* PFNGLCLEARTEXIMAGEPROC)(GLuint, GLint, GLenum, GLenum, const void*);
extern TARTARUS_CORE_API PFNGLTEXSTORAGE2DPROC glTexStorage2D;
extern TARTARUS_CORE_API PFNGLCLEARBUFFERFVPROC glClearBufferfv;
extern TARTARUS_CORE_API PFNGLVERTEXATTRIBDIVISORPROC glVertexAttribDivisor;
extern TARTARUS_CORE_API PFNGLBLENDFUNCIPROC glBlendFunci; // behind the render-state shadow's back: GLStateShadow_Invalidate() after
extern TARTARUS_CORE_API PFNGLDRAWARRAYSINSTANCEDPROC glDrawArraysInstanced;
extern TARTARUS_CORE_API PFNGLMAPBUFFERRANGEPROC glMapBufferRange;
extern TARTARUS_CORE_API PFNGLUNMAPBUFFERPROC glUnmapBuffer;
extern TARTARUS_CORE_API PFNGLUNIFORM1UIPROC glUniform1ui;
extern TARTARUS_CORE_API PFNGLUNIFORM4IVPROC glUniform4iv;     // the live GI's voxel clipmap origins
extern TARTARUS_CORE_API PFNGLCLEARTEXIMAGEPROC glClearTexImage; // GL 4.4: the live GI's voxel volumes start empty

// Call once after a GL context is current (e.g. right after glfwMakeContextCurrent).
bool GLLoader_Init();

// --- Render-state shadow ----------------------------------------------------------------------
// A threaded driver (NVIDIA's) answers every glGet* / glIsEnabled by making the calling thread
// wait until its worker has drained everything queued so far; the save/restore reads scattered
// through the renderer cost ~20% of a Sandbox frame that way. The state they ask about is tracked
// here as the engine sets it, so those reads are answered without the driver, and a set that
// changes nothing is dropped. The GL names below route through it in every engine file. Code that
// changes GL state behind its back and leaves it changed must call GLStateShadow_Invalidate()
// after; the next read of each value then asks the driver once. (Dear ImGui's backend has its own
// loader but puts back everything it changes - EditorLayer::EndFrame.)
namespace glshadow {
void __stdcall Viewport(GLint x, GLint y, GLsizei w, GLsizei h);
void __stdcall Enable(GLenum cap);
void __stdcall Disable(GLenum cap);
GLboolean __stdcall IsEnabled(GLenum cap);
void __stdcall DepthFunc(GLenum func);
void __stdcall DepthMask(GLboolean flag);
void __stdcall CullFace(GLenum mode);
void __stdcall BlendFunc(GLenum src, GLenum dst);
void __stdcall BlendFuncSeparate(GLenum srcRgb, GLenum dstRgb, GLenum srcA, GLenum dstA);
void __stdcall BindFramebuffer(GLenum target, GLuint framebuffer);
void __stdcall DeleteFramebuffers(GLsizei n, const GLuint* framebuffers);
void __stdcall GetIntegerv(GLenum pname, GLint* data);
void __stdcall GetBooleanv(GLenum pname, GLboolean* data);
}
void GLStateShadow_Invalidate();

#ifndef TARTARUS_GL_NO_STATE_SHADOW
#define glViewport glshadow::Viewport
#define glEnable glshadow::Enable
#define glDisable glshadow::Disable
#define glIsEnabled glshadow::IsEnabled
#define glDepthFunc glshadow::DepthFunc
#define glDepthMask glshadow::DepthMask
#define glCullFace glshadow::CullFace
#define glBlendFunc glshadow::BlendFunc
#define glBlendFuncSeparate glshadow::BlendFuncSeparate
#define glBindFramebuffer glshadow::BindFramebuffer
#define glDeleteFramebuffers glshadow::DeleteFramebuffers
#define glGetIntegerv glshadow::GetIntegerv
#define glGetBooleanv glshadow::GetBooleanv
#endif
