/*
 * /usr/libexec/mondrian-gl.dylib: an OpenGL ES implementation behind iOS's EAGLContext, inside
 * the window server. mondrian_inject.c (inserted into backboardd, tools/gpu/mondrian_inject.c)
 * loads this file with dlopen() and then hooks CoreAnimation's own GLES renderer. Ported from a
 * working Adreno 610 port of the same iOS 16.7.16 userland (ios-topaz) to the Adreno 730 here:
 * the names say Mondrian, the numbers for this build are in mondrian_offsets.h, and the library
 * behind the gl* functions is Mesa's OSMesa (tools/gpu/gl_osmesa.c).
 *
 * NOT YET RUN ON HARDWARE. It compiles for iOS 16 arm64; no part of it has been loaded into a
 * window server on this phone.
 *
 * CoreAnimation's render server draws with Metal, or else with OpenGL ES, or else with its own
 * software rasterizer (CA::WindowServer::EAGLServer::renderer()). For OpenGL ES it makes an
 * EAGLContext of API 3 and asks six things of it, all of which are replaced here:
 *
 *   -initWithAPI:properties:   ours makes a context of the OpenGL ES library behind us
 *   -API                       3
 *   -setParameter:to:          noted
 *   -getMacroContextPrivate    a table of functions, called as entry(table[0], arguments...) at
 *                              the offsets of iOS's own OpenGLES (tools/gpu/eagl_slots.txt);
 *                              ours is made by tools/gpu/mkeagl.py from that file: each entry
 *                              counts the call and passes it on, except the ones written by
 *                              hand below (my_gl...)
 *   -texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:
 *                              the texture bound to `target` is to show what the IOSurface holds
 *   -attachImage:toCoreSurface:invertedRender:
 *                              the texture bound to the target ("image") is to BE the IOSurface:
 *                              what is drawn into it (it becomes a framebuffer's colour
 *                              attachment) is the screen; or it is a picture to be shown
 *
 * A GPU's driver does the last two by using the IOSurface's memory as the texture's, and so it
 * is done here where the library can (mondrian_gl_surface_texture(); surface_shared()): nothing
 * is copied, and a frame's end waits for the GPU. Where it cannot (a software driver, a surface
 * the GPU cannot address, a picture to be turned over) the texture is an ordinary one, filled
 * from the IOSurface when that has changed (its seed) and read back into it when a frame ends
 * (glFlush, glFinish), with nothing but OpenGL ES calls. Either way this file does not know
 * what draws: the library is reached through its gl* functions and the functions of mondrian_gl.h.
 *
 * Where CoreAnimation relies on iOS's library being what it is, this stands in between:
 * blue-first pixels into a texture called GL_RGBA (internal_format()), shaders that read
 * textures at coordinates in pixels (my_glShaderSource()), and draws made with no program
 * (plain_draw_begin()).
 *
 * What CoreAnimation asks of OpenGL ES is written down as it goes (the log lines "mondrian-gl:"):
 * strings and limits it reads, texture formats and sizes, calls and triangles per frame. More
 * with the kernel's boot-args: gltrace=FIRST-LAST writes down every call of those frames (lines
 * "gl:"; with each draw what it is made of -- the texture, the first corners -- and after it a
 * pixel or two of the framebuffer; gltrace_lit=1: and how much of the framebuffer is not black);
 * gltrace_at=SECONDS does so for the first frame that long after the window server started,
 * gltrace_draws=N for the first frame after one of N draws, gltrace_function=N[,K] for the frame
 * after the Kth draw CoreAnimation makes of its function N with no program, gltrace_frames=N for
 * N frames from any of them on; gltrace_place=X0,Y0,X1,Y1 writes down, of those frames, only the draws whose corners
 * reach into that rectangle, a line each (lines "gl-at:"; writing everything down is slow, and a
 * window server that is slow draws other frames), gltrace_look=1 adds the pixel each of them
 * left in the middle of itself; glcensus=1 keeps count of the draws CoreAnimation makes with no
 * program and of the functions it asks for in vain (see census_draw()); glshaders=1 writes down
 * the text of every shader, glshow=TEXTURE puts that texture over the corner of the picture, glplain=0 leaves the
 * draws without a program alone, glicon=0 reads a shown 32-bit surface with no pixel format as opacity-first instead
 * of blue-first (see icon_order: the home screen's icons come that way), glcopy=1 copies every IOSurface as if the
 * library could not share one, glwait=1 waits for the GPU at the end of every frame and glwait=0 never (see
 * wait_for_frames), glfetch=0 keeps EXT_shader_framebuffer_fetch from CoreAnimation (see
 * fetch_offered), glgroup=0 leaves vibrant layers inside groups as they were (see group_draw_begin()), glprecision=0 leaves the shaders' "lowp" and "mediump" as they are (see all_highp), glenv=NAME=VALUE puts that into the environment for the library to find
 * (its own switches: FD_MESA_DEBUG=sysmem, say), vblur=0 blurs nothing whose radius varies and
 * vblur=2 paints such blurs by their masks instead (see vblur_on), glfunc66=0 and glfunc61=0 leave
 * CoreAnimation's luma boost and EDR scale undrawn (see luma_boost_fragment), glframes=1 writes a
 * line for every frame (see frame_end()).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <pthread.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <fcntl.h>

#include "mondrian_gl.h"
#include "mondrian_offsets.h"

/* ---- OpenGL ES: the types, the few names used here, the library's functions --------------------- */

typedef unsigned int GLenum, GLbitfield, GLuint;
typedef int GLint, GLsizei, GLfixed, GLclampx;
typedef unsigned char GLboolean, GLubyte;
typedef signed char GLbyte;
typedef short GLshort;
typedef unsigned short GLushort, GLhalf;
typedef float GLfloat, GLclampf;
typedef double GLdouble, GLclampd;
typedef char GLchar;
typedef void GLvoid;
typedef long GLintptr, GLsizeiptr;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;
typedef void *GLeglImageOES;
typedef void (*GLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
typedef GLDEBUGPROC GLDEBUGPROCKHR;

#define GL_TRIANGLES                    0x0004
#define GL_TRIANGLE_STRIP               0x0005
#define GL_TRIANGLE_FAN                 0x0006
#define GL_UNPACK_ROW_LENGTH            0x0cf2
#define GL_UNPACK_ALIGNMENT             0x0cf5
#define GL_PACK_ROW_LENGTH              0x0d02
#define GL_PACK_ALIGNMENT               0x0d05
#define GL_TEXTURE_2D                   0x0de1
#define GL_UNSIGNED_BYTE                0x1401
#define GL_RGBA                         0x1908
#define GL_VENDOR                       0x1f00
#define GL_RENDERER                     0x1f01
#define GL_VERSION                      0x1f02
#define GL_EXTENSIONS                   0x1f03
#define GL_TEXTURE_BINDING_2D           0x8069
#define GL_TEXTURE_WIDTH                0x1000
#define GL_TEXTURE_HEIGHT               0x1001
#define GL_TEXTURE_INTERNAL_FORMAT      0x1003
#define GL_BGRA                         0x80e1
#define GL_INFO_LOG_LENGTH              0x8b84
#define GL_COMPILE_STATUS               0x8b81
#define GL_LINK_STATUS                  0x8b82
#define GL_SHADING_LANGUAGE_VERSION     0x8b8c
#define GL_FRAGMENT_SHADER              0x8b30
#define GL_TEXTURE                      0x1702
#define GL_READ_FRAMEBUFFER             0x8ca8
#define GL_DRAW_FRAMEBUFFER             0x8ca9
#define GL_READ_FRAMEBUFFER_BINDING     0x8caa
#define GL_DRAW_FRAMEBUFFER_BINDING     0x8ca6
#define GL_COLOR_BUFFER_BIT             0x4000
#define GL_NEAREST                      0x2600
#define GL_LINES                        0x0001
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE 0x8cd0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME 0x8cd1
#define GL_COLOR_ATTACHMENT0            0x8ce0
#define GL_FRAMEBUFFER_COMPLETE         0x8cd5
#define GL_FRAMEBUFFER                  0x8d40
#define GL_SYNC_GPU_COMMANDS_COMPLETE   0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT      0x00000001

#define VBLUR_LEVELS    8               /* levels of a blur whose radius varies, the picture itself included */
#define VBLUR_CHAINS    6               /* ... such blurs kept track of at a time */

struct eagl;
static int eagl_tracing;                /* this frame's calls are written down (boot-arg gltrace=FIRST-LAST) */
static int frame_lines;                 /* boot-arg glframes=1: a line for every frame (see frame_end()) */
static int latency_lines;               /* boot-arg touch_lat=1: when every frame began and ended (see frame_end()) */
static uint64_t slow_calls_us;          /* boot-arg glslow=US: a line for every call that takes longer (eagl_leave()) */
static uint64_t call_began_us;          /* (when the call in progress began) */
static uint64_t now_us(void);
static void bind_nothing(struct eagl *e);
static void eagl_trace(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void eagl_trace_floats(const float *values, int count);
static void eagl_enter(struct eagl *e, unsigned offset);
static void eagl_leave(struct eagl *e, unsigned offset);
static long eagl_missing(void *context, unsigned offset, const uint64_t *arguments);
static struct eagl *eagl_resolve(void *context);
#define EAGL_ENTER(context, offset)     eagl_enter(context, offset)
#define EAGL_LEAVE(context, offset)     eagl_leave(context, offset)

#define EAGL_GEN_DECLARATIONS
#include "eagl_gen.h"
#undef EAGL_GEN_DECLARATIONS

static void
say(const char *format, ...)
{
	char line[1024];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

static void
eagl_trace(const char *format, ...)
{
	char line[512] = "gl: ";
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line + 4, sizeof(line) - 4, format, ap) + 4;
	va_end(ap);
	write(2, line, n > (int)sizeof(line) - 1 ? sizeof(line) - 1 : (size_t)n);
}

static void
eagl_trace_floats(const float *values, int count)
{
	char line[512] = "gl:    ";
	int n = 7;

	for (int i = 0; i < count && i < 16 && n < 480; i++) {
		n += snprintf(line + n, sizeof(line) - (size_t)n, " %g", (double)values[i]);
	}
	line[n++] = '\n';
	write(2, line, (size_t)n);
}

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t base;

	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return mach_absolute_time() * base.numer / base.denom / 1000;
}

/* ---- a context -------------------------------------------------------------------------------- */

#define SLOTS           MONDIAN_GL_TABLE_SLOTS   /* entries of the table: more than iOS's has (checked below) */

/* (a vibrant layer inside a group: see group_draw_begin()) */
#define GROUP_TEXTURES  8192
enum { GROUP_NONE, GROUP_FRESH, GROUP_VIBRANT };
struct group_texture {
	uint8_t state;                  /* GROUP_FRESH: cleared, nothing drawn in it since; GROUP_VIBRANT: a vibrant layer's coverage */
	GLfloat colours[20];            /* ... and that layer's colour matrix */
};
static int group_vibrant_on = 1;        /* boot-arg glgroup=0 */
static unsigned group_covered, group_laid, group_flattened;    /* (glframes=1) this frame's */

/* A texture that stands for an IOSurface. */
struct image {
	GLuint texture;
	IOSurfaceRef surface;
	bool target;                    /* drawn into (attachImage) rather than shown (texImageIOSurface) */
	bool invert, drawn;
	bool shared;                    /* the texture is the surface's memory: nothing to copy */
	GLuint mirror;                  /* a texture that is the surface's memory, which the GPU copies the frame into (blit_targets) */
	bool wrapped;                   /* the surface is memory of somebody's with a surface made around it */
	bool alpha_first;               /* its pixels are opacity, blue, green, red in memory: see my_attachImage() */
	int alpha_at;                   /* ... which byte that is of a shown 32-bit surface: -1 none, 0 first, 3 last, -2 ask (icon_order) */
	bool painted;                   /* something has been drawn into it (it is a target in fact, not only in name) */
	unsigned looked;                /* ... the frame in which that memory was last looked at, */
	uint64_t sum;                   /* ... and what it added up to */
	unsigned quiet;                 /* ... how many sums in a row came out the same */
	bool sub_ok;                    /* ... refilled with glTexSubImage2D (until that fails) */
	bool dirty_box;                 /* glblitbox: writes since the last blit, one union rectangle */
	GLint dirty[4];                 /* x0, y0, x1, y1 (exclusive) in framebuffer pixels */
	GLenum to, internal, format, type;
	uint32_t plane, seed;
	GLsizei width, height;
};

#define EAGL_SAMPLER_PROGRAMS   128
#define EAGL_SAMPLER_UNITS      8

/* One CoreAnimation program's sampler uniforms and the units they read. */
struct eagl_sampler_program {
	GLuint program;
	uint8_t count;
	bool unknown;                   /* an array or more than 8 samplers: all bound units */
	GLint loc[EAGL_SAMPLER_UNITS];
	int unit[EAGL_SAMPLER_UNITS];
};

struct eagl {
	void *table[SLOTS];             /* [0] is the context itself: what every entry gets as its first argument */
	id object;                      /* the EAGLContext */
	struct mondrian_gl *gl;
	unsigned long api;
	struct image images[256];
	unsigned image_count;
	GLuint framebuffer;             /* the one bound */
	GLuint colour;                  /* ... and the texture that is its colour attachment (0: none, or no texture) */
	GLuint reader;                  /* a framebuffer of ours, to read a texture back */
	GLuint writer;                  /* ... and one to copy a frame into its surface with (blit_targets) */
	GLuint program;                 /* the one in use, as CoreAnimation has it */
	GLuint plain, lookup;           /* programs of ours for when that is none (plain_draw_begin()) */
	GLuint nothing;                 /* a 1x1 transparent black: what a draw that binds no texture reads */
	unsigned empty_said;
	GLint plain_matrix, plain_textured, lookup_matrix;
	GLuint vibrant, masking;        /* two more: what a colour matrix does to what is behind, and to the layer */
	int blended;                    /* blending is off for such a draw, to be put back after it */
	bool no_vibrant;                /* the first of the two could not be made */
	bool no_masking, no_plain, no_lookup, no_box;   /* ... and neither could these (plain_program() says so) */
	GLint vibrant_matrix, vibrant_colours, masking_matrix, masking_colours;
	GLbitfield unclear;             /* a glClear put off until the next draw (clear_now()), and what it was to be made with */
	GLint unclear_box[4];
	GLfloat unclear_colour[4];
	GLboolean unclear_boxed;
	struct group_texture *groups;   /* CoreAnimation's textures: which are groups with a vibrant layer in them (group_draw_begin()) */
	GLuint group_cover, group_over, group_flat;     /* ... and our programs for them */
	bool group_failed;
	GLint group_cover_matrix, group_cover_texmat, group_over_matrix, group_over_texmat, group_over_colours;
	GLint group_flat_matrix, group_flat_colour;
	GLboolean group_blend;          /* the blending a draw of those had, to be put back after it */
	GLint group_blend_func[4];
	GLuint box;                     /* and one that makes a picture eight times smaller */
	GLint box_matrix, box_places;
	GLuint boost, edr;              /* and one for CoreAnimation's luma boost, one for its EDR scale */
	GLint boost_matrix, boost_numbers, edr_matrix, edr_factors;
	bool no_boost, no_edr, boost_fetch, edr_fetch;
	int blended_ours;               /* blending was set aside for one of those (0: not), to be put back after it */
	GLboolean blended_was;
	GLint blended_func[4];
	GLuint halve, vblur;            /* and two for the blur whose radius varies (vblur_level(), vblur_draw_begin()) */
	GLint halve_texel, vblur_matrix, vblur_radius, vblur_levels, vblur_normalize, vblur_paint;
	struct vblur_chain {
		GLuint picture;         /* CoreAnimation's texture, the first level (0: unused) */
		GLsizei width, height;
		GLuint level[VBLUR_LEVELS], framebuffer[VBLUR_LEVELS];  /* ours, from the second on (index 1 up) */
		GLsizei level_width[VBLUR_LEVELS], level_height[VBLUR_LEVELS];
		int made;               /* how many levels are made of the present picture, the first included */
		unsigned used;          /* the frame it was last used in */
	} chains[VBLUR_CHAINS];
	bool vblur_bound;               /* a draw of ours has textures of its own on units 2 to 5 */
	GLuint written[64];             /* textures drawn into since the last submit (glflushdraws=2) */
	unsigned written_count;
	bool reads_picture;             /* the draw plain_draw_begin() just set up reads the picture it draws into */
	bool picture_read;              /* the last draw read it (fetch_flush()) */
	unsigned fetch_flushes;         /* submits those reads cost (see fetch_flush()) */
	uint64_t fetch_flush_us, fetch_flush_us_all;    /* time inside them, this frame and all */
	uint64_t fetch_flush_max, fetch_flush_max_all;  /* the longest one, this frame and all */
	unsigned fetch_flush_n, fetch_flush_n_all;      /* how many, this frame and all */
	unsigned fetch_cause[5];        /* by cause: program, texture, full, picture, every draw */
	unsigned fetch_cause_all[5];
	unsigned unit;                  /* the texture unit being spoken of */
	GLuint bound[8];                /* the 2D texture bound to each of the first units */
	const GLfloat *matrix;          /* where CoreAnimation keeps the matrix it gives its programs */
	struct {
		const void *pointer;
		GLsizei stride;
		GLint size;
		GLenum type;
	} arrays[8];                    /* the vertex arrays, as given */
	bool in_frame;
	struct {                        /* what the line a frame gets with glframes=1 says (frame_end()) */
		bool taken, boxed;      /* the first draw or clear into the display's picture seen; scissored */
		GLint box[4];
		uint32_t surface;       /* that picture's IOSurface */
		unsigned vrd, vrb, into_display;
		unsigned solid_spans, blended_spans;    /* line draws into it with blending off and on (glyphs' spans) */
		unsigned solid_ends, blended_ends;      /* ... and their lines' ends */
		unsigned other_spans, other_ends;       /* line draws into other targets */
	} line;
	/* a frame's worth */
	unsigned calls, draws, triangles, uploads, clears, last_draws;
	uint64_t upload_bytes, began, attaching, flushing;
	/* everything so far */
	unsigned frames, stat_frames, shaders, programs, errors, shared, refused;
	uint64_t all_calls, all_draws, all_triangles, readback_us, wait_us, attach_us, flush_us, frame_us;
	uint64_t gl_us, gl_t0, frames_on_p, frames_on_e;     /* mondrian: time inside GL calls; the core the frame ended on */
	unsigned most_calls, most_triangles;
	const char *sources[64];        /* the text of the shaders being made, by name modulo this */
	bool fragment[64];              /* ... and which of the two kinds each is */
	bool shader_fetch[64];          /* ... and whether its text reads the picture it draws into */
	GLuint shader_fetch_id[64];     /* ... by this name (the arrays are modulo this) */
	GLuint fetch_programs[128];     /* the programs whose fragment shader reads the picture */
	unsigned fetch_program_count;
	bool program_reads_picture;     /* the program in use is one of those (flush_before_draw()) */
	int fetch_run;                  /* previous draw read the picture (coalesced submits) */
	GLuint dirty_fb[64];            /* framebuffers drawn into since the last submit */
	unsigned dirty_fb_count;
	struct eagl_sampler_program sampler_programs[EAGL_SAMPLER_PROGRAMS];
	unsigned sampler_program_count;
	struct eagl_sampler_program *samplers;  /* the one in use, NULL when not tracked */
	unsigned plain_said;
};

static unsigned trace_first, trace_last;        /* the frames whose calls are written down */
static uint64_t trace_at;                       /* ... or the first frame from this time on (now_us()) */
static unsigned trace_draws;                    /* ... or the first frame after one of so many draws */
static unsigned trace_frames = 1, trace_left;   /* ... and how many frames from there on */
static int trace_lit;                           /* boot-arg gltrace_lit=1: count the lit pixels after every traced draw (slow) */
static int trace_function = -1, trace_function_after = 1;       /* boot-arg gltrace_function=N[,K]: the frames after the Kth draw ... */
static int trace_function_met;                                  /* ... CoreAnimation makes of its function N with no program */
static float trace_place[4];                    /* boot-arg gltrace_place=X0,Y0,X1,Y1: of those frames, only the draws that touch this */
static int trace_placed, trace_placing;         /* ... is set; ... and this frame is one of them */
static int trace_look;                          /* boot-arg gltrace_look=1: ... and what each of them left in the middle of itself */
static float trace_screen[4];                   /* ... or the same rectangle in panel pixels from the top (the place file) */
static int trace_screen_set;                    /* ... which is then tested where the draw lands, not where its corners are */
static int trace_stripes;                       /* ... and the eight pixels it left and the eight it sampled */
static float trace_middle[2];                   /* ... which is here, as CoreAnimation counts */
static int trace_listed;                        /* the draw at hand is one of them */
static int all_shaders;                         /* boot-arg glshaders=1: the text of every shader, not of the first two */
static unsigned dump_program;                   /* ... or, from the shaders file, the one program whose shaders are written down */
static struct group_texture *group_of(struct eagl *e, GLuint texture);
static __thread struct eagl *current;
static bool said_fallback;
/*
 * The one OSMesa context, kept outside the EAGLContext struct. Measured: the
 * struct's gl field reads back zero right after OSMesaMakeCurrent returns, so
 * something in that call (or in the driver behind it) writes over it. The
 * server has one context anyway; eagl_enter falls back to this when the field
 * is gone.
 */
static struct mondrian_gl *the_gl;
static struct eagl shadow_copy;         /* the struct as it was when it was made */
static bool have_shadow;
static bool said_struct_changed;
static unsigned surface_copies;
static unsigned readback_lines;

/* The one OSMesa context. The field in the EAGLContext struct is measured to
 * come back zeroed or poisoned (0xff0000ffff0000ff), so it is never trusted:
 * the server has one context and this is it. */
static struct mondrian_gl *
context_gl(struct eagl *e)
{
	/* The field is never consulted: it has been seen zeroed and holding two
	 * red pixels (0xff0000ffff0000ff), which passes any pointer test. */
	(void)e;
	return the_gl;
}
static struct eagl *contexts[8];
static uint32_t slot_calls[SLOTS];
static uint64_t slot_us[SLOTS];         /* mondrian: time spent in each entry */
static int check_errors = 1;            /* ask the library for an error after every call (the first frames) */
static int share_surfaces = 1;          /* boot-arg glcopy=1: 0 */
/*
 * The order of a shown surface's four bytes when the surface has no pixel format and is 32 bits
 * a pixel: what CoreAnimation made a surface around, a picture somebody drew (the home screen's
 * icons arrive as 192 x 192 surfaces, format 0, 4 bytes a pixel). Not in the surface, and getting
 * it wrong draws nothing at all, because a texture whose alpha is taken from the wrong byte is
 * transparent to premultiplied blending. glicon=0: opacity, blue, green, red -- the order the
 * attached surfaces were measured to have (my_attachImage()). glicon=1 (here): blue, green, red,
 * opacity, premultiplied, what CoreAnimation and ImageIO make of a 32-bit picture; it is read as
 * such by uploading it as GL_BGRA, so nothing is swapped. glicon=2: whichever the surface's own
 * bytes say the opacity is (look_at_surface()), decided again while they are all zero. The lines
 * note_surface() writes say what the bytes were, and draw_reads_icon() what the draws that read
 * them had.
 */
static int icon_order = 1;
/*
 * A frame is not drawn into its surface's memory but into a texture of the library's own, and the
 * GPU copies it into the surface at the frame's end (one blit; the display's driver waits for that
 * submission, as it waited for the frame's last draw). Drawn into the surface's memory directly,
 * frames came out with parts of them missing, every other frame for a while -- Control Center's
 * modules, the home screen's icons -- where CoreAnimation reads the picture it is drawing to draw
 * over it (EXT_shader_framebuffer_fetch, the colour matrix over what is behind: our vibrant program);
 * a texture of the library's own does not show that, as a copy by the processor did not (glcopy=1).
 * Boot-arg glblit=0: the surface's memory, as before.
 */
static int blit_targets = 1;
/*
 * /private/var/vm/mondrian-gl-blitbox holding 1: blit only the union of the
 * scissor/viewport rectangles drawn into a mirrored target since the last
 * blit, instead of the whole canvas. Off by default until the on-glass A/B.
 */
static int blit_box_on;
/*
 * A frame that is handed to the display must have been drawn. The display's driver waits for
 * the GPU itself before it puts a surface on the panel, on a thread of its own, and says so in
 * the registry ("MondrianWaitsForGPU"); the window server is then at its next frame meanwhile.
 * With a driver that does not, the frame is waited for here (glFinish). Boot-arg glwait=1:
 * here in any case; glwait=0: nowhere, to see what the waiting costs (and frames half drawn).
 */
static int wait_for_frames = 1;
static int sync_frames = 1;             /* boot-arg glsync=0 (a test): a frame's end does not push what Mesa holds back (frame_end()) */
/*
 * EXT_shader_framebuffer_fetch -- a fragment shader reads the pixel it is about to write -- is
 * what CoreAnimation draws a number of things with where the library offers it: the shadows
 * under the home screen's labels, when they are of the kind that darkens only what is light,
 * are quads that read the picture and write it back, and a colour matrix over what is there
 * (the Search field's text) is one draw instead of a copy and a draw. Without the extension
 * CoreAnimation does the same with what OpenGL ES always has, at four times the submissions
 * for a home screen. (Mesa's driver for this GPU drew the first triangle of each such quad
 * with pixels of another tile, fragments of other icons under the labels, until it was given a
 * flush before the first draw that reads the picture after one that does not:
 * tools/mesa/mondrian-darwin.patch, fd6_draw.cc.) Boot-arg glfetch=0 keeps the extension from
 * CoreAnimation, to see the difference.
 */
static int fetch_offered = 1;

/*
 * The same switch without a boot argument: a file the host writes with "0" takes
 * the extension away from CoreAnimation at the next start of the window server.
 * "1", or no file, offers it again, so an A/B of the backdrop costs a file and a
 * restart instead of a build and a boot.
 */
static int
switch_file(const char *path)
{
	char first = 0;
	int fd = open(path, O_RDONLY);

	if (fd < 0) {
		return 0;               /* (absent: the switch is off) */
	}
	(void)read(fd, &first, 1);
	(void)close(fd);
	return !(first == '0' || first == 'n');
}

static int
fetch_switch(void)
{
	return switch_file("/private/var/vm/mondrian-gl-fetch") ||
	    access("/private/var/vm/mondrian-gl-fetch", F_OK) != 0;
}


#define GL_SCISSOR_TEST                 0x0c11
#define GL_SCISSOR_BOX                  0x0c10
#define GL_VIEWPORT                     0x0ba2
#define GL_COLOR_CLEAR_VALUE            0x0c22

static const char *eagl_slot_name(unsigned offset);
static void census_report(void);
static int boot_argument(const char *argument);
static void clear_now(struct eagl *e);
static void dirty_mark(struct eagl *e);
static void fetch_flush(struct eagl *e);
static void flush_for(struct eagl *e, unsigned cause);
static int flush_draws;
static void flush_mode_poll(struct eagl *e);
static void blitbox_poll(void);

static void
eagl_enter(struct eagl *e, unsigned offset)
{
	struct mondrian_gl *gl;

	if (e == NULL) {
		return;
	}
	gl = context_gl(e);
	if (gl == NULL) {
		return;
	}
	/*
	 * The field is not repaired here: writing it would hide the corruption
	 * from the reporter in eagl_leave(), which is what names the call that
	 * causes it. Nothing reads it any more (context_gl() returns the global).
	 */
	if (current != e || !mondrian_gl_is_current(gl)) {
		if (!mondrian_gl_make_current(gl)) {
			say("mondrian-gl: the context cannot be made this thread's\n");
		}
		current = e;
	}
	slot_calls[offset / 8]++;
	e->calls++;
	e->gl_t0 = now_us();
	if (slow_calls_us != 0) {
		call_began_us = e->gl_t0;
	}
}

static bool said_gl_corrupt;

static void
eagl_leave(struct eagl *e, unsigned offset)
{
	GLenum error;

	if (the_gl != NULL && e != NULL && e->gl != the_gl) {
		if (!said_gl_corrupt) {
			said_gl_corrupt = true;
			say("mondrian-gl: %s left gl %p (should be %p)\n",
			    eagl_slot_name(offset), (void *)e->gl,
			    (void *)the_gl);
		}
		e->gl = the_gl;
	}
	if (check_errors && offset != 0x338 && (error = glGetError()) != 0) {
		if (e->errors++ < 60) {
			say("mondrian-gl: %s: error %#x\n", eagl_slot_name(offset), error);
		}
	}
	{
		uint64_t dt = now_us() - e->gl_t0;
		if (e->in_frame) {
			e->gl_us += dt;
		}
		slot_us[offset / 8] += dt;
	}
	if (slow_calls_us != 0) {
		uint64_t now = now_us();

		/* "tl: slow NAME US at US, frame N": a call that took long, and when it ended (tools/frames.py) */
		if (now - call_began_us >= slow_calls_us) {
			say("tl: slow %s %llu at %llu, frame %u%s\n", eagl_slot_name(offset), now - call_began_us, now, e->frames + 1,
			    e->in_frame ? "" : " (before its first draw)");
		}
	}
}

/* An entry the library has no function for: say so, once an entry. */
static long
eagl_missing(void *context, unsigned offset, const uint64_t *arguments)
{
	struct eagl *e = eagl_resolve(context);

	eagl_enter(e, offset);
	if (slot_calls[offset / 8] == 1) {
		say("mondrian-gl: CALLED AND NOT THERE: entry %#x, %s:"
		    " %#x %#x %#x %#x %#x %#x\n", offset, eagl_slot_name(offset),
		    (unsigned)arguments[0], (unsigned)arguments[1],
		    (unsigned)arguments[2], (unsigned)arguments[3],
		    (unsigned)arguments[4], (unsigned)arguments[5]);
	}
	return 0;
}

/*
 * The context a call belongs to. CoreAnimation normally passes table[0], which
 * is the struct itself, but it also calls entries with its own macro-context
 * pointer (measured: a call whose argument was not one of ours, so every field
 * read as zero and glCreateShader went to Mesa's no-op dispatch). Match what
 * we were given; if it is not a context we know, use the most recent live one
 * and say so once.
 */
static struct eagl *
eagl_resolve(void *context)
{
	struct eagl *fallback = NULL;

	for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
		if (contexts[i] != NULL &&
		    (contexts[i] == (struct eagl *)context ||
		    contexts[i]->object == (id)context)) {
			if (contexts[i]->gl == NULL && !said_fallback) {
				said_fallback = true;
				say("mondrian-gl: argument %p matched context %u (%p, object %p) with no library\n",
				    context, i, (void *)contexts[i],
				    (void *)contexts[i]->object);
			}
			return contexts[i];
		}
		if (contexts[i] != NULL && context_gl(contexts[i]) != NULL) {
			fallback = contexts[i];
		}
	}
	if (fallback != NULL && !said_fallback) {
		said_fallback = true;
		say("mondrian-gl: entry called with %p, not a context: using %p\n",
		    context, (void *)fallback);
	}
	return fallback;
}

static struct eagl *
context_of(id object)
{
	for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
		if (contexts[i] != NULL && contexts[i]->object == object) {
			return contexts[i];
		}
	}
	return NULL;
}

/* ---- what CoreAnimation asks for: kept for the summary ------------------------------------------- */

struct format_use {
	GLenum internal, format, type;
	unsigned count, widest, tallest;
	const char *how;
};
static struct format_use formats[48];
static unsigned widest_texture, tallest_texture;

static void
note_format(const char *how, GLenum internal, GLenum format, GLenum type, GLsizei width, GLsizei height)
{
	struct format_use *use = NULL;

	for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
		if (formats[i].count == 0 || (formats[i].how == how && formats[i].internal == internal &&
		    formats[i].format == format && formats[i].type == type)) {
			use = &formats[i];
			break;
		}
	}
	if ((unsigned)width > widest_texture) {
		widest_texture = (unsigned)width;
	}
	if ((unsigned)height > tallest_texture) {
		tallest_texture = (unsigned)height;
	}
	if (use == NULL) {
		return;
	}
	if (use->count++ == 0) {
		use->how = how;
		use->internal = internal;
		use->format = format;
		use->type = type;
		say("mondrian-gl: a new kind of texture: %s, internal format %#x, format %#x, type %#x, %d x %d\n", how, internal,
		    format, type, width, height);
	}
	if ((unsigned)width > use->widest) {
		use->widest = (unsigned)width;
	}
	if ((unsigned)height > use->tallest) {
		use->tallest = (unsigned)height;
	}
}

static void
summary(struct eagl *e)
{
	unsigned frames = e->stat_frames ? e->stat_frames : 1;

	say("mondrian-gl: after %u frames: %llu calls, %llu draws and %llu triangles a frame on average; the most in one: "
	    "%u calls, %u triangles; %llu us a frame, of which %llu handing the commands on, %llu waiting for the picture "
	    "to be drawn and %llu copying it out, and before each %llu making textures of IOSurfaces; %u IOSurfaces were "
	    "the textures' memory, %u had to be copied; %u shaders, %u programs; biggest texture %u x %u; %u errors\n",
	    e->stat_frames, e->all_calls / frames, e->all_draws / frames, e->all_triangles / frames, e->most_calls,
	    e->most_triangles, e->frame_us / frames, e->flush_us / frames, e->wait_us / frames, e->readback_us / frames,
	    e->attach_us / frames, e->shared, e->refused, e->shaders, e->programs, widest_texture, tallest_texture, e->errors);
	{
		/* mondrian profile: inside GL calls (Mesa) vs. the rest of the frame (CoreAnimation), cores, top entries */
		unsigned top[5] = { 0, 0, 0, 0, 0 };
		for (unsigned i = 0; i < SLOTS; i++) {
			for (unsigned k = 0; k < 5; k++) {
				if (slot_us[i] > slot_us[top[k]]) {
					memmove(top + k + 1, top + k, (4 - k) * sizeof(top[0]));
					top[k] = i;
					break;
				}
			}
		}
		say("mondrian-gl: profile: %llu us a frame in GL calls, %llu outside them; frames ended on big cores %llu, little %llu; "
		    "most time: %s %llu, %s %llu, %s %llu, %s %llu, %s %llu us\n", e->gl_us / frames, (e->frame_us - e->gl_us) / frames,
		    e->frames_on_p, e->frames_on_e, eagl_slot_name(top[0] * 8), slot_us[top[0]], eagl_slot_name(top[1] * 8),
		    slot_us[top[1]], eagl_slot_name(top[2] * 8), slot_us[top[2]], eagl_slot_name(top[3] * 8), slot_us[top[3]],
		    eagl_slot_name(top[4] * 8), slot_us[top[4]]);
	}
	if (e->fetch_flush_n_all != 0) {
		unsigned n = (e->fetch_flush_n_all + frames / 2) / frames;
		unsigned by_program = (e->fetch_cause_all[0] + frames / 2) / frames;
		unsigned by_texture = (e->fetch_cause_all[1] + frames / 2) / frames;
		unsigned by_full = (e->fetch_cause_all[2] + frames / 2) / frames;
		unsigned by_picture = (e->fetch_cause_all[3] + frames / 2) / frames;

		say("mondrian-gl: submits: %u a frame, %llu us a frame inside them, %llu us the longest; causes: program reads the picture %u, texture written since the last submit %u, list full %u, draw after a picture read %u\n",
		    n, e->fetch_flush_us_all / frames, e->fetch_flush_max_all,
		    by_program, by_texture, by_full, by_picture);
	}
	for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]) && formats[i].count; i++) {
		say("mondrian-gl:   textures: %s %#x/%#x/%#x: %u times, up to %u x %u\n", formats[i].how, formats[i].internal,
		    formats[i].format, formats[i].type, formats[i].count, formats[i].widest, formats[i].tallest);
	}
	for (unsigned offset = 8; offset < SLOTS * 8; offset += 8) {
		if (slot_calls[offset / 8]) {
			say("mondrian-gl:   %-28s %u\n", eagl_slot_name(offset), slot_calls[offset / 8]);
		}
	}
}

/* ---- IOSurfaces ----------------------------------------------------------------------------------- */

static struct image *
image_of(struct eagl *e, GLuint texture)
{
	for (unsigned i = 0; i < e->image_count; i++) {
		if (e->images[i].texture == texture) {
			return &e->images[i];
		}
	}
	return NULL;
}

static struct image *
image_new(struct eagl *e, GLuint texture, IOSurfaceRef surface)
{
	struct image *image = image_of(e, texture);

	if (image == NULL) {
		if (e->image_count == sizeof(e->images) / sizeof(e->images[0])) {
			say("mondrian-gl: more textures with IOSurfaces than there is room for\n");
			return NULL;
		}
		image = &e->images[e->image_count++];
	} else {
		if (image->mirror != 0) {
			glDeleteTextures(1, &image->mirror);
		}
		CFRelease(image->surface);
	}
	memset(image, 0, sizeof(*image));
	image->texture = texture;
	image->sub_ok = true;
	image->alpha_at = -1;
	image->surface = (IOSurfaceRef)CFRetain(surface);
	return image;
}

static void
image_forget(struct eagl *e, GLuint texture)
{
	struct image *image = image_of(e, texture);

	if (image != NULL) {
		if (image->mirror != 0) {
			glDeleteTextures(1, &image->mirror);
		}
		CFRelease(image->surface);
		*image = e->images[--e->image_count];
	}
}

/* Apple's OpenGL ES takes blue-first pixels into a texture called GL_RGBA; everybody else's calls the texture so too. */
static GLenum
internal_format(GLenum internal, GLenum format)
{
	return format == GL_BGRA && internal == GL_RGBA ? GL_BGRA : internal;
}

static unsigned
bytes_a_pixel(GLenum format, GLenum type)
{
	unsigned parts = format == GL_RGBA || format == GL_BGRA ? 4 : format == 0x1907 ? 3 :        /* RGB */
	    format == 0x8227 || format == 0x190a ? 2 : 1;                                           /* RG, luminance + alpha */

	switch (type) {
	case GL_UNSIGNED_BYTE:
		return parts;
	case 0x140b: case 0x8d61: case 0x1403:          /* half floats, 16 bits */
		return 2 * parts;
	case 0x1406:                                    /* floats */
		return 4 * parts;
	case 0x8368:                                    /* 2:10:10:10 in a word */
		return 4;
	default:
		return 2;                               /* the packed 16-bit kinds */
	}
}

/*
 * What the bytes of a 32-bit surface are, for the lines and for icon_order=2: of a premultiplied
 * picture the byte that is 255 most often is its opacity. Sampled, up to 65536 pixels, so that a
 * 5 MB poster costs no more than a 16 KB icon.
 */
struct surface_look {
	size_t looked;                  /* pixels counted */
	unsigned zero[4], full[4], other[4];
	unsigned colour;                /* OR of the first three bytes: 0 means not one pixel has a colour */
	uint8_t first[8];               /* the surface's first eight bytes, */
	uint8_t middle[8];              /* ... and eight from its middle */
};

static void
look_at_surface(const uint8_t *base, size_t row, unsigned width, unsigned height, struct surface_look *look)
{
	size_t pixels = (size_t)width * (size_t)height, every = pixels > 65536 ? pixels / 65536 : 1;

	memset(look, 0, sizeof(*look));
	if (base == NULL || width < 4 || height == 0) {
		return;
	}
	memcpy(look->first, base, 8);
	if (height > 1 && row >= 4 * (size_t)width) {
		memcpy(look->middle, base + row * (size_t)(height / 2) + 4 * (size_t)(width / 2), 8);
	}
	for (size_t pixel = 0; pixel < pixels; pixel += every) {
		const uint8_t *at = base + row * (size_t)(pixel / width) + 4 * (size_t)(pixel % width);

		for (unsigned i = 0; i < 4; i++) {
			look->zero[i] += at[i] == 0;
			look->full[i] += at[i] == 255;
			look->other[i] += at[i] != 0 && at[i] != 255;
		}
		look->colour |= (unsigned)at[0] | ((unsigned)at[1] << 8) | ((unsigned)at[2] << 16);
		look->looked++;
	}
}

/* The byte of a picture that is its opacity: the one that is 255 most often (a picture is mostly opaque). -1: no idea. */
static int
opacity_byte(const struct surface_look *look)
{
	int best = -1;

	for (int i = 0; i < 4; i++) {
		if (look->full[i] != 0 && (best < 0 || look->full[i] > look->full[best])) {
			best = i;
		}
	}
	return best;
}

/*
 * A shown surface of somebody else's memory, once per size and a few times over: what its bytes
 * are, and which byte looks like its opacity. The home screen's icons arrive as 192 x 192
 * surfaces with no pixel format and 4 bytes a pixel, never show, and the same bytes tell three
 * different stories apart: every byte 0 is a surface nothing has drawn into (the texture is not
 * the problem, the pixels never got there); 255 in byte 3 of most pixels is blue-first
 * premultiplied BGRA, what icon_order=1 reads it as; 255 in byte 0 is opacity first (icon_order=0).
 * Colour 0 with opacity elsewhere is a picture with nothing but an alpha channel.
 */
static void
note_surface(struct image *image, const uint8_t *base, size_t row)
{
	static struct {
		GLsizei width, height;
		unsigned told;
	} seen[8];
	static unsigned lines;
	struct surface_look look;
	unsigned slot = sizeof(seen) / sizeof(seen[0]), spare = slot, at;

	/*
	 * Every surface with no pixel format (whatever its size: the lock screen's poster was one),
	 * and every shown 32-bit surface of 256 x 256 or less, which is where the icons are. Larger
	 * shown surfaces that have a pixel format are not asked about: there are many of them.
	 */
	if (base == NULL || image->width <= 0 || image->height <= 0 ||
	    (!image->wrapped && (image->width > 256 || image->height > 256))) {
		return;
	}
	for (at = 0; at < sizeof(seen) / sizeof(seen[0]); at++) {
		if (seen[at].told != 0 && seen[at].width == image->width && seen[at].height == image->height) {
			slot = at;
			break;
		}
		if (seen[at].told == 0 && spare == sizeof(seen) / sizeof(seen[0])) {
			spare = at;
		}
	}
	if (slot == sizeof(seen) / sizeof(seen[0])) {
		slot = spare;
	}
	if (slot == sizeof(seen) / sizeof(seen[0]) || lines >= 24) {
		return;
	}
	if (seen[slot].told == 0) {
		seen[slot].width = image->width;
		seen[slot].height = image->height;
	}
	/* (three times: a surface can be empty when it is first shown and filled after) */
	if (++seen[slot].told > 3) {
		return;
	}
	lines++;
	look_at_surface(base, row, (unsigned)image->width, (unsigned)image->height, &look);
	say("mondrian-gl: shown surface %u as texture %u, %d x %d, %zu bytes a row, pixel format %#x, asked as %#x/%#x/%#x, "
	    "opacity byte %d%s: of %zu pixels byte0 0/255/other %u/%u/%u, byte1 %u/%u/%u, byte2 %u/%u/%u, byte3 %u/%u/%u, "
	    "colour or %#x; first %02x %02x %02x %02x %02x %02x %02x %02x, middle %02x %02x %02x %02x %02x %02x %02x %02x\n",
	    IOSurfaceGetID(image->surface), image->texture, image->width, image->height, row,
	    (unsigned)IOSurfaceGetPixelFormat(image->surface), image->internal, image->format, image->type, image->alpha_at,
	    image->alpha_at == 0 ? " (swapped)" : "", look.looked,
	    look.zero[0], look.full[0], look.other[0], look.zero[1], look.full[1], look.other[1], look.zero[2], look.full[2],
	    look.other[2], look.zero[3], look.full[3], look.other[3], look.colour & 0xffffff,
	    look.first[0], look.first[1], look.first[2], look.first[3], look.first[4], look.first[5], look.first[6],
	    look.first[7], look.middle[0], look.middle[1], look.middle[2], look.middle[3], look.middle[4], look.middle[5],
	    look.middle[6], look.middle[7]);
}

/*
 * The textures of the small shown surfaces (the icons): the first draw that reads one of them
 * writes down what it was drawn with (draw_reads_icon()), because a texture that is right and a
 * draw that is clipped or not blended look the same on the screen.
 */
#define ICON_TEXTURES   16
static GLuint icon_textures[ICON_TEXTURES];
static unsigned icon_textures_count;

static void
icon_texture_shown(GLuint texture)
{
	for (unsigned i = 0; i < icon_textures_count; i++) {
		if (icon_textures[i] == texture) {
			return;
		}
	}
	if (icon_textures_count < ICON_TEXTURES) {
		icon_textures[icon_textures_count++] = texture;
	}
}

/*
 * For a surface drawn into (blit_targets): a second texture that is the surface's memory, for the
 * frame to be copied into by the GPU; the texture CoreAnimation draws into stays the library's own.
 * The texture that is bound is bound again after.
 */
static bool
surface_mirrored(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	GLint bound = 0;

	if (!blit_targets || !share_surfaces || !image->target || image->alpha_first ||
	    image->format != GL_BGRA || image->type != GL_UNSIGNED_BYTE || image->plane != 0 ||
	    (size_t)image->width != IOSurfaceGetWidth(surface) || (size_t)image->height != IOSurfaceGetHeight(surface)) {
		return false;
	}
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	glGenTextures(1, &image->mirror);
	glBindTexture(GL_TEXTURE_2D, image->mirror);
	if (!mondrian_gl_surface_texture(context_gl(e), IOSurfaceGetID(surface))) {
		glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
		glDeleteTextures(1, &image->mirror);
		image->mirror = 0;
		return false;
	}
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	e->shared++;
	return true;
}

/*
 * Make a texture, which is bound, of its IOSurface's own memory, if that is what is asked for
 * (the whole of a surface of blue-first pixels, the same way up) and the library can do it.
 */
static bool
surface_shared(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	/*
	 * A shared texture is the surface's own memory, so the two have to agree on
	 * what a pixel is. The lock screen's poster is an L008 surface (one byte a
	 * pixel) that CoreAnimation asks for as a BGRA texture: sharing it made the
	 * shader read four bytes a pixel out of rows that hold one, and the whole
	 * wallpaper came out white (traced: the poster draw leaves 255 255 255 255
	 * where a tint draw of the same frame leaves 18 127 195 255). Refusing here
	 * sends it down the copy path, which uploads it as GL_LUMINANCE.
	 *
	 * A shown 32-bit surface with no pixel format (alpha_at, an icon) is copied too: which byte
	 * of it is opacity is decided by the copy (surface_to_texture()), and a texture that is the
	 * surface's memory cannot be told any order but its own -- and it is worth keeping the two
	 * questions apart in what a frame's log says.
	 */
	unsigned surface_pixel = IOSurfaceGetBytesPerElement(surface);

	if (!share_surfaces || image->invert || image->alpha_first || image->alpha_at != -1 || image->format != GL_BGRA ||
	    image->type != GL_UNSIGNED_BYTE || image->plane != 0 || surface_pixel != 4 ||
	    (size_t)image->width != IOSurfaceGetWidth(surface) ||
	    (size_t)image->height != IOSurfaceGetHeight(surface) ||
	    !mondrian_gl_surface_texture(context_gl(e), IOSurfaceGetID(surface))) {
		e->refused++;
		return false;
	}
	image->shared = true;
	e->shared++;
	return true;
}

/*
 * A surface that is shown goes on being drawn into after the texture has been made of it -- a
 * sign an application draws for one of its layers, a picture CoreAnimation has made a surface
 * around -- and not everybody who draws says so: often no seed moves, and the texture is not
 * made again. A GPU that has the memory itself shows what is there. A copy has to notice: once
 * a frame, when the texture is about to be drawn with, the memory is added up, and copied again
 * if the sum has changed.
 */
/*
 * A still picture is looked at only every eighth frame, phased by its surface
 * id, once it has been unchanged for a while. Big pictures settle sooner:
 * hashing the wallpaper's 11 MB every frame cost 3-4 ms in glBindTexture and
 * a fifth of the drawing thread while browsing (andyleenz/pixel3-ios,
 * eagl.c:805-861, commits a5434091 and 1d0c6239). A change is still noticed
 * within eight frames. `glstill=0` restores the old every-frame comparison.
 */
#define STILL_LOOKS       120
#define STILL_LOOKS_BIG    12
#define STILL_EVERY         8
#define STILL_BIG_BYTES (2u << 20)
static int still_seldom = 1;

static bool
surface_changed(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	size_t size = IOSurfaceGetBytesPerRow(surface) * (size_t)(image->height - 1) +
	    (size_t)image->width * bytes_a_pixel(image->format, image->type);
	const uint8_t *base = IOSurfaceGetBaseAddress(surface);
	uint64_t sum, word;
	unsigned still;

	/*
	 * A texture can be described bigger than its surface (more rows, or more
	 * bytes a pixel than it holds); reading to the described end killed
	 * backboardd with SIGSEGV in pixel3-ios on 2026-11-20.
	 */
	if (size > IOSurfaceGetAllocSize(surface)) {
		size = IOSurfaceGetAllocSize(surface);
	}
	sum = size;
	if (image->looked == e->frames + 1 || base == NULL || IOSurfaceGetPlaneCount(surface) > 0) {
		return false;
	}
	still = size > STILL_BIG_BYTES ? STILL_LOOKS_BIG : STILL_LOOKS;
	if (still_seldom && image->quiet >= still &&
	    (e->frames + IOSurfaceGetID(surface)) % STILL_EVERY != 0) {
		return false;
	}
	image->looked = e->frames + 1;
	for (size_t at = 0; at + 8 <= size; at += 8) {
		memcpy(&word, base + at, 8);
		sum = (sum ^ word) * 0x9e3779b97f4a7c15ull;
		sum ^= sum >> 29;
	}
	if (sum == image->sum) {
		image->quiet += image->quiet < still;
		return false;
	}
	image->sum = sum;
	image->quiet = 0;
	return true;
}

/*
 * A one-shot check of one upload, asked for by a file the host can leave in
 * /private/var/vm (the check unlinks it once it has answered): for a few rows
 * of the picture, the texture's row is compared with the surface's own row at
 * every shift from -64 to +64 pixels, and the shift with the smallest error is
 * printed next to the error at no shift. No shift at every row means the upload
 * put the surface's rows where the surface has them; a best shift of n pixels on
 * row 1 (while row 0 cannot shift) is a row length (or a start offset) that is
 * n pixels out, which on the glass is a backdrop sheared by n pixels a row
 * rather than an error.
 */
static unsigned
row_error(const uint8_t *a, const uint8_t *b, unsigned width, int lag)
{
	unsigned long sum = 0;
	unsigned from = lag > 0 ? 0u : (unsigned)(-lag);
	unsigned to = lag > 0 ? width - (unsigned)lag : width;
	unsigned count = 0;

	for (unsigned x = from; x < to; x++) {
		const uint8_t *pa = a + (size_t)x * 4;
		const uint8_t *pb = b + (size_t)(x + (unsigned)lag) * 4;
		int la = (pa[0] + pa[1] + pa[2]) / 3;
		int lb = (pb[0] + pb[1] + pb[2]) / 3;

		sum += (unsigned long)(la > lb ? la - lb : lb - la);
		count++;
	}
	return count != 0 ? (unsigned)(sum / count) : 0;
}

/* How much a row of the surface changes across: 0 for a flat (empty) one. */
static unsigned
row_spread(const uint8_t *rowbytes, unsigned width)
{
	unsigned low = 255, high = 0;

	for (unsigned x = 0; x < width; x += 7) {
		unsigned lum = (rowbytes[x * 4] + rowbytes[x * 4 + 1] + rowbytes[x * 4 + 2]) / 3;

		if (lum < low) {
			low = lum;
		}
		if (lum > high) {
			high = lum;
		}
	}
	return high - low;
}

/* Four bytes at four quadrant centres: a picture against a blank, without a copy. */
static void
photo_quadrants(const uint8_t *base, size_t row, unsigned width, unsigned height, unsigned pixel, char *out, size_t size)
{
	size_t used = 0;

	if (base == NULL || out == NULL || size == 0) {
		return;
	}
	out[0] = '\0';
	if (pixel == 0 || width < 8 || height < 8) {
		return;
	}
	for (unsigned i = 0; i < 4 && used + 16 < size; i++) {
		unsigned x = (i & 1) ? (3 * width / 4) : (width / 4);
		unsigned y = (i & 2) ? (3 * height / 4) : (height / 4);
		const uint8_t *at = base + row * (size_t)y + (size_t)x * pixel;

		used += (size_t)snprintf(out + used, size - used, "%s%02x%02x%02x%02x", i ? " | " : "", at[0],
		    pixel > 1 ? at[1] : 0, pixel > 2 ? at[2] : 0, pixel > 3 ? at[3] : 0);
	}
}

/*
 * The photograph that never lands.
 *
 * Measured 2026-11-19: the imported picture's file, its asset and PhotoKit's own
 * thumbnail all carry the four coloured quadrants, while the Library tile and the
 * viewer draw black. The surfaces the window server shows for those two sizes
 * (640 x 480 and 800 x 600, no pixel format, created by backboardd) read as all
 * zero the first time they are shown. A surface can legitimately be empty when it
 * is first shown and filled after, so this asks again at every refill, keyed by
 * the surface's seed: the same bytes with a seed that never moves mean nothing
 * ever wrote it, a seed that moves while the bytes stay zero means what wrote it
 * wrote zeros, and colour here means the loss is after the upload.
 */
static void
photo_surface_probe(struct image *image, const uint8_t *base, size_t row, bool planar)
{
	static struct {
		uint32_t id, seed;
	} told[16];
	static unsigned count, lines;
	uint32_t id, seed;
	unsigned pixel = IOSurfaceGetBytesPerElement(image->surface);
	char quadrants[128];

	if (planar || base == NULL || image->width < 320 || image->height < 240 || pixel != 4) {
		return;
	}
	if (access("/private/var/vm/mondrian-glphoto", F_OK) != 0) {
		return;
	}
	id = IOSurfaceGetID(image->surface);
	seed = IOSurfaceGetSeed(image->surface);
	for (unsigned i = 0; i < count; i++) {
		if (told[i].id == id && told[i].seed == seed) {
			return;
		}
	}
	if (count >= sizeof(told) / sizeof(told[0]) || lines >= 24) {
		return;
	}
	told[count].id = id;
	told[count].seed = seed;
	count++;
	lines++;
	photo_quadrants(base, row, (unsigned)image->width, (unsigned)image->height, pixel, quadrants, sizeof(quadrants));
	say("mondrian-gl: photo surface %u, %d x %d, %zu a row, pixel format %#x, seed %u, shown %d drawn %d shared %d: "
	    "quadrants %s\n", id, image->width, image->height, row, (unsigned)IOSurfaceGetPixelFormat(image->surface),
	    seed, image->wrapped, image->target, image->shared, quadrants);
}

static void
upload_check(struct eagl *e, struct image *image, size_t row, const uint8_t *base, unsigned pixel, bool planar)
{
	static GLuint reader;
	static unsigned done;
	GLint read = 0, draw = 0;
	uint8_t *line, *surface;
	unsigned height = (unsigned)image->height;

	if (done >= 2 || planar || pixel != 4 || base == NULL || image->width < 1000 || height < 2000 ||
	    access("/private/var/vm/mondrian-glupload-check", F_OK) != 0) {
		return;
	}
	line = malloc((size_t)image->width * 4);
	surface = malloc((size_t)image->width * 4);
	if (line == NULL || surface == NULL) {
		free(line);
		free(surface);
		return;
	}
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
	if (reader == 0) {
		glGenFramebuffers(1, &reader);
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, reader);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	{
		unsigned const at[3] = { 0, 1, height / 2 };
		unsigned spread = 0;

		for (unsigned i = 0; i < 3; i++) {
			memcpy(surface, base + row * (size_t)at[i], (size_t)image->width * 4);
			if (row_spread(surface, (unsigned)image->width) > spread) {
				spread = row_spread(surface, (unsigned)image->width);
			}
		}
		if (spread < 6) {
			/* an empty picture says nothing: the next upload is asked instead */
			glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
			free(line);
			free(surface);
			return;
		}
		done++;
		(void)unlink("/private/var/vm/mondrian-glupload-check");
		say("mondrian-gl: upload check %d: texture %u from surface %u, %d x %d, %zu bytes a row (UNPACK_ROW_LENGTH was %zu),"
		    " invert %d, format %#x/%#x/%#x\n", done, image->texture, IOSurfaceGetID(image->surface), image->width,
		    image->height, row, row / pixel, (int)image->invert, image->internal, image->format, image->type);
		for (unsigned i = 0; i < 3; i++) {
			int best = 0;
			unsigned best_error = 0, at_zero;

			glReadPixels(0, (GLint)at[i], image->width, 1, 0x1908, GL_UNSIGNED_BYTE, line);
			memcpy(surface, base + row * (size_t)at[i], (size_t)image->width * 4);
			at_zero = row_error(line, surface, (unsigned)image->width, 0);
			best_error = at_zero;
			for (int lag = -64; lag <= 64; lag++) {
				unsigned error;

				if (lag == 0) {
					continue;
				}
				error = row_error(line, surface, (unsigned)image->width, lag);
				if (error < best_error) {
					best_error = error;
					best = lag;
				}
			}
			say("mondrian-gl: upload check %d: row %u (spread %u): best shift %+d, error %u; at no shift %u\n",
			    done, at[i], row_spread(surface, (unsigned)image->width), best, best_error, at_zero);
		}
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	free(line);
	free(surface);
}

static void note_created(GLuint texture, GLsizei width, GLsizei height, GLenum format, GLenum type, unsigned surface_pixel);

/* Fill a texture, which is bound, from its IOSurface, unless it is the surface. */
static void
surface_to_texture(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	bool planar = IOSurfaceGetPlaneCount(surface) > 0;
	size_t row = planar ? IOSurfaceGetBytesPerRowOfPlane(surface, image->plane) : IOSurfaceGetBytesPerRow(surface);
	unsigned pixel = bytes_a_pixel(image->format, image->type);
	GLint row_length = 0, alignment = 4;
	uint8_t *base, *flipped = NULL;
	bool alpha_first = image->alpha_first && !planar && pixel == 4;
	/*
	 * The surface's memory decides how its rows are read, not the format
	 * CoreAnimation asked the texture to have. The lock screen's poster is an
	 * L008 surface -- one byte a pixel, 1536 a row -- uploaded as BGRA:
	 * UNPACK_ROW_LENGTH became 1536/4 = 384 pixels a row, four times the
	 * surface's, and the wallpaper came out white (traced: the draw into the
	 * lock screen leaves 255 255 255 255 where the poster is). One byte a
	 * pixel uploads as GL_LUMINANCE and two as GL_LUMINANCE_ALPHA, which GL
	 * converts into the RGBA storage the texture already has.
	 */
	GLenum up_format = image->format, up_type = image->type;
	unsigned surface_pixel = planar ?
	    IOSurfaceGetBytesPerElementOfPlane(surface, image->plane) : IOSurfaceGetBytesPerElement(surface);

	if (surface_pixel != 0 && surface_pixel != pixel && image->type == GL_UNSIGNED_BYTE) {
		static unsigned told;

		if (surface_pixel == 1) {
			up_format = 0x1909;             /* GL_LUMINANCE */
		} else if (surface_pixel == 2) {
			up_format = 0x190a;             /* GL_LUMINANCE_ALPHA */
		}
		up_type = GL_UNSIGNED_BYTE;
		if (up_format != image->format && told++ < 8) {
			say("mondrian-gl: a surface of %u bytes a pixel is uploaded as %#x, not %#x\n",
			    surface_pixel, up_format, image->format);
		}
	}

	if (image->shared) {
		return;
	}
	if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != 0) {
		say("mondrian-gl: an IOSurface cannot be locked\n");
		return;
	}
	base = planar ? IOSurfaceGetBaseAddressOfPlane(surface, image->plane) : IOSurfaceGetBaseAddress(surface);
	photo_surface_probe(image, base, row, planar);
	/*
	 * A shown 32-bit surface of somebody else's memory (and any of 256 x 256 or less): which of
	 * its bytes is the opacity, decided here (it is not in the surface) before the copy and the
	 * upload, because a texture whose alpha comes from the wrong byte draws nothing at all with
	 * premultiplied blending. And what the bytes were, written down once per size
	 * (note_surface()).
	 */
	if (!planar && pixel == 4 && image->type == GL_UNSIGNED_BYTE && !image->target &&
	    (image->wrapped || (image->width <= 256 && image->height <= 256))) {
		if (image->alpha_at == -2) {
			struct surface_look look;

			look_at_surface(base, row, (unsigned)image->width, (unsigned)image->height, &look);
			if (look.colour != 0) {         /* (an empty surface says nothing: asked again when it is filled) */
				image->alpha_at = opacity_byte(&look) == 0 ? 0 : 3;
			}
		}
		if (image->alpha_at == 0) {
			alpha_first = true;     /* opacity, blue, green, red: swapped into the order the texture was told */
		} else if (image->alpha_at == 3) {
			up_format = GL_BGRA;    /* blue, green, red, opacity: said to the upload instead, nothing to swap */
		}
		note_surface(image, base, row);
	}
	if ((image->invert || alpha_first) && (flipped = calloc(row, (size_t)image->height)) != NULL) {
		for (GLsizei y = 0; y < image->height; y++) {
			const uint8_t *from = base + row * (size_t)(image->invert ? image->height - 1 - y : y);
			uint8_t *to = flipped + row * (size_t)y;
			size_t used = (size_t)image->width * pixel;     /* (the last row may end where its pixels do) */

			if (!alpha_first) {
				memcpy(to, from, used < row ? used : row);
				continue;
			}
			/* opacity, blue, green, red in memory: into the order OpenGL ES was told */
			for (size_t at = 0; at + 4 <= used && at + 4 <= row; at += 4) {
				to[at] = from[at + (image->format == GL_BGRA ? 1 : 3)];
				to[at + 1] = from[at + 2];
				to[at + 2] = from[at + (image->format == GL_BGRA ? 3 : 1)];
				to[at + 3] = from[at];
			}
		}
		base = flipped;
	}
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(row / bytes_a_pixel(up_format, up_type)));
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	/*
	 * Filled again at the same size (BGRA bytes, one plane): into the storage the texture has.
	 * glTexImage2D gave it new storage every time, an 11 MB buffer of the GPU's: 120-145 ms.
	 * (The first try did it for every kind and screens came out green.)
	 */
	GLint had_width = 0, had_height = 0, had_format = 0;
	bool simple = !planar && up_format == image->format && image->format == GL_BGRA &&
	    image->type == GL_UNSIGNED_BYTE && image->to == GL_TEXTURE_2D && image->sub_ok;
	if (simple) {
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &had_width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &had_height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &had_format);
	}
	if (simple && had_width == image->width && had_height == image->height &&
	    had_format == (GLint)internal_format(image->internal, image->format)) {
		static unsigned sub_told;
		while (glGetError() != 0) {
		}
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, image->width, image->height, up_format, up_type, base);
		GLenum error = glGetError();
		if (sub_told++ < 8) {
			say("mondrian-gl: refill %dx%d into its storage (internal %#x): error %#x\n", image->width, image->height,
			    had_format, error);
		}
		if (error != 0) {
			image->sub_ok = false;
			glTexImage2D(image->to, 0, (GLint)internal_format(image->internal, image->format), image->width,
			    image->height, 0, up_format, up_type, base);
		}
	} else {
		glTexImage2D(image->to, 0, (GLint)internal_format(image->internal, image->format), image->width, image->height,
		    0, up_format, up_type, base);
	}
	note_created(image->to, image->width, image->height, up_format, up_type, surface_pixel);
	note_created(image->texture, image->width, image->height, up_format, up_type, surface_pixel);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
	glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
	upload_check(e, image, row, base, pixel, planar);
	if (trace_placing) {
		size_t set[4] = { 0, 0, 0, 0 }, size = row * (size_t)(image->height - 1) + (size_t)image->width * pixel;

		for (size_t at = 0; at < size; at++) {
			set[at & 3] += base[at] != 0;
		}
		say("gl-at: frame %u: texture %u filled from surface %u (pixel format %#x, %d x %d, %zu bytes a row, %zu a pixel by the "
		    "surface, %u by the texture: internal format %#x, format %#x, type %#x): of %zu bytes as they go to the texture, "
		    "not zero: %zu %zu %zu %zu (first, second, third, fourth of every four)\n", e->frames + 1, image->texture,
		    IOSurfaceGetID(surface),
		    (unsigned)IOSurfaceGetPixelFormat(surface), image->width, image->height, row,
		    IOSurfaceGetBytesPerElement(surface), pixel, image->internal, image->format, image->type, size, set[0], set[1],
		    set[2], set[3]);
		if (image->height == 1 && pixel == 2 && image->width >= 16) {
			char entries[200] = "";
			size_t used = 0;

			for (int i = 0; i < 16; i++) {
				size_t at = (size_t)(i * (image->width - 1) / 15) * 2;

				used += (size_t)snprintf(entries + used, sizeof(entries) - used, " %u/%u", base[at], base[at + 1]);
			}
			say("gl-at:     a table; sixteen of its entries, first to last:%s\n", entries);
		}
	}
	IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
	free(flipped);
	image->seed = IOSurfaceGetSeed(surface);
	e->uploads++;
	e->upload_bytes += row * (size_t)image->height;
}

static void
image_dirty_add(struct image *image, GLint x0, GLint y0, GLint x1, GLint y1)
{
	if (x0 < 0) {
		x0 = 0;
	}
	if (y0 < 0) {
		y0 = 0;
	}
	if (x1 > image->width) {
		x1 = image->width;
	}
	if (y1 > image->height) {
		y1 = image->height;
	}
	if (x0 >= x1 || y0 >= y1) {
		return;
	}
	if (!image->dirty_box) {
		image->dirty[0] = x0;
		image->dirty[1] = y0;
		image->dirty[2] = x1;
		image->dirty[3] = y1;
		image->dirty_box = true;
		return;
	}
	if (x0 < image->dirty[0]) {
		image->dirty[0] = x0;
	}
	if (y0 < image->dirty[1]) {
		image->dirty[1] = y0;
	}
	if (x1 > image->dirty[2]) {
		image->dirty[2] = x1;
	}
	if (y1 > image->dirty[3]) {
		image->dirty[3] = y1;
	}
}

/* What has been drawn into a texture, into its IOSurface, unless it is there (frame_end() waits for it). */
static void
target_to_surface(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	size_t row = IOSurfaceGetBytesPerRow(surface);
	uint8_t *base;

	image->drawn = false;
	if (image->mirror != 0) {
		GLint read = 0, draw = 0;

		/* the frame into the surface's memory, by the GPU (blit_targets); upside down if it is drawn so */
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		if (e->reader == 0) {
			glGenFramebuffers(1, &e->reader);
		}
		if (e->writer == 0) {
			glGenFramebuffers(1, &e->writer);
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, e->reader);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, e->writer);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->mirror, 0);
		if (blit_box_on && image->dirty_box) {
			GLint x0 = image->dirty[0], y0 = image->dirty[1], x1 = image->dirty[2], y1 = image->dirty[3];
			GLint dy0 = image->invert ? image->height - y1 : y0;
			GLint dy1 = image->invert ? image->height - y0 : y1;

			glBlitFramebuffer(x0, y0, x1, y1, x0, dy0, x1, dy1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		} else {
			glBlitFramebuffer(0, 0, image->width, image->height, 0, image->invert ? image->height : 0, image->width,
			    image->invert ? 0 : image->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		}
		image->dirty_box = false;
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
		if (IOSurfaceLock(surface, 0, NULL) == 0) {
			IOSurfaceUnlock(surface, 0, NULL);
		}
		return;
	}
	if (image->shared) {
		/* whoever looks at the surface's seed is to see that it has changed */
		if (IOSurfaceLock(surface, 0, NULL) == 0) {
			IOSurfaceUnlock(surface, 0, NULL);
		}
		return;
	}
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
	/*
	 * Never write more rows or columns than the surface has: the texture
	 * CoreAnimation attaches is not always the surface's size, and a
	 * readback past the base address writes over whatever follows it in
	 * the heap (measured: two red pixels landed on the EAGLContext's gl
	 * field and the next shader source aborted in malloc).
	 */
	{
		size_t surface_height = IOSurfaceGetHeight(surface);
		size_t surface_columns = row / 4;
		size_t alloc = IOSurfaceGetAllocSize(surface);
		size_t max_rows = row != 0 ? alloc / row : 0;
		GLsizei rows = image->height;
		GLsizei columns = image->width;

		/*
		 * Three limits, not one: the surface's height, its stride and
		 * what it actually has allocated. CoreAnimation's surfaces have
		 * been seen with a stride and height that do not describe the
		 * allocation, and the write past it lands on the heap next door
		 * (measured: two red pixels on the EAGLContext's fields).
		 */
		if ((size_t)rows > surface_height) {
			rows = (GLsizei)surface_height;
		}
		if ((size_t)rows > max_rows) {
			rows = (GLsizei)max_rows;
		}
		if ((size_t)columns > surface_columns) {
			columns = (GLsizei)surface_columns;
		}
		if (IOSurfaceLock(surface, 0, NULL) == 0) {
			base = IOSurfaceGetBaseAddress(surface);
			if (base != NULL && surface_copies < 6) {
				surface_copies++;
				say("mondrian-gl: surface %ux%u row %zu alloc %zu"
				    " need %zu, base %p ..%p, context %p\n",
				    (unsigned)columns, (unsigned)rows, row, alloc,
				    row * surface_height, (void *)base,
				    (void *)(base + alloc), (void *)e);
			}
			if (base != NULL && rows > 0 && columns > 0) {
				/*
				 * Ask for the pixels in the texture's own
				 * format: Mesa's RGBA8-to-BGRA pack is a
				 * per-pixel conversion. The surface wants
				 * BGRA, so the red and blue bytes are
				 * swapped here, together with the flip when
				 * the image is drawn inverted. The
				 * readback and the copy are timed apart:
				 * "copying out" covered both and a slow
				 * one has to say which it is.
				 */
				bool rgba_texture = image->internal == 0x1908 || image->format == 0x1908;
				bool needs_scratch = image->invert || rgba_texture;
				GLenum pack = rgba_texture ? GL_RGBA : GL_BGRA;
				uint8_t *scratch = needs_scratch ? malloc(row * (size_t)rows) : NULL;
				uint64_t began = now_us(), read_done, took;
				unsigned read_us = 0, copy_us = 0;

				glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)surface_columns);
				glPixelStorei(GL_PACK_ALIGNMENT, 4);
				if (scratch == NULL) {
					glReadPixels(0, 0, columns, rows,
					    GL_BGRA, GL_UNSIGNED_BYTE, base);
				} else {
					glReadPixels(0, 0, columns, rows,
					    pack, GL_UNSIGNED_BYTE, scratch);
				}
				read_done = now_us();
				if (scratch != NULL) {
					for (GLsizei y = 0; y < rows; y++) {
						uint8_t *to = base + row * (size_t)(image->invert ? rows - 1 - y : y);
						const uint8_t *from = scratch + row * (size_t)y;

						if (!rgba_texture) {
							memcpy(to, from, (size_t)columns * 4);
						} else {
							uint32_t *d = (uint32_t *)to;
							const uint32_t *s = (const uint32_t *)from;

							for (GLsizei x = 0; x < columns; x++) {
								uint32_t p = s[x];

								d[x] = (p & 0xff00ff00u) |
								    ((p & 0x00ff0000u) >> 16) |
								    ((p & 0x000000ffu) << 16);
							}
						}
					}
					free(scratch);
				}
				took = now_us() - began;
				read_us = (unsigned)(read_done - began);
				copy_us = (unsigned)(took - (read_done - began));
				if (readback_lines < 8) {
					/*
					 * "base" is read back here, right after
					 * the frame was written into it: a panel
					 * that shows nothing while this says the
					 * pixels are there puts the fault in the
					 * display's own read of the surface.
					 */
					const uint32_t *check = (const uint32_t *)base;
					size_t middle = (size_t)(rows / 2) * (row / 4);

					readback_lines++;
					say("mondrian-gl: readback %ux%u %s invert %d shared %d mirror %u:"
					    " read %u us, copy %u us, total %llu us;"
					    " base 0x%08x and 0x%08x\n",
					    (unsigned)columns, (unsigned)rows,
					    rgba_texture ? "rgba" : "bgra", image->invert,
					    image->shared, image->mirror, read_us, copy_us, took,
					    check[0], check[middle]);
				}
				glPixelStorei(GL_PACK_ROW_LENGTH, 0);
			}
			IOSurfaceUnlock(surface, 0, NULL);
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
}

/*
 * For looking at what is drawn on the way to the picture (boot-arg glshow=TEXTURE): that texture's
 * pixels are put over the top left corner of the picture as it goes out.
 */
static GLuint shown_texture;

static void
show_texture(struct eagl *e, struct image *image)
{
	GLint width = 0, height = 0, bound = 0;
	size_t row = IOSurfaceGetBytesPerRow(image->surface);
	uint8_t *pixels, *base;

	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	glBindTexture(GL_TEXTURE_2D, shown_texture);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	if (width <= 0 || height <= 0 || (pixels = malloc((size_t)width * (size_t)height * 4)) == NULL) {
		return;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shown_texture, 0);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	if (glGetError() == 0 && IOSurfaceLock(image->surface, 0, NULL) == 0) {
		size_t alloc = IOSurfaceGetAllocSize(image->surface);

		base = IOSurfaceGetBaseAddress(image->surface);
		for (GLint y = 0; y < height && y < image->height; y++) {
			size_t columns = (size_t)(width < image->width ? width : image->width);

			if (row * (size_t)y + columns * 4 > alloc) {
				break;
			}
			memcpy(base + row * (size_t)y, pixels + (size_t)y * (size_t)width * 4,
			    columns * 4);
		}
		IOSurfaceUnlock(image->surface, 0, NULL);
	}
	free(pixels);
}

/*
 * How a texture came to be, for the place trace. The question a grey backdrop asks -- is this
 * luminance-and-alpha CoreAnimation's own picture, or a two-byte surface read as one -- cannot be
 * answered from the sampled texture's format alone, because both end up 0x190a.
 */
static struct created_texture {
	GLuint texture;
	GLsizei width, height;
	GLenum format, type;
	unsigned surface_pixel;         /* 0: CoreAnimation handed the pixels over itself */
} created[512];
static unsigned created_at;

static void
note_created(GLuint texture, GLsizei width, GLsizei height, GLenum format, GLenum type, unsigned surface_pixel)
{
	unsigned at = created_at++ % (unsigned)(sizeof(created) / sizeof(created[0]));

	if (texture == 0) {
		return;
	}
	created[at].texture = texture;
	created[at].width = width;
	created[at].height = height;
	created[at].format = format;
	created[at].type = type;
	created[at].surface_pixel = surface_pixel;
}

static const struct created_texture *
created_of(GLuint texture)
{
	/*
	 * The latest record wins: a texture name is recycled, and the first one with
	 * that number is a dead texture of the same process (measured: the trace
	 * called a surface "of a 1-byte surface" because it had found the record of a
	 * texture that had been deleted).
	 */
	const struct created_texture *found = NULL;
	unsigned whole = (unsigned)(sizeof(created) / sizeof(created[0]));
	unsigned at = created_at < whole ? created_at : whole;

	for (unsigned i = 0; i < at; i++) {
		unsigned slot = (created_at - 1 - i) % whole;

		if (created[slot].texture == texture && created[slot].width != 0) {
			found = &created[slot];
			break;
		}
	}
	return found;
}

/*
 * The place file, read at load and again whenever its mtime moves: the rectangle is
 * "x0 y0 x1 y1" in panel pixels from the top, "0 0 0 0" turns the trace off again.
 * frame_begin() asks every thirty frames, which is what makes arming an A/B a write
 * instead of a restart of the window server.
 */
static float place_corners[4];                 /* the rectangle the trace is armed with */
static int place_armed;

/*
 * The place file, read at load and every thirty frames after that: the rectangle is
 * "x0 y0 x1 y1" in panel pixels from the top, "0 0 0 0" turns the trace off again.
 * The content is compared, not the file's date: stat() is refused to a daemon in
 * /private/var/vm on this port (measured 2026-11-17), and open() is not.
 */
static void
arm_place_from_file(bool first)
{
	FILE *place;
	float corners[4] = { 0, 0, 0, 0 };

	place = fopen("/private/var/vm/mondrian-gl-place", "r");
	if (place == NULL) {
		return;
	}
	if (fscanf(place, "%f %f %f %f", &corners[0], &corners[1], &corners[2], &corners[3]) != 4) {
		(void)fclose(place);
		return;
	}
	(void)fclose(place);
	if (!first && place_armed && corners[0] == place_corners[0] && corners[1] == place_corners[1] &&
	    corners[2] == place_corners[2] && corners[3] == place_corners[3]) {
		return;
	}
	for (unsigned i = 0; i < 4; i++) {
		place_corners[i] = corners[i];
		trace_place[i] = corners[i];
		trace_screen[i] = corners[i];
	}
	place_armed = 1;
	trace_screen_set = 1;
	trace_placed = 1;
	trace_look = 1;
	trace_stripes = 1;
	trace_left = ~0u;
	say("mondrian-gl: place trace %s: %g,%g to %g,%g\n",
	    corners[2] > corners[0] ? "armed" : "quiet", (double)corners[0], (double)corners[1],
	    (double)corners[2], (double)corners[3]);
}

/* Before the first drawing of a frame: the textures whose IOSurfaces somebody has written to since. */
static void
frame_begin(struct eagl *e)
{
	GLint bound = 0;
	bool rebound = false;

	if (e->in_frame) {
		return;
	}
	e->in_frame = true;
	e->began = now_us();
	eagl_tracing = e->frames + 1 >= trace_first && e->frames + 1 <= trace_last;
	if ((trace_at != 0 && e->began >= trace_at) || (trace_draws != 0 && e->last_draws == trace_draws) || trace_function_met) {
		trace_left = trace_frames;      /* (once) */
		trace_at = 0;
		trace_draws = 0;
		trace_function_met = 0;
		trace_function = -1;
	}
	if (e->frames % 30 == 0) {
		arm_place_from_file(false);
	}
	trace_placing = 0;
	if (trace_left != 0) {
		trace_left--;
		eagl_tracing = !trace_placed;
		trace_placing = trace_placed;
	} else if (eagl_tracing && trace_placed) {
		/* (gltrace=FIRST-LAST with gltrace_place: a line a draw for those frames too) */
		eagl_tracing = 0;
		trace_placing = 1;
	}
	if (eagl_tracing) {
		eagl_trace("---- frame %u (framebuffer %u)\n", e->frames + 1, e->framebuffer);
	}
	for (unsigned i = 0; i < e->image_count; i++) {
		struct image *image = &e->images[i];

		if (image->target || image->shared || IOSurfaceGetSeed(image->surface) == image->seed) {
			continue;
		}
		if (!rebound) {
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
			rebound = true;
		}
		glBindTexture(image->to, image->texture);
		surface_to_texture(e, image);
	}
	if (rebound) {
		glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	}
}

/*
 * glFlush, glFinish: what was drawn must be where the display takes it from. `finished`: the
 * library has been waited for already.
 */
static void frame_functions(struct eagl *e);
static void
frame_end(struct eagl *e, bool finished)
{
	static unsigned unfollowed;
	uint64_t before, waited, after;
	unsigned copied = 0, in_place = 0;

	if ((e->frames % 120) == 0) {
		flush_mode_poll(e);
		blitbox_poll();
	}
	clear_now(e);
	before = now_us();
	for (unsigned i = 0; i < e->image_count; i++) {
		if (e->images[i].target && e->images[i].drawn && e->images[i].mirror != 0) {
			target_to_surface(e, &e->images[i]);    /* (the GPU's copy: before what follows sends it out) */
			in_place++;
			glFlush();                              /* (also after a glFinish: the copy is new since) */
		}
		if (e->images[i].target && e->images[i].drawn && e->images[i].shared) {
			in_place++;
		}
	}
	if (in_place != 0 && !finished && wait_for_frames) {
		glFinish();             /* the display's driver reads the surface as soon as it is told of it */
	} else if (in_place != 0 && !finished && sync_frames) {
		/*
		 * The display's driver waits for the last submission that named the surface -- and Mesa's
		 * freedreno may still hold a batch back after glFlush, to merge it with the next (submit
		 * merging, for small submissions). A fence that is asked to flush and waited for not at all
		 * sends everything held back to the kernel now; the GPU is not waited for. (Taken once for
		 * the cause of frames with parts missing; that was drawing into the surface itself, see
		 * blit_targets.)
		 */
		GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

		if (sync != NULL) {
			(void)glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
			glDeleteSync(sync);
		}
	}
	waited = now_us();
	for (unsigned i = 0; i < e->image_count; i++) {
		if (e->images[i].target && e->images[i].drawn) {
			copied += !e->images[i].shared;
			target_to_surface(e, &e->images[i]);
			if (shown_texture != 0) {
				show_texture(e, &e->images[i]);
			}
		}
	}
	if (!e->in_frame) {
		return;
	}
	after = now_us();
	e->in_frame = false;
	e->frames++;
	e->stat_frames++;
	{
		/*
		 * Composites a second, which the per-frame line above cannot answer: it
		 * stops after the fortieth frame, so a log read as "one frame a second"
		 * may only be the interval the printer chose. This line is a rate, one a
		 * second, whatever the printer does.
		 */
		static uint64_t rate_start_us;
		static uint32_t rate_frames;

		if (rate_start_us == 0) {
			rate_start_us = after;
			rate_frames = e->frames;
		} else if (after - rate_start_us >= 1000000ULL) {
			uint64_t span = after - rate_start_us;
			uint32_t done = e->frames - rate_frames;

			say("mondrian-gl: rate %u frames in %llu ms, %.1f a second\n",
			    done, span / 1000, (double)done * 1000000.0 / (double)span);
			rate_start_us = after;
			rate_frames = e->frames;
		}
	}
	if (latency_lines) {
		/* "tl: g FRAME began US ended US DRAWS": microseconds of mach_absolute_time (tools/latency.py) */
		say("tl: g %u began %llu ended %llu %u\n", e->frames, e->began, after, e->draws);
	}
	if (frame_lines) {
		/*
		 * One line a frame, for matching with a screen recording (the kernel's rec_ring, whose log
		 * says when it began in the same time): when the frame ended, in the kernel's time; what was
		 * drawn; into which of the display's surfaces and, of the first draw or clear into it, the
		 * scissor box -- CoreAnimation draws only what has changed, inside that box, and leaves the
		 * rest of the surface as it was --; and the draws of the blur whose radius varies.
		 */
		say("mondrian-gl: f %u at %llu.%03llu s: %u draws, %u clears; display surface %u, %u draws into it, box %s %d,%d %dx%d; "
		    "vrd %u vrb %u; %u in place, %u copied; spans %u solid %u blended, ends %u %u; other %u %u\n", e->frames,
		    after / 1000000, after / 1000 % 1000, e->draws, e->clears, e->line.surface, e->line.into_display, e->line.boxed ? "on" : "off", e->line.box[0], e->line.box[1],
		    e->line.box[2], e->line.box[3], e->line.vrd, e->line.vrb, in_place, copied, e->line.solid_spans, e->line.blended_spans,
		    e->line.solid_ends, e->line.blended_ends, e->line.other_spans, e->line.other_ends);
		bzero(&e->line, sizeof(e->line));
		frame_functions(e);
	}
	if (in_place == 0 && copied == 0 && e->draws != 0 && unfollowed < 8) {
		/* (whatever it was drawn into is shown as it is, drawn or not: this is to be seen in the log) */
		unfollowed++;
		say("mondrian-gl: frame %u: %u draws, and none into an IOSurface that is known here (framebuffer %u, texture %u)\n",
		    e->frames, e->draws, e->framebuffer, e->colour);
	}
	e->all_calls += e->calls;
	e->all_draws += e->draws;
	e->all_triangles += e->triangles;
	e->wait_us += waited - before;
	e->readback_us += after - waited;
	e->attach_us += e->attaching;
	e->flush_us += e->flushing;
	e->fetch_flush_us_all += e->fetch_flush_us;
	e->fetch_flush_n_all += e->fetch_flush_n;
	if (e->fetch_flush_max > e->fetch_flush_max_all) {
		e->fetch_flush_max_all = e->fetch_flush_max;
	}
	for (unsigned i = 0; i < 5; i++) {
		e->fetch_cause_all[i] += e->fetch_cause[i];
	}
	e->frame_us += after - e->began;
	{
		uint64_t cpu;
		__asm__ volatile ("mrs %0, TPIDR_EL0" : "=r"(cpu));     /* the mondrian kernel keeps the CPU number there */
		/* SM8475: CPUs 0-3 are the little Cortex-A510, 4-7 the big X3/A715. */
		if ((cpu & 0xff) >= 4) {
			e->frames_on_p++;
		} else {
			e->frames_on_e++;
		}
	}
	if (e->calls > e->most_calls) {
		e->most_calls = e->calls;
	}
	if (e->triangles > e->most_triangles) {
		e->most_triangles = e->triangles;
	}
	{
		/*
		 * The per-frame line is opt-in (glstat=1): at 120 Hz it is six
		 * console writes a second from the render thread, and a write
		 * that waits on the log ring is a held frame.
		 */
		static int stat_lines = -1;

		if (stat_lines < 0) {
			stat_lines = boot_argument("glstat=1");
		}
		if (stat_lines && (e->frames <= 40 || e->frames % 20 == 0)) {
			say("mondrian-gl: frame %u: %u GL calls, %u draws, %u triangles, %u clears; %u textures refilled from IOSurfaces "
			    "(%llu KB); %u picture%s copied out, %u drawn in place; %llu us (%llu handing on, %llu waiting, %llu copying "
			    "out), %llu before it for the IOSurfaces\n", e->frames, e->calls, e->draws, e->triangles, e->clears, e->uploads,
			    e->upload_bytes >> 10, copied, copied == 1 ? "" : "s", in_place, after - e->began, e->flushing, waited - before,
			    after - waited, e->attaching);
		}
	}
	if (e->frames == 30 || e->frames % 200 == 0 || e->stat_frames == 40) {
		summary(e);
	}
	census_report();
	if (e->frames == 600 && e->errors == 0) {
		check_errors = 0;
	}
	e->last_draws = e->draws;
	e->calls = e->draws = e->triangles = e->uploads = e->clears = 0;
	e->upload_bytes = e->attaching = e->flushing = 0;
	e->fetch_flush_us = e->fetch_flush_n = e->fetch_flush_max = 0;
	bzero(e->fetch_cause, sizeof(e->fetch_cause));
	e->fetch_run = 0;
	e->dirty_fb_count = 0;
}

#ifndef GL_BLEND
#define GL_BLEND                        0x0be2
#endif
/* (glframes=1) a draw of lines, into the display's picture or another: CoreAnimation fills glyphs span by span */
static void
count_spans(struct eagl *e, GLenum mode, GLsizei count)
{
	struct image *image;

	if (!frame_lines || mode != GL_LINES) {
		return;
	}
	if (e->framebuffer == 0 || e->colour == 0 || (image = image_of(e, e->colour)) == NULL || !image->target ||
	    image->width < 1000 || image->height < 2000) {
		e->line.other_spans++;
		e->line.other_ends += (unsigned)count;
		return;
	}
	if (glIsEnabled(GL_BLEND)) {
		e->line.blended_spans++;
		e->line.blended_ends += (unsigned)count;
	} else {
		e->line.solid_spans++;
		e->line.solid_ends += (unsigned)count;
	}
}

/* Something is about to be drawn into the framebuffer that is bound. */
static void
drawing(struct eagl *e)
{
	struct image *image;

	frame_begin(e);
	if (e->framebuffer != 0 && e->colour != 0 && (image = image_of(e, e->colour)) != NULL && image->target) {
		image->drawn = image->painted = true;
		if (blit_box_on && image->mirror != 0) {
			GLint view[4] = { 0, 0, 0, 0 }, x0, y0, x1, y1;

			glGetIntegerv(GL_VIEWPORT, view);
			x0 = view[0];
			y0 = view[1];
			x1 = x0 + view[2];
			y1 = y0 + view[3];
			if (glIsEnabled(GL_SCISSOR_TEST)) {
				GLint scissor[4] = { 0, 0, 0, 0 };

				glGetIntegerv(GL_SCISSOR_BOX, scissor);
				if (scissor[0] > x0) {
					x0 = scissor[0];
				}
				if (scissor[1] > y0) {
					y0 = scissor[1];
				}
				if (scissor[0] + scissor[2] < x1) {
					x1 = scissor[0] + scissor[2];
				}
				if (scissor[1] + scissor[3] < y1) {
					y1 = scissor[1] + scissor[3];
				}
			}
			image_dirty_add(image, x0, y0, x1, y1);
		}
		if (frame_lines && image->width >= 1000 && image->height >= 2000) {
			/* the display's picture (a surface of its size): where this frame first draws into it */
			e->line.into_display++;
			if (!e->line.taken) {
				e->line.taken = true;
				e->line.boxed = glIsEnabled(GL_SCISSOR_TEST);
				glGetIntegerv(GL_SCISSOR_BOX, e->line.box);
				e->line.surface = IOSurfaceGetID(image->surface);
			}
		}
	}
}

/* ---- the entries written by hand ---------------------------------------------------------------- */

static void
my_glBindTexture(void *context, GLenum target, GLuint texture)
{
	struct eagl *e = eagl_resolve(context);
	struct image *image;

	EAGL_ENTER(e, MONDIAN_GL_BIND_TEXTURE);
	if (eagl_tracing) {
		eagl_trace("glBindTexture(%#x, %u)\n", target, texture);
	}
	glBindTexture(target, texture);
	if (target == GL_TEXTURE_2D && e->unit < 8) {
		e->bound[e->unit] = texture;
	}
	if (texture != 0 && e->image_count != 0 && (image = image_of(e, texture)) != NULL && !image->shared &&
	    (!image->target ? IOSurfaceGetSeed(image->surface) != image->seed || surface_changed(e, image) :
	    image->wrapped && !image->painted && surface_changed(e, image))) {
		surface_to_texture(e, image);
	}
	EAGL_LEAVE(e, MONDIAN_GL_BIND_TEXTURE);
}

static void
my_glClear(void *context, GLbitfield mask)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_CLEAR);
	drawing(e);
	e->clears++;
	if (blit_box_on && (mask & GL_COLOR_BUFFER_BIT) && e->framebuffer != 0 && e->colour != 0) {
		struct image *image = image_of(e, e->colour);

		if (image != NULL && image->target && image->mirror != 0) {
			if (glIsEnabled(GL_SCISSOR_TEST)) {
				GLint scissor[4] = { 0, 0, 0, 0 };

				glGetIntegerv(GL_SCISSOR_BOX, scissor);
				image_dirty_add(image, scissor[0], scissor[1], scissor[0] + scissor[2], scissor[1] + scissor[3]);
			} else {
				image_dirty_add(image, 0, 0, image->width, image->height);
			}
		}
	}
	if (eagl_tracing) {
		eagl_trace("glClear(%#x)\n", mask);
	}
	clear_now(e);
	if (mask & GL_COLOR_BUFFER_BIT) {
		/* A clear is a write to this framebuffer: the picture-reading submit
		 * of mode 10/12 must not be skipped when a read follows a clear. */
		dirty_mark(e);
	}
	if ((mask & GL_COLOR_BUFFER_BIT) && e->colour != 0) {
		struct group_texture *g = group_of(e, e->colour);

		if (g != NULL) {
			g->state = GROUP_FRESH;         /* (a group about to be drawn: see group_draw_begin()) */
		}
	}
	if (e->colour != 0) {
		/* what is about to be cleared may be what the next draw reads: see reads_what_it_writes() */
		e->unclear = mask;
		e->unclear_boxed = glIsEnabled(GL_SCISSOR_TEST);
		glGetIntegerv(GL_SCISSOR_BOX, e->unclear_box);
		glGetFloatv(GL_COLOR_CLEAR_VALUE, e->unclear_colour);
	} else {
		glClear(mask);
	}
	EAGL_LEAVE(e, MONDIAN_GL_CLEAR);
}

/* While calls are written down: what a draw has left in the middle of what it drew into, and near its top. */

static void
trace_pixels(struct eagl *e)
{
	GLint view[4] = { 0, 0, 0, 0 };
	uint8_t middle[4] = { 0, 0, 0, 0 }, low[4] = { 0, 0, 0, 0 }, *all;
	unsigned lit = 0, left = ~0u, bottom = ~0u, right = 0, top = 0;

	glGetIntegerv(GL_VIEWPORT, view);
	glReadPixels(view[0] + view[2] / 2, view[1] + view[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, middle);
	glReadPixels(view[0] + view[2] / 2, view[1] + view[3] / 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, low);
	/* ... and how much of the picture is anything but black, and where */
	if (trace_lit && view[2] > 0 && view[3] > 0 && (all = malloc((size_t)view[2] * (size_t)view[3] * 4)) != NULL) {
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(view[0], view[1], view[2], view[3], GL_RGBA, GL_UNSIGNED_BYTE, all);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		for (unsigned y = 0; y < (unsigned)view[3]; y++) {
			const uint8_t *row = all + (size_t)y * (size_t)view[2] * 4;

			for (unsigned x = 0; x < (unsigned)view[2]; x++) {
				if (row[4 * x] | row[4 * x + 1] | row[4 * x + 2]) {
					lit++;
					left = x < left ? x : left;
					right = x > right ? x : right;
					bottom = y < bottom ? y : bottom;
					top = y > top ? y : top;
				}
			}
		}
		free(all);
	}
	eagl_trace("    framebuffer %u (%d x %d): middle %u %u %u %u, an eighth up %u %u %u %u (red green blue alpha); %u pixels "
	    "not black, within %d,%d to %d,%d%s\n", e->framebuffer, view[2], view[3], middle[0], middle[1], middle[2], middle[3],
	    low[0], low[1], low[2], low[3], lit, lit ? (int)left : 0, lit ? (int)bottom : 0, (int)right, (int)top,
	    glGetError() ? " (not readable)" : "");
}

#define GL_TEXTURE0                     0x84c0
#define GL_UNSIGNED_SHORT               0x1403
#define GL_FLOAT                        0x1406

/*
 * What a draw that is being written down is made of: the texture on the first unit, and the
 * first corners as CoreAnimation has them in its arrays (place, colour, place in the texture).
 */
static void
trace_draw(struct eagl *e, GLenum type, const void *indices, GLint first, GLsizei count)
{
	char textures[160] = "";
	size_t used = 0;

	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		used += (size_t)snprintf(textures + used, sizeof(textures) - used, " [%u] %u (%d x %d, %#x)", unit, e->bound[unit],
		    width, height, (unsigned)format);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	eagl_trace("    program %u, framebuffer %u, textures%s\n", e->program, e->framebuffer, textures);
	for (GLsizei i = 0; i < count && i < 12; i++) {
		unsigned vertex = indices == NULL ? (unsigned)(first + i) : type == GL_UNSIGNED_SHORT ?
		    ((const uint16_t *)indices)[i] : type == GL_UNSIGNED_BYTE ? ((const uint8_t *)indices)[i] :
		    ((const uint32_t *)indices)[i];
		char line[200] = "";
		size_t used = 0;

		for (unsigned a = 0; a < 3 && used < sizeof(line) - 60; a++) {
			const uint8_t *at = e->arrays[a].pointer;
			GLint size = e->arrays[a].size > 4 ? 4 : e->arrays[a].size;

			if (at == NULL || size <= 0) {
				continue;
			}
			at += (size_t)vertex * (size_t)(e->arrays[a].stride ? e->arrays[a].stride :
			    size * (e->arrays[a].type == GL_FLOAT ? 4 : 1));
			used += (size_t)snprintf(line + used, sizeof(line) - used, " [%u]", a);
			for (GLint c = 0; c < size; c++) {
				if (e->arrays[a].type == GL_FLOAT) {
					float value;

					memcpy(&value, at + 4 * c, 4);
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %.5g", (double)value);
				} else {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %u", at[c]);
				}
			}
		}
		eagl_trace("    corner %u:%s\n", vertex, line);
	}
}

#define GL_BLEND                        0x0be2
#define GL_BLEND_DST_RGB                0x80c8
#define GL_BLEND_SRC_RGB                0x80c9
#define GL_HALF_FLOAT                   0x140b

static float
half_float(uint16_t half)
{
	int exponent = half >> 10 & 31;
	float value = exponent == 0 ? (float)(half & 1023) / 1024 / 16384 :
	    (1 + (float)(half & 1023) / 1024) * (exponent >= 15 ? (float)(1u << (exponent - 15)) : 1 / (float)(1u << (15 - exponent)));

	return half & 0x8000 ? -value : value;
}

/*
 * The place file counts panel pixels from the top, which is not how CoreAnimation counts its
 * vertices and not how GL counts its viewport either. Project the middle of the quad the same way
 * trace_placed_look() finds its pixel, and ask whether it lands in the rectangle. Both readings of
 * y are tried, so neither convention has to be guessed.
 */
static int
trace_screen_hit(struct eagl *e, const float *low, const float *high)
{
	const GLfloat *m = e->matrix;
	GLint view[4] = { 0, 0, 0, 0 };
	float mid[2], x, y, w;
	int px, py, px0, py0, px1, py1;

	if (m == NULL) {
		return 1;                       /* (no matrix to project with: list it rather than lose it) */
	}
	mid[0] = (low[0] + high[0]) / 2;
	mid[1] = (low[1] + high[1]) / 2;
	x = m[0] * mid[0] + m[4] * mid[1] + m[12];
	y = m[1] * mid[0] + m[5] * mid[1] + m[13];
	w = m[3] * mid[0] + m[7] * mid[1] + m[15];
	if (w == 0) {
		return 1;
	}
	glGetIntegerv(GL_VIEWPORT, view);
	px = view[0] + (int)((x / w + 1) / 2 * (float)view[2]);
	py = view[1] + (int)((y / w + 1) / 2 * (float)view[3]);
	px0 = (int)trace_screen[0];
	py0 = (int)trace_screen[1];
	px1 = (int)trace_screen[2];
	py1 = (int)trace_screen[3];
	if (px < px0 || px > px1) {
		return 0;
	}
	return (py >= py0 && py <= py1) || (view[1] + view[3] - py >= py0 && view[1] + view[3] - py <= py1);
}

/* The eight pixels at a place of a texture, through a framebuffer of its own. */
static int
read_texture_row(struct eagl *e, GLuint texture, int x, int y, uint8_t *out)
{
	static GLuint fbo;
	GLint width = 0, height = 0, fbo_before = 0;
	int tx, ty;

	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	if (width <= 0 || height <= 0) {
		return 0;
	}
	/* the draws this trace lists at the middle of the screen are 1:1 with it */
	tx = x < width ? x : width - 1;
	ty = y < height ? y : height - 1;
	(void)e;
	if (fbo == 0) {
		glGenFramebuffers(1, &fbo);
	}
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo_before);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fbo_before);
		return 0;
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glReadPixels(tx, ty, 8, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fbo_before);
	return 1;
}

/* gltrace_place: a line about a draw, if any of its first corners is inside the rectangle (or the rectangle inside them). */
static void
trace_placed_draw(struct eagl *e, GLenum mode, GLenum type, const void *indices, GLint first, GLsizei count)
{
	float low[2] = { 1e9f, 1e9f }, high[2] = { -1e9f, -1e9f }, colour[4] = { 0, 0, 0, 0 }, where[2] = { 0, 0 };
	float where_last[2] = { 0, 0 }, where_low[2] = { 1e9f, 1e9f }, where_high[2] = { -1e9f, -1e9f };
	GLint blend[2] = { 0, 0 }, scissor[4] = { 0, 0, 0, 0 };
	char textures[256] = "";
	size_t used = 0;

	if (e->arrays[0].pointer == NULL || e->arrays[0].type != GL_FLOAT) {
		return;
	}
	for (GLsizei i = 0; i < count && i < 96; i++) {
		unsigned vertex = indices == NULL ? (unsigned)(first + i) : type == GL_UNSIGNED_SHORT ?
		    ((const uint16_t *)indices)[i] : type == GL_UNSIGNED_BYTE ? ((const uint8_t *)indices)[i] :
		    ((const uint32_t *)indices)[i];
		const uint8_t *at = (const uint8_t *)e->arrays[0].pointer + (size_t)vertex * (size_t)e->arrays[0].stride;
		float place[2];

		memcpy(place, at, sizeof(place));
		for (unsigned axis = 0; axis < 2; axis++) {
			low[axis] = place[axis] < low[axis] ? place[axis] : low[axis];
			high[axis] = place[axis] > high[axis] ? place[axis] : high[axis];
		}
		if (i == 0 && e->arrays[1].pointer != NULL && e->arrays[1].type == GL_HALF_FLOAT) {
			uint16_t halves[4];

			memcpy(halves, (const uint8_t *)e->arrays[1].pointer + (size_t)vertex * (size_t)e->arrays[1].stride, 8);
			for (unsigned part = 0; part < 4; part++) {
				colour[part] = half_float(halves[part]);
			}
		}
		if (e->arrays[2].pointer != NULL && e->arrays[2].type == GL_FLOAT) {
			float tc[2];

			memcpy(tc, (const uint8_t *)e->arrays[2].pointer + (size_t)vertex * (size_t)e->arrays[2].stride, 8);
			for (unsigned axis = 0; axis < 2; axis++) {
				where_low[axis] = tc[axis] < where_low[axis] ? tc[axis] : where_low[axis];
				where_high[axis] = tc[axis] > where_high[axis] ? tc[axis] : where_high[axis];
			}
			if (i == 0) {
				where[0] = tc[0];
				where[1] = tc[1];
			}
			if (i == count - 1 || i == 95) {
				where_last[0] = tc[0];
				where_last[1] = tc[1];
			}
		}
	}
	if (trace_screen_set) {
		if (!trace_screen_hit(e, low, high)) {
			return;
		}
	} else if (low[0] > trace_place[2] || high[0] < trace_place[0] || low[1] > trace_place[3] || high[1] < trace_place[1]) {
		return;
	}
	trace_listed = 1;
	trace_middle[0] = (low[0] + high[0]) / 2;
	trace_middle[1] = (low[1] + high[1]) / 2;
	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0;
		struct image *image;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		image = image_of(e, e->bound[unit]);
		{
			const struct created_texture *made = created_of(e->bound[unit]);
			char how[48] = "";

			if (made != NULL) {
				if (made->surface_pixel != 0) {
					(void)snprintf(how, sizeof(how), ", of a %u-byte surface",
					    made->surface_pixel);
				} else {
					(void)snprintf(how, sizeof(how), ", handed over whole");
				}
			}
			used += (size_t)snprintf(textures + used, sizeof(textures) - used,
			    " [%u] %u (%d x %d, %#x%s%s)", unit, e->bound[unit], width, height,
			    (unsigned)format, image == NULL ? "" : image->shared ? ", a surface's memory" :
			    image->wrapped ? ", a copy of wrapped memory" : ", a copy of a surface", how);
		}
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	glGetIntegerv(GL_BLEND_SRC_RGB, &blend[0]);
	glGetIntegerv(GL_BLEND_DST_RGB, &blend[1]);
	glGetIntegerv(GL_SCISSOR_BOX, scissor);
	say("gl-at: frame %u draw %u into %u (texture %u): %s of %d from %g,%g to %g,%g; program %u; textures%s; colour %g %g %g "
	    "%g; in the texture at %g,%g; blend %s %#x %#x; scissor %s %d,%d %dx%d\n", e->frames + 1, e->draws, e->framebuffer,
	    e->colour, mode == GL_TRIANGLES ? "triangles" : mode == 1 ? "lines" : "strips", count, (double)low[0], (double)low[1],
	    (double)high[0], (double)high[1], e->program, textures, (double)colour[0], (double)colour[1], (double)colour[2],
	    (double)colour[3], (double)where[0], (double)where[1], glIsEnabled(GL_BLEND) ? "on" : "off", blend[0], blend[1],
	    glIsEnabled(GL_SCISSOR_TEST) ? "on" : "off", scissor[0], scissor[1], scissor[2], scissor[3]);
	/*
	 * The capture's own numbers: CoreAnimation's texmat0 is the scale and
	 * offset it applies to the vertex texture coordinates, and the corners'
	 * range says whether those arrive normalized or counted in pixels.
	 * Between them they say which space the capture is sampled in.
	 */
	if (e->program != 0) {
		GLfloat texmat[4] = { 0, 0, 0, 0 };
		GLint location = glGetUniformLocation(e->program, "texmat0");

		if (location >= 0) {
			glGetUniformfv(e->program, location, texmat);
			say("gl-at:     texcoords %g,%g to %g,%g; texmat0 %g %g %g %g\n",
			    (double)where_low[0], (double)where_low[1], (double)where_high[0], (double)where_high[1],
			    (double)texmat[0], (double)texmat[1], (double)texmat[2], (double)texmat[3]);
		}
	} else {
		GLfloat size[2] = { 0, 0 }, textured = -1;
		GLint ls = e->plain != 0 ? glGetUniformLocation(e->plain, "texture_size") : -1;
		GLint lt = e->plain != 0 ? glGetUniformLocation(e->plain, "textured") : -1;

		if (ls >= 0) {
			glGetUniformfv(e->plain, ls, size);
		}
		if (lt >= 0) {
			glGetUniformfv(e->plain, lt, &textured);
		}
		say("gl-at:     plain texcoords %g,%g to %g,%g; texture_size %g,%g; textured %g\n",
		    (double)where_low[0], (double)where_low[1], (double)where_high[0], (double)where_high[1],
		    (double)size[0], (double)size[1], (double)textured);
	}
}

/* gltrace_look: the pixel a listed draw has left in the middle of itself (the matrix is CoreAnimation's, the last it gave). */
static void
trace_placed_look(struct eagl *e)
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	const GLfloat *m = e->matrix != NULL ? e->matrix : identity;
	float x = m[0] * trace_middle[0] + m[4] * trace_middle[1] + m[12];
	float y = m[1] * trace_middle[0] + m[5] * trace_middle[1] + m[13];
	float w = m[3] * trace_middle[0] + m[7] * trace_middle[1] + m[15];
	GLint view[4] = { 0, 0, 0, 0 };
	uint8_t pixel[4] = { 0, 0, 0, 0 };
	int px, py;

	trace_listed = 0;
	if (!trace_look || w == 0) {
		return;
	}
	glGetIntegerv(GL_VIEWPORT, view);
	px = view[0] + (int)((x / w + 1) / 2 * (float)view[2]);
	py = view[1] + (int)((y / w + 1) / 2 * (float)view[3]);
	glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	say("gl-at:     it left %u %u %u %u (red green blue alpha) at %d,%d of the framebuffer%s\n", pixel[0], pixel[1], pixel[2],
	    pixel[3], px, py, glGetError() ? " (not readable)" : "");
	/*
	 * The place's own centre, after every listed draw, when it changes: the
	 * module backdrop glitch is painted once and then only copied, so the
	 * draw that paints it is found by watching one point of it.
	 */
	{
		static uint8_t last[4];
		float fx = (trace_place[0] + trace_place[2]) / 2;
		float fy = (trace_place[1] + trace_place[3]) / 2;
		float cx = m[0] * fx + m[4] * fy + m[12];
		float cy = m[1] * fx + m[5] * fy + m[13];
		float cw = m[3] * fx + m[7] * fy + m[15];
		uint8_t at[4] = { 0, 0, 0, 0 };

		if (cw != 0) {
			int qx = view[0] + (int)((cx / cw + 1) / 2 * (float)view[2]);
			int qy = view[1] + (int)((cy / cw + 1) / 2 * (float)view[3]);

			glReadPixels(qx, qy, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, at);
			if (memcmp(at, last, sizeof(at)) != 0) {
				memcpy(last, at, sizeof(last));
				say("gl-at:     the place at %d,%d holds %u %u %u %u after draw %u\n", qx, qy, at[0], at[1],
				    at[2], at[3], e->draws);
			}
		}
	}
	/*
	 * Eight pixels in a row, of the framebuffer and of the first texture the draw
	 * sampled: a picture that comes out in fine vertical stripes either holds them
	 * or is read into stripes, and these two lines say which.
	 */
	if (trace_stripes) {
		uint8_t framebuffer[8 * 4] = { 0 }, sampled[8 * 4] = { 0 };
		GLuint texture = 0;
		unsigned tu;

		glReadPixels(px, py, 8, 1, GL_RGBA, GL_UNSIGNED_BYTE, framebuffer);
		for (tu = 0; tu < 4; tu++) {
			if (e->bound[tu] != 0) {
				texture = e->bound[tu];
				break;
			}
		}
		if (texture != 0 && read_texture_row(e, texture, px, py, sampled)) {
			say("gl-at:     texture %u at %d,%d: %.3s/%.3s %.3s/%.3s %.3s/%.3s %.3s/%.3s (red/green, blue/alpha)\n",
			    texture, px, py, framebuffer + 0, framebuffer + 1, framebuffer + 4, framebuffer + 5,
			    framebuffer + 8, framebuffer + 9, framebuffer + 12, framebuffer + 13);
			say("gl-at:     what it samples there: %u %u %u %u | %u %u %u %u | %u %u %u %u | %u %u %u %u\n",
			    sampled[0], sampled[1], sampled[2], sampled[3], sampled[4], sampled[5], sampled[6], sampled[7],
			    sampled[8], sampled[9], sampled[10], sampled[11], sampled[12], sampled[13], sampled[14], sampled[15]);
		}
	}
}

static unsigned
triangles_of(GLenum mode, GLsizei count)
{
	return mode == GL_TRIANGLES ? (unsigned)count / 3 : (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) &&
	       count > 2 ? (unsigned)count - 2 : 0;
}

/*
 * CoreAnimation's OpenGL ES renderer draws the last of its ninety "functions" (0x59, "cst" in the
 * table its Metal renderer names its shaders by; no textures of its own by that table) with no
 * program at all: glUseProgram(0), and then the draw. On iOS's library that may have meant
 * something; in OpenGL ES it draws nothing, and what goes that way is missing from the picture:
 * the lock screen's wallpaper, and the clock that is that wallpaper seen through its digits.
 * Here such a draw is made with a program of ours, the plainest there could be: CoreAnimation's
 * own vertex arrays (position 0, colour 1, texture coordinates 2, the latter in the texture's
 * pixels), the matrix it gives every program of its own (always from one place of its: that
 * place is read), and the colour times the texture on the first unit. With that the lock screen
 * has its wallpaper and its clock, and the home screen is as it was.
 * Only draws with a texture bound are treated so. CoreAnimation also makes draws with no program
 * and no texture, over the whole of a surface, several a frame: given the colour alone
 * (glplain=2) they paint the screen white, so whatever they are for, it is not that; they are
 * left to draw nothing, as before. What the function is on the Metal side was not found out.
 */
#define GL_VERTEX_SHADER                0x8b31
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED  0x8622
#define GL_CURRENT_PROGRAM              0x8b8d
#define GL_MAX_VERTEX_ATTRIBS           0x8869
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889f
#define GL_VERTEX_ATTRIB_ARRAY_SIZE     0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE   0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE     0x8625
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED 0x886a
#define GL_VERTEX_ATTRIB_ARRAY_POINTER  0x8645
#define GL_ARRAY_BUFFER                 0x8892
#define GL_ARRAY_BUFFER_BINDING         0x8894
extern void glGetVertexAttribPointerv(GLuint index, GLenum pname, void **pointer);

static const char plain_vertex[] =
    "#version 120\n"
    "uniform mat4 vertex_matrix;\n"
    "attribute vec4 vertex_position;\n"
    "attribute vec4 vertex_color;\n"
    "attribute vec2 vertex_texcoord0;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  gl_Position = vertex_matrix * vertex_position;\n"
    "  color = vertex_color;\n"
    "  texcoord = vertex_texcoord0;\n"
    "}\n";
static const char plain_fragment[] =
    "#version 120\n"
    "uniform sampler2D texture0;\n"
    "uniform float textured;\n"
    "uniform vec2 texture_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  gl_FragColor = textured > 0.5 ? color * texture2D(texture0, texcoord / texture_size) : color;\n"
    "}\n";

/*
 * One kind of them has a second texture, on the second unit: a table, one row of pixels (seen:
 * 256 of two parts, brightness and opacity). What is drawn so is the home indicator, the bar at
 * the bottom of the screen that is light over dark pictures and dark over light ones. It is a
 * filter of CoreAnimation's own, "homeAffordanceBase", which its OpenGL ES renderer has no
 * program for: it binds what is behind the bar and the table, and draws with none; the filter's
 * three numbers (inputAddWhite, inputAmount, inputOverlayOpacity) it hands to no one. What the
 * filter does is CoreAnimation's software renderer's to say, and this is the same arithmetic:
 *   the table's entry for the brightness of what is behind, plus the white added, times the
 *   amount; that over what is behind; and the result laid over itself in "overlay" mode at the
 *   overlay's opacity.
 * The three numbers are the ones with which this gives the software renderer's bar on the
 * phone, 153 of 255 over black and 63 over white: 0.284, 1 and 0.31. (MaterialKit's defaults
 * for its "thin" bar would be 0.373, 0.31 and 0.4, and give neither.)
 */
static const char table_fragment[] =
    "#version 120\n"
    "uniform sampler2D texture0;\n"
    "uniform sampler2D table;\n"
    "uniform vec2 texture_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "const float white = .284, amount = 1., overlay = .31;\n"
    "void main() {\n"
    "  vec4 behind = texture2D(texture0, texcoord / texture_size);\n"
    "  vec4 entry = texture2D(table, vec2(dot(behind.rgb, vec3(.2125, .7154, .0721)), .5));\n"
    "  vec4 bar = clamp(entry + vec4(vec3(white), 1.), 0., 1.) * amount;\n"
    "  vec4 under = behind * (1. - bar.a) + bar;\n"
    "  vec4 over = under * overlay;\n"
    "  vec3 dark = 2. * under.rgb * over.rgb;\n"
    "  vec3 light = over.a * under.a - 2. * (under.a - under.rgb) * (over.a - over.rgb);\n"
    "  vec3 both = mix(dark, light, step(under.a * .5, under.rgb));\n"
    "  float opacity = over.a + under.a * (1. - over.a);\n"
    "  gl_FragColor = vec4(clamp(both + over.rgb * (1. - under.a) + under.rgb * (1. - over.a), 0., opacity), opacity);\n"
    "}\n";

/*
 * Two more are told apart by the "function" itself, which CoreAnimation's context has in a known
 * place while it draws (and which our library in the window server hands over with the context:
 * mondrian_gl_function_values() below, called from mondrian_inject.c). Both take a colour matrix, four
 * columns and what is added, the numbers function_values[] keeps.
 *
 *   "vcm" (45), the filter vibrantColorMatrix: the layer is not drawn, it says how much of the
 *   matrix is applied to what is behind it. The lock screen has two: a gradient over the whole
 *   screen, opaque red at the top and clear at the bottom, under which the wallpaper is toned
 *   down for the clock to be read; and the clock itself, through whose digits the wallpaper
 *   comes out nearly white. Drawn as a picture, the first was a red veil over the wallpaper.
 *   What the filter does is CoreAnimation's software renderer's to say (tex_vibrant_color_matrix:
 *   the matrix over what is there, tex_color_matrix_4x4_bias, and tex_mix by the layer's alpha);
 *   the matrix arithmetic is also in the OpenGL ES renderer's own shaders, colorMatrix4x4Bias.
 *   What is there is read with EXT_shader_framebuffer_fetch.
 *
 *   "c4p" (20), the filter colorMatrix told that its input is premultiplied
 *   (inputPremultipliedValues): the matrix over the layer's pixels as they are. The clock's
 *   digits pass through one that keeps nothing but red as alpha ("colorToAlphaMask") before they
 *   are that mask; drawn as they were, they stayed white.
 *
 * What is behind is read with GL_EXT_shader_framebuffer_fetch: gl_LastFragData[0] written out as
 * gl_FragColor, the only fetch the first version of the language has (layout(location = 0) inout
 * needs 1.50). Measured on Mesa's software driver: it links, and reads nothing (llvmpipe 25.2:
 * the same shader as a 1.50 inout fetches what is there, the 1.20 one reads zero), which draws
 * the colour matrix of nothing rather than leaving the place alone. Boot-arg glfetch=0 turns every
 * draw that would use it off.
 */
#define FUNCTION_MATRIX_PREMULTIPLIED   20
#define FUNCTION_DOWNSAMPLE_8           28
#define FUNCTION_VARIABLE_DOWNSAMPLE    38
#define FUNCTION_VARIABLE_BLUR          39
#define FUNCTION_VIBRANT_MATRIX         45
#define FUNCTION_EDR_SCALE              61
#define FUNCTION_LUMA_BOOST             66

static const char vibrant_fragment[] =
    "#version 120\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 colours[5];\n"
    "uniform vec2 texture_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  vec4 layer = color * texture2D(texture0, texcoord / texture_size);\n"
    "  vec4 behind = gl_LastFragData[0], s = behind;\n"
    "  s.rgb = s.rgb / max(s.a, .005);\n"
    "  s = s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4];\n"
    "  s.a = clamp(s.a, 0., 1.);\n"
    "  s.rgb = clamp(s.rgb * s.a, 0., 1.);\n"
    "  gl_FragColor = mix(behind, s, layer.a);\n"
    "}\n";
static const char masking_fragment[] =
    "#version 120\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 colours[5];\n"
    "uniform vec2 texture_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  vec4 s = color * texture2D(texture0, texcoord / texture_size);\n"
    "  gl_FragColor = clamp(s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4], 0., 1.);\n"
    "}\n";

/*
 *   "ds8" (28): a picture made eight times smaller in one go, the first step of a blur of what is
 *   behind a layer (capture_backdrop()). Its numbers are four places, one and three pixels of the
 *   picture away each way: with the four of them mirrored in both directions, sixteen samples of
 *   four pixels each, they are the sixty-four pixels that become one. (CoreAnimation's own shaders
 *   for four and for six samples are of that kind; for this one the OpenGL ES renderer has none.)
 *   Drawn as it was given, one sample in the middle, four pixels of the sixty-four made the one:
 *   what is blurred after that shimmers when it moves.
 *   The corners' colour is NOT multiplied in: CoreAnimation's own shaders for four and for six
 *   samples do not, and the colour there is the layer's opacity, which it applies where the layer
 *   is laid on the screen, not where the backdrop is captured. Multiplied in, everything the
 *   backdrop is made of (the blur, the luminance curve, the colour matrix) works on a picture as
 *   dark as the layer that asked for it -- 0.45 for a translucent minus over a jiggling icon -- and
 *   a vibrant box over a bright wallpaper comes out black.
 */
static const char box_fragment[] =
    "#version 120\n"
    "uniform sampler2D texture0;\n"
    "uniform vec2 places[4];\n"
    "uniform vec2 texture_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  vec2 middle = texcoord / texture_size;\n"
    "  vec4 sum = vec4(0.);\n"
    "  for (int i = 0; i < 4; i++) {\n"
    "    sum += texture2D(texture0, middle + places[i]) + texture2D(texture0, middle - places[i]);\n"
    "    sum += texture2D(texture0, middle + places[i] * vec2(1., -1.)) + texture2D(texture0, middle + places[i] * vec2(-1., 1.));\n"
    "  }\n"
    "  gl_FragColor = sum * .0625;\n"
    "}\n";

/*
 * Two more functions of CoreAnimation's that its OpenGL ES renderer has no program for, the last two
 * draws of a lock-screen frame, each over the whole of the display: "edr" (61) and "lub" (66). Neither
 * is a layer: each is a pass over the picture already there, which is why it is drawn last and why
 * nothing of it can be recovered by refusing it. Their semantics are not guessed: the Metal shaders
 * they stand for are in the root's QuartzCore.framework (default.metallib, edr_scale_lph and
 * luma_boost_lpf; the same functions appear in the shared cache's OGL shader-name table next to
 * home_affordance_base). Their AIR is ordinary LLVM bitcode and llvm-dis reads it:
 *
 *   luma_boost_lpf(float4 position, float4 color, float2 texcoord, texture2d lut, LumaBoostUniforms
 *                  u, float4 d0) {                       // d0 is the render target, the picture
 *     luma = dot(d0.rgb, (0.2125, 0.7154, 0.0721));
 *     x = luma * 1.984375 * u.inv_edr + 0.00390625;        // one texel of 256
 *     return float4(d0.rgb + u.edr * u.scale * lut.sample(x, .5).r, d0.a);
 *   }
 *
 *   edr_scale_lph(..., GammaLUTs gamma_luts, half noise_scale, texture2d noise, half4 d0,
 *                 EDRScaleUniforms u) {                 // u.edr_factors: the display's headroom
 *     c = d0.rgb / max(d0.a, 1e-4) * u.edr_factors.x;
 *     c = gamma_to_linear(c) * u.edr_factors.y;           // two 32768-entry half tables
 *     return half4((linear_to_gamma(c) + noise * noise_scale) * d0.a, d0.a);
 *   }
 *
 * CoreAnimation gives 66 three numbers (the struct's three floats: 0.05, 1, 1 on this phone) and 61
 * two (edr_factors: inf, 1). What is missing here is the LUT of 66 (a ramp, itself the identity of
 * the coordinate the shader asks for: com.apple.coreanimation.luma-boost-texture) and the two gamma
 * tables of 61, which only the Metal renderer's argument buffers carry.
 *
 * So: 66 is drawn with what it adds -- u.edr * u.scale * x -- put on with GL_ONE, GL_ONE, which only
 * ever brightens the picture and leaves its alpha alone; a driver whose gl_LastFragData reads nothing
 * adds 0.05 * 0.00390625, invisible, rather than painting the picture out. 61 is drawn with the same
 * arithmetic in 2.2 gamma (there is no table to read) when its factors are finite, and with the
 * picture left exactly as it is when they are not: the headroom on this display is infinite, so what
 * it asks for is no change. A driver that will not compile the extension (Mesa's software one) gets
 * luma_boost_plain_fragment instead, which adds the boost at its greatest, and edr_scale's no-change
 * path, which is all this display asks of it. Boot-args glfunc66=0 and glfunc61=0 leave each as it
 * was (not drawn).
 */
static const char luma_boost_fragment[] =
    "#version 120\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform vec3 boost;\n"                  /* LumaBoostUniforms: scale, inv_edr, edr */
    "varying vec4 color;\n"
    "void main() {\n"
    "  float luma = dot(gl_LastFragData[0].rgb, vec3(.2125, .7154, .0721));\n"
    "  float x = clamp(luma * 1.984375 * boost.y + .00390625, 0., 1.);\n"
    "  gl_FragColor = vec4(vec3(boost.z * boost.x * x), 0.);\n"
    "}\n";
static const char edr_scale_fragment[] =
    "#version 120\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform vec2 factors;\n"                /* EDRScaleUniforms: edr_factors */
    "varying vec4 color;\n"
    "void main() {\n"
    "  vec4 d = gl_LastFragData[0];\n"
    "  vec3 c = d.rgb / max(d.a, 1e-4);\n"
    "  c = pow(max(c * factors.x, 0.), vec3(2.2)) * factors.y;\n"
    "  gl_FragColor = vec4(pow(max(c, 0.), vec3(1. / 2.2)) * d.a, d.a);\n"
    "}\n";

/*
 * The same two for a driver whose compiler has no gl_LastFragData (Mesa's software one: the vibrant
 * program above is refused there, "extension not supported"). Neither reads the picture: the luma
 * boost is added at the floor the shader itself gives a black pixel (the .00390625 of its coordinate,
 * a two-thousandth of full scale), because a pass that cannot weigh itself by the picture must not
 * lift the whole screen; and the EDR scale writes nothing at all, drawn with GL_ZERO, GL_ONE, which
 * keeps the picture exactly.
 */
static const char luma_boost_plain_fragment[] =
    "#version 120\n"
    "uniform vec3 boost;\n"
    "varying vec4 color;\n"
    "void main() {\n"
    "  gl_FragColor = vec4(vec3(boost.z * boost.x * .00390625), 0.);\n"
    "}\n";
static const char edr_scale_plain_fragment[] =
    "#version 120\n"
    "varying vec4 color;\n"
    "void main() {\n"
    "  gl_FragColor = vec4(0.);\n"
    "}\n";

static void *ca_context;                /* CoreAnimation's GLContext */
static GLfloat function_values[90][20];
static uint8_t function_given[90];

/*
 * From mondrian_inject.c, at every GLContext::function_uniform(): the numbers a function is
 * given, which no shader of CoreAnimation's takes. The injector finds it by name (dlsym), so it
 * is exported even when the rest of the library is not.
 */
__attribute__((visibility("default"))) void
mondrian_gl_function_values(void *context, unsigned function, unsigned index, size_t components, size_t count, const float *values)
{
	static uint8_t said[90];

	ca_context = context;
	if (function >= 90 || index != 0 || components * count > 20) {
		return;
	}
	memcpy(function_values[function], values, components * count * sizeof(values[0]));
	function_given[function] = (uint8_t)(components * count);
	if (!said[function]) {
		said[function] = 1;
		say("mondrian-gl: CoreAnimation gives its function %u numbers: %zu of %zu, the first %g %g %g %g\n", function, count,
		    components, (double)values[0], (double)values[1], (double)values[2], (double)values[3]);
	}
}

/* boot-arg glplain=0: leave such draws as they are; 2: also those without a texture; 3: the two with a colour matrix drawn plainly too */
static int plain_draws = 1;

/*
 * The blur whose radius varies over the picture (the filter variableBlur with a mask: the strip
 * under the status bar in Search, through which what scrolls up fades into a blur) is made of two
 * functions, "vrd" (38) and "vrb" (39): the first, four times over, is to make of a picture its
 * smaller copies, each from the one before, and the second reads among them by the mask. In the
 * Metal renderer the copies are the levels of one texture. The OpenGL ES renderer has neither
 * shader, and nothing that says which level is drawn into: what it does, four times, is to clear
 * the texture and draw into it with that same texture as the source. What that leaves is the
 * driver's to decide (here now the picture, now nothing: the strip came out black after one
 * route to Search and right after another).
 * Here the levels are textures of our own, each half the size of the one before, one chain of
 * them for each picture blurred so: "vrd", whose one number is the level it reads, makes level
 * L + 1 of level L instead of drawing the picture into itself (vblur_level()), and "vrb" reads
 * the chain by the mask (vblur_draw_begin()). Boot-arg vblur=0 leaves it as it was before: no
 * level made, the picture not drawn from itself nor cleared for it, and "vrb" copying it out
 * plainly -- the strip unblurred. That stand-in had a fault of its own: it showed whatever the
 * picture last held, and once in a few dozen times in Search that was the wallpaper half dimmed
 * as it had been in the middle of Search's coming in, until something drew the strip again.
 *
 * Which function a draw is can be asked of CoreAnimation's context only while it draws (between
 * frames the place it is read from may be gone: the window server died of being asked at a
 * glClear). So every clear of a texture is put off, with the scissor and the colour it was to be
 * made with, until the next draw says what it is: that function, and the clear is dropped with
 * the draw; anything else, and it is made first (as it is before anything else that could tell
 * the difference: another framebuffer, another attachment, a texture deleted or filled, the end
 * of a frame). Only the clears of a texture that was also bound to be read used to be put off,
 * but CoreAnimation clears a surface as it makes it the target (GLESContext::set_surface: the
 * framebuffer, the viewport, the clear), before it binds the textures of the draw that follows:
 * the first of the four clears found the picture of the step before on the first unit, was
 * made, and left the strip black -- now in the first Search of a run, now from the second on,
 * by what had been drawn before.
 */
/*
 * Boot-arg vblur=0: the stand-in. vblur=2, for checking: the strip painted by its mask instead of
 * blurred, red where the radius is whole, blue where there is none, and the mask's pixels in the log.
 */
static int vblur_on = 1;

/* Boot-arg glfunc66=0 / glfunc61=0: CoreAnimation's luma boost and EDR scale (see luma_boost_fragment). */
static int luma_boost_on = 1, edr_scale_on = 1;

/*
 * Halving: a pixel of the level made is the average of the sixteen of the level it is made of
 * around it, by weight (four samples, each the GPU's own average of four pixels), which is what
 * makes a chain of such levels look blurred rather than coarse when it is read back enlarged.
 * The triangle that covers the level is the three corners of halve_corners[], in the vertex array
 * CoreAnimation's first attribute had: GLSL 120 has no gl_VertexID to work them out of.
 */
static const char vblur_vertex[] =
    "#version 120\n"
    "attribute vec2 vertex_position;\n"
    "void main() {\n"
    "  gl_Position = vec4(vertex_position, 0.0, 1.0);\n"
    "}\n";
static const char halve_fragment[] =
    "#version 120\n"
    "uniform sampler2D source;\n"
    "uniform vec2 texel;\n"
    "void main() {\n"
    "  vec2 at = gl_FragCoord.xy * 2.0 * texel;\n"
    "  gl_FragColor = 0.25 * (texture2D(source, at + texel * vec2(-1.0, -1.0)) + texture2D(source, at + texel * vec2(1.0, -1.0)) +\n"
    "      texture2D(source, at + texel * vec2(-1.0, 1.0)) + texture2D(source, at + texel * vec2(1.0, 1.0)));\n"
    "}\n";
/*
 * Reading the chain: the mask (its opacity, on the second unit, at CoreAnimation's second texture
 * coordinates) says how much of the radius (the function's first number, in pixels of the
 * picture) is wanted at each pixel; a radius of r is read at level log2(r), between two levels
 * mixed. The mask's coordinates run past its ends (above the strip's top, below its bottom) and
 * the texture repeats: unheld, the last row of the strip read the mask's first, the whole radius,
 * and came out a line blurred darker than what it lay on. They are held to the mask's ends.
 * With the function's second number set (inputNormalizeEdges, it seems), what the blur drew in
 * from outside the picture -- nothing, transparent -- is made up for by dividing by the opacity,
 * as the edges of an ordinary blur are.
 * The colour's opacity is the blurring layer's (Spotlight's strip fades so while the gesture that
 * dismisses Search is under way), and CoreAnimation puts what this draws on the screen as it is,
 * without blending: so the opacity is how much of the blur is shown over the picture itself, not a
 * darkening. Multiplied in, the strip went dark with it -- to a quarter, in four frames, at each
 * start of that gesture -- and stayed dark whenever the gesture ended between two of the window
 * server's renderings of the strip: it reuses the last one until what is behind the strip changes
 * (the dark strip in Search, rc.jobs.strip).
 */
static const char vblur_draw_vertex[] =
    "#version 120\n"
    "uniform mat4 vertex_matrix;\n"
    "attribute vec4 vertex_position;\n"
    "attribute vec4 vertex_color;\n"
    "attribute vec2 vertex_texcoord0;\n"
    "attribute vec2 vertex_texcoord1;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "varying vec2 maskcoord;\n"
    "void main() {\n"
    "  gl_Position = vertex_matrix * vertex_position;\n"
    "  color = vertex_color;\n"
    "  texcoord = vertex_texcoord0;\n"
    "  maskcoord = vertex_texcoord1;\n"
    "}\n";
static const char vblur_fragment[] =
    "#version 120\n"
    "uniform sampler2D level0;\n"
    "uniform sampler2D mask;\n"
    "uniform sampler2D level1;\n"
    "uniform sampler2D level2;\n"
    "uniform sampler2D level3;\n"
    "uniform sampler2D level4;\n"
    "uniform float radius;\n"
    "uniform int levels;\n"
    "uniform float normalize_edges;\n"
    "uniform int paint;\n"
    "uniform vec2 texture_size;\n"
    "uniform vec2 mask_size;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "varying vec2 maskcoord;\n"
    "vec4 level(int k, vec2 at) {\n"
    "  if (k <= 0) return texture2D(level0, at);\n"
    "  if (k == 1) return texture2D(level1, at);\n"
    "  if (k == 2) return texture2D(level2, at);\n"
    "  if (k == 3) return texture2D(level3, at);\n"
    "  return texture2D(level4, at);\n"
    "}\n"
    "void main() {\n"
    "  vec2 at = texcoord / texture_size;\n"
    "  vec2 m_at = maskcoord.x > 1.5 || maskcoord.y > 1.5 ? maskcoord / mask_size : maskcoord;\n"
    "  m_at = clamp(m_at, 0.5 / mask_size, 1.0 - 0.5 / mask_size);\n"
    "  float m = texture2D(mask, m_at).a;\n"
    "  float lod = clamp(log2(max(m * radius, 1.0)), 0.0, float(levels - 1));\n"
    "  int k = int(floor(lod));\n"
    "  vec4 c = mix(level(k, at), level(min(k + 1, levels - 1), at), lod - float(k));\n"
    "  if (normalize_edges > 0.5) {\n"
    "    c = c.a > 0.004 ? vec4(c.rgb / c.a, 1.0) : vec4(0.0);\n"
    "    vec4 sharp = texture2D(level0, at);\n"
    "    sharp = sharp.a > 0.004 ? vec4(sharp.rgb / sharp.a, 1.0) : c;\n"
    "    gl_FragColor = vec4(mix(sharp.rgb, c.rgb, color.a), 1.0);\n"
    "  } else {\n"
    "    gl_FragColor = color * c;\n"
    "  }\n"
    "  if (paint != 0) {\n"
    "    float t = m;\n"
    "    gl_FragColor = vec4(t, 0.25 * c.g, 1.0 - t, 1.0);\n"
    "  }\n"
    "}\n";

static GLuint
vblur_program(const char *vertex, const char *fragment, const char *what)
{
	GLuint program = glCreateProgram(), shader;
	const GLchar *text;
	GLint good = 0;
	char said[512] = "";

	shader = glCreateShader(GL_VERTEX_SHADER);
	text = vertex;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glAttachShader(program, shader);
	shader = glCreateShader(GL_FRAGMENT_SHADER);
	text = fragment;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
	if (!good) {
		glGetShaderInfoLog(shader, sizeof(said), NULL, said);
	}
	glAttachShader(program, shader);
	glBindAttribLocation(program, 0, "vertex_position");
	glBindAttribLocation(program, 1, "vertex_color");
	glBindAttribLocation(program, 2, "vertex_texcoord0");
	glBindAttribLocation(program, 3, "vertex_texcoord1");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	say("mondrian-gl: a program of ours for the blur whose radius varies (%s): %s %s\n", what, good ? "made" : "NOT MADE", said);
	return good ? program : 0;
}

static struct vblur_chain *
vblur_chain_of(struct eagl *e, GLuint picture, bool make)
{
	struct vblur_chain *oldest = &e->chains[0];

	for (unsigned i = 0; i < VBLUR_CHAINS; i++) {
		if (e->chains[i].picture == picture && picture != 0) {
			return &e->chains[i];
		}
		if (e->chains[i].used < oldest->used) {
			oldest = &e->chains[i];
		}
	}
	if (!make) {
		return NULL;
	}
	/* (the one least lately used gives its textures up; they are made again at the sizes wanted) */
	oldest->picture = picture;
	oldest->made = 0;
	oldest->width = oldest->height = 0;
	return oldest;
}

static void
vblur_forget(struct eagl *e, GLuint picture)
{
	struct vblur_chain *chain = vblur_chain_of(e, picture, false);

	if (chain != NULL) {
		chain->picture = 0;
		chain->made = 0;
	}
}

/* The three corners of the triangle that covers a level, for a vertex shader that cannot count vertices. */
static const GLfloat halve_corners[6] = { -1, -1, 3, -1, -1, 3 };

/*
 * A draw of "vrd" (function 38) that reads level `from`: level from + 1 is made of it, in a
 * texture of ours. Every bit of state touched is put back as CoreAnimation had it.
 */
static void
vblur_level(struct eagl *e, int from)
{
	GLuint picture = e->bound[0];
	struct vblur_chain *chain;
	GLint view[4], box[4], width = 0, height = 0, to = from + 1;
	GLint attribute[4] = { 0, 0, 0, 0 }, enabled = 0, buffer = 0;
	GLboolean scissored, blended, normalized = 0;
	void *pointer = NULL;
	GLuint source;

	if (from < 0 || to >= VBLUR_LEVELS || picture == 0) {
		return;
	}
	if (e->halve == 0) {
		e->halve = vblur_program(vblur_vertex, halve_fragment, "halving");
		if (e->halve != 0) {
			glUseProgram(e->halve);
			glUniform1i(glGetUniformLocation(e->halve, "source"), 0);
			e->halve_texel = glGetUniformLocation(e->halve, "texel");
			glUseProgram(0);
		}
	}
	if (e->halve == 0) {
		return;
	}
	glActiveTexture(GL_TEXTURE0);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	chain = vblur_chain_of(e, picture, true);
	chain->used = e->frames + 1;
	if (chain->width != width || chain->height != height) {
		chain->width = width;
		chain->height = height;
		chain->made = 1;
		for (int k = 1; k < VBLUR_LEVELS; k++) {
			chain->level_width[k] = 0;
		}
	}
	if (from == 0) {
		chain->made = 1;                        /* (the picture is new: the levels made of the one before are not of it) */
	}
	if (from >= chain->made) {
		glActiveTexture(GL_TEXTURE0 + e->unit);
		return;                                 /* (the level it is to be made of is not there) */
	}
	if (chain->level_width[to] == 0) {
		GLsizei w = chain->width, h = chain->height;

		for (int k = 0; k < to; k++) {
			w = w / 2 > 1 ? w / 2 : 1;
			h = h / 2 > 1 ? h / 2 : 1;
		}
		if (chain->level[to] == 0) {
			glGenTextures(1, &chain->level[to]);
			glGenFramebuffers(1, &chain->framebuffer[to]);
		}
		glBindTexture(GL_TEXTURE_2D, chain->level[to]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, 0x2801, 0x2601);         /* min filter: linear */
		glTexParameteri(GL_TEXTURE_2D, 0x2800, 0x2601);         /* mag filter: linear */
		glTexParameteri(GL_TEXTURE_2D, 0x2802, 0x812f);         /* clamp to edge */
		glTexParameteri(GL_TEXTURE_2D, 0x2803, 0x812f);
		glBindFramebuffer(GL_FRAMEBUFFER, chain->framebuffer[to]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, chain->level[to], 0);
		chain->level_width[to] = w;
		chain->level_height[to] = h;
	}
	source = from == 0 ? picture : chain->level[from];
	glGetIntegerv(GL_VIEWPORT, view);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	scissored = glIsEnabled(GL_SCISSOR_TEST);
	blended = glIsEnabled(GL_BLEND);
	glBindFramebuffer(GL_FRAMEBUFFER, chain->framebuffer[to]);
	glViewport(0, 0, chain->level_width[to], chain->level_height[to]);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glUseProgram(e->halve);
	glBindTexture(GL_TEXTURE_2D, source);
	glUniform2f(e->halve_texel, 1.0f / (float)(from == 0 ? chain->width : chain->level_width[from]),
	    1.0f / (float)(from == 0 ? chain->height : chain->level_height[from]));
	/* the corners, in the vertex array of CoreAnimation's the halve program's vertex_position is bound to */
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &attribute[0]);
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &attribute[1]);
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &attribute[2]);
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &attribute[3]);
	glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
	normalized = (GLboolean)(attribute[3] != 0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, halve_corners);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glBindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
	glVertexAttribPointer(0, attribute[0], (GLenum)attribute[1], normalized, attribute[2], pointer);
	(enabled ? glEnableVertexAttribArray : glDisableVertexAttribArray)(0);
	chain->made = to + 1;
	/* back as it was */
	glBindTexture(GL_TEXTURE_2D, picture);
	glUseProgram(0);
	(blended ? glEnable : glDisable)(GL_BLEND);
	(scissored ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(box[0], box[1], box[2], box[3]);
	glViewport(view[0], view[1], view[2], view[3]);
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	glActiveTexture(GL_TEXTURE0 + e->unit);
}

static bool
reads_what_it_writes(struct eagl *e)
{
	return e->program == 0 && e->colour != 0 && e->colour == e->bound[0] && ca_context != NULL &&
	       *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) == FUNCTION_VARIABLE_DOWNSAMPLE;
}

static void
clear_now(struct eagl *e)
{
	GLint box[4] = { 0, 0, 0, 0 };
	GLfloat colour[4] = { 0, 0, 0, 0 };
	GLboolean boxed;

	if (e->unclear == 0) {
		return;
	}
	boxed = glIsEnabled(GL_SCISSOR_TEST);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
	(e->unclear_boxed ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(e->unclear_box[0], e->unclear_box[1], e->unclear_box[2], e->unclear_box[3]);
	glClearColor(e->unclear_colour[0], e->unclear_colour[1], e->unclear_colour[2], e->unclear_colour[3]);
	if (e->unclear & GL_COLOR_BUFFER_BIT) {
		dirty_mark(e);
	}
	glClear(e->unclear);
	e->unclear = 0;
	(boxed ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(box[0], box[1], box[2], box[3]);
	glClearColor(colour[0], colour[1], colour[2], colour[3]);
}

/* The size of a texture's first level, as the uniform of that name in one of our programs. */
static void
set_texture_size_named(GLuint program, const char *name, GLuint texture, struct eagl *e)
{
	struct image *image = texture != 0 ? image_of(e, texture) : NULL;
	GLint size[2] = { 0, 0 }, location;

	if (program == 0) {
		return;
	}
	location = glGetUniformLocation(program, name);
	if (location < 0) {
		return;                         /* (that program does not divide by it: the group ones take a matrix) */
	}
	if (image != NULL) {
		size[0] = image->width;
		size[1] = image->height;
	} else if (texture != 0) {
		/* glGetTexLevelParameteriv speaks of the texture bound to the unit in use: the one it is bound to is found */
		unsigned unit = 8;

		for (unsigned i = 0; i < 8; i++) {
			if (e->bound[i] == texture) {
				unit = i;
				break;
			}
		}
		if (unit < 8) {
			glActiveTexture(GL_TEXTURE0 + unit);
			glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &size[0]);
			glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &size[1]);
			glActiveTexture(GL_TEXTURE0 + e->unit);
		}
	}
	if (size[0] <= 0 || size[1] <= 0) {
		size[0] = size[1] = 1;
	}
	glUniform2f(location, (GLfloat)size[0], (GLfloat)size[1]);
}

/* CoreAnimation gives our programs texture coordinates counted in the texture's pixels (see plain_vertex): from its size. */
static void
set_texture_size(GLuint program, GLuint texture, struct eagl *e)
{
	set_texture_size_named(program, "texture_size", texture, e);
}

static bool
driver_fetches(void)
{
	static int fetches = -1;

	if (fetches < 0) {
		const char *extensions = (const char *)glGetString(GL_EXTENSIONS);

		fetches = fetch_offered && extensions != NULL && strstr(extensions, "GL_EXT_shader_framebuffer_fetch") != NULL;
	}
	return fetches != 0;
}

/* One of our programs, made: CoreAnimation's own vertex arrays go in at the places it has them. */
static GLuint
plain_program(const char *fragment, const char *what)
{
	GLuint program = glCreateProgram(), shader;
	const GLchar *text;
	GLint good = 0, compiled = 0;
	char said[1024] = "";

	shader = glCreateShader(GL_VERTEX_SHADER);
	text = plain_vertex;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glAttachShader(program, shader);
	shader = glCreateShader(GL_FRAGMENT_SHADER);
	text = fragment;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
	if (!compiled) {
		glGetShaderInfoLog(shader, sizeof(said) - 1, NULL, said);       /* (the compiler's words, not the linker's) */
	}
	glAttachShader(program, shader);
	glBindAttribLocation(program, 0, "vertex_position");
	glBindAttribLocation(program, 1, "vertex_color");
	glBindAttribLocation(program, 2, "vertex_texcoord0");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	if (!good) {
		if (said[0] == 0) {
			glGetProgramInfoLog(program, sizeof(said) - 1, NULL, said);
		}
		say("mondrian-gl: our program for %s does not link: %s\n", what, said[0] != 0 ? said : "(no log)");
		glDeleteProgram(program);
		return 0;
	}
	say("mondrian-gl: a program of ours for the draws CoreAnimation makes with none (%s): made\n", what);
	return program;
}

/*
 * A census (boot-arg glcensus=1) of what CoreAnimation's OpenGL ES renderer has no shader for and
 * meets all the same: every draw it makes with no program, by function, and every time it asks
 * for a function and is told there is none (it then draws the thing another way, or not at
 * all). Written down: each case the first time it is met, with what it is made of -- where on
 * which framebuffer, the textures, the blending, the numbers CoreAnimation has for the function
 * (a filter's inputs) and how the draw is made here; every ten seconds, what there was of each
 * in those seconds (which is what tells the screens of a scenario apart); and with that the
 * count of each since the start.
 */
enum { CENSUS_NOT_DRAWN, CENSUS_PLAIN, CENSUS_TABLE, CENSUS_VIBRANT, CENSUS_MASKING, CENSUS_BOX, CENSUS_LEVEL, CENSUS_VBLUR,
       CENSUS_BOOST, CENSUS_EDR, CENSUS_KINDS };
static const char *const census_kinds[CENSUS_KINDS] = {
	"NOT DRAWN (no program, and no texture, or nothing of ours to draw it with, or it would read what it writes)", "drawn as the picture it is given (colour times texture)",
	"drawn through a table (ours, for the home indicator)", "drawn with our program for a colour matrix over what is behind",
	"drawn with our program for a colour matrix over premultiplied pixels",
	"drawn with our program that makes a picture eight times smaller",
	"made into a level of ours, half the size of the one before (a blur whose radius varies)",
	"drawn with our program that reads the levels by the mask (a blur whose radius varies)",
	"drawn with our program that adds CoreAnimation's luma boost to the picture (and never takes from it)",
	"drawn with our program for the display's EDR scale (the picture as it was, where there is no headroom to apply)",
};
static int census_on;
static struct census {
	unsigned draws[CENSUS_KINDS], lately[CENSUS_KINDS];
	unsigned refused, refused_lately;
	uint8_t said;                   /* a bit for each kind met */
} census[90];
static uint64_t census_told;

static const char *
census_name(unsigned function)
{
	static const char names[] = MONDIAN_CA_FUNCTIONS;
	static char name[4];

	memcpy(name, function < 90 ? names + 4 * function : "?  ", 3);
	return name;
}

/* (glframes=1) this frame's draws with no program and refusals, by function */
static uint16_t frame_refused[90], frame_noprog[90][CENSUS_KINDS];

/* From mondrian_inject.c: CoreAnimation asked whether a function exists and was told no. */
__attribute__((visibility("default"))) void
mondrian_gl_function_refused(unsigned function)
{
	if (frame_lines && function < 90) {
		frame_refused[function]++;
	}
	if (census_on && function < 90) {
		census[function].refused++;
		census[function].refused_lately++;
	}
}

static void
census_draw(struct eagl *e, unsigned function, unsigned kind)
{
	char textures[200] = "", numbers[200] = "";
	GLint source = 0, destination = 0, viewport[4] = { 0, 0, 0, 0 };
	float low[2] = { 0, 0 }, high[2] = { 0, 0 };
	size_t used = 0;

	if (frame_lines && function < 90) {
		frame_noprog[function][kind]++;
	}
	if (!census_on || function >= 90) {
		return;
	}
	census[function].draws[kind]++;
	census[function].lately[kind]++;
	if (census[function].said & (1u << kind)) {
		return;
	}
	census[function].said |= (uint8_t)(1u << kind);
	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		used += (size_t)snprintf(textures + used, sizeof(textures) - used, " [%u] %d x %d (%#x)", unit, width, height,
		    (unsigned)format);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	for (unsigned i = 0; i < 4 && e->arrays[0].pointer != NULL && e->arrays[0].type == GL_FLOAT && e->arrays[0].size >= 2; i++) {
		float place[2];

		memcpy(place, (const uint8_t *)e->arrays[0].pointer + i * (size_t)(e->arrays[0].stride ? e->arrays[0].stride :
		    4 * e->arrays[0].size), sizeof(place));
		for (unsigned c = 0; c < 2; c++) {
			low[c] = i == 0 || place[c] < low[c] ? place[c] : low[c];
			high[c] = i == 0 || place[c] > high[c] ? place[c] : high[c];
		}
	}
	used = 0;
	for (unsigned i = 0; i < function_given[function] && used < sizeof(numbers) - 16; i++) {
		used += (size_t)snprintf(numbers + used, sizeof(numbers) - used, " %.3g", (double)function_values[function][i]);
	}
	glGetIntegerv(GL_BLEND_SRC_RGB, &source);
	glGetIntegerv(GL_BLEND_DST_RGB, &destination);
	glGetIntegerv(GL_VIEWPORT, viewport);
	say("mondrian-gl: census: function %u (\"%s\") with no program, %s: first at %g,%g to %g,%g of framebuffer %u (%d x %d); "
	    "textures%s; blending %s (%#x, %#x); its numbers:%s\n", function, census_name(function), census_kinds[kind], (double)low[0],
	    (double)low[1], (double)high[0], (double)high[1], e->framebuffer, viewport[2], viewport[3], textures[0] ? textures : " none",
	    glIsEnabled(GL_BLEND) ? "on" : "off", (unsigned)source, (unsigned)destination, numbers[0] ? numbers : " none");
}

/* Every ten seconds: what there was since the last time, and in all. */
/*
 * (glframes=1) after a frame's line, when it is not what the frame before had: the functions
 * CoreAnimation was refused in it, its draws with no program by function and kind (census_kinds[]),
 * and what was done with groups that hold a vibrant layer (group_draw_begin()).
 */
static void
frame_functions(struct eagl *e)
{
	static char said[600];
	char text[600] = "";
	size_t used = 0;

	for (unsigned f = 0; f < 90 && used < sizeof(text) - 40; f++) {
		if (frame_refused[f] != 0) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, " refused %u %s x%u;", f, census_name(f), frame_refused[f]);
		}
		for (unsigned k = 0; k < CENSUS_KINDS; k++) {
			if (frame_noprog[f][k] != 0 && used < sizeof(text) - 40) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, " %u %s kind %u x%u;", f, census_name(f), k,
				    frame_noprog[f][k]);
			}
		}
	}
	if (group_covered + group_laid + group_flattened != 0 && used < sizeof(text) - 60) {
		used += (size_t)snprintf(text + used, sizeof(text) - used, " groups: %u covered, %u laid, %u flattened;", group_covered,
		    group_laid, group_flattened);
	}
	group_covered = group_laid = group_flattened = 0;
	if (used != 0 && strcmp(text, said) != 0) {
		say("mondrian-gl: f %u functions:%s\n", e->frames, text);
	}
	memcpy(said, text, used + 1);
	bzero(frame_refused, sizeof(frame_refused));
	bzero(frame_noprog, sizeof(frame_noprog));
}

static void
census_report(void)
{
	char lately[900] = "", all[900] = "";
	size_t used_lately = 0, used_all = 0;
	uint64_t now = now_us();

	if (!census_on || now - census_told < 10000000) {
		return;
	}
	census_told = now;
	for (unsigned f = 0; f < 90; f++) {
		struct census *c = &census[f];
		unsigned drawn = 0, drawn_lately = 0;

		for (unsigned k = 0; k < CENSUS_KINDS; k++) {
			drawn += c->draws[k];
			drawn_lately += c->lately[k];
			c->lately[k] = 0;
		}
		if ((drawn_lately != 0 || c->refused_lately != 0) && used_lately < sizeof(lately) - 40) {
			used_lately += (size_t)snprintf(lately + used_lately, sizeof(lately) - used_lately, " %u %s x%u", f, census_name(f),
			    drawn_lately);
			if (c->refused_lately != 0) {
				used_lately += (size_t)snprintf(lately + used_lately, sizeof(lately) - used_lately, " (refused x%u)", c->refused_lately);
			}
		}
		if ((drawn != 0 || c->refused != 0) && used_all < sizeof(all) - 60) {
			used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " %u %s x%u", f, census_name(f), drawn);
			if (c->draws[CENSUS_NOT_DRAWN] != 0) {
				used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " (x%u not drawn)", c->draws[CENSUS_NOT_DRAWN]);
			}
			if (c->refused != 0) {
				used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " (refused x%u)", c->refused);
			}
		}
		c->refused_lately = 0;
	}
	if (lately[0] != 0) {
		say("mondrian-gl: census: in the last ten seconds:%s\n", lately);
		say("mondrian-gl: census: since the start:%s\n", all);
	}
}

/* A draw of "vrb" (function 39) made with our program over the chain: true if it can be. */
static bool
vblur_draw_begin(struct eagl *e, struct vblur_chain *chain, GLint enabled[4])
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static unsigned told;
	int levels = chain->made < 5 ? chain->made : 5;

	if (e->vblur == 0) {
		e->vblur = vblur_program(vblur_draw_vertex, vblur_fragment, "reading the levels by the mask");
		if (e->vblur == 0) {
			vblur_on = 0;                   /* (better the stand-in than nothing) */
			return false;
		}
		glUseProgram(e->vblur);
		glUniform1i(glGetUniformLocation(e->vblur, "level0"), 0);
		glUniform1i(glGetUniformLocation(e->vblur, "mask"), 1);
		for (int k = 1; k < 5; k++) {
			char name[8] = "levelN";

			name[5] = (char)('0' + k);
			glUniform1i(glGetUniformLocation(e->vblur, name), k + 1);
		}
		e->vblur_matrix = glGetUniformLocation(e->vblur, "vertex_matrix");
		e->vblur_radius = glGetUniformLocation(e->vblur, "radius");
		e->vblur_levels = glGetUniformLocation(e->vblur, "levels");
		e->vblur_normalize = glGetUniformLocation(e->vblur, "normalize_edges");
		e->vblur_paint = glGetUniformLocation(e->vblur, "paint");
	}
	glUseProgram(e->vblur);
	glUniformMatrix4fv(e->vblur_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
	glUniform1f(e->vblur_radius, function_values[FUNCTION_VARIABLE_BLUR][0]);
	glUniform1i(e->vblur_levels, levels);
	glUniform1f(e->vblur_normalize, function_values[FUNCTION_VARIABLE_BLUR][1]);
	glUniform1i(e->vblur_paint, vblur_on == 2);
	set_texture_size(e->vblur, e->bound[0], e);                    /* (the first level: its coordinates are pixels) */
	set_texture_size_named(e->vblur, "mask_size", e->bound[1], e);
	for (int k = 1; k < 5; k++) {
		glActiveTexture(GL_TEXTURE0 + k + 1);
		glBindTexture(GL_TEXTURE_2D, k < chain->made ? chain->level[k] : e->bound[0]);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	e->vblur_bound = true;
	for (GLuint i = 0; i < 4; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	if (told++ < 4) {
		const uint8_t *at = e->arrays[3].pointer;
		float first[2] = { 0, 0 };

		if (at != NULL && e->arrays[3].type == GL_FLOAT) {
			memcpy(first, at, sizeof(first));
		}
		say("mondrian-gl: a blur whose radius varies, read by its mask: %d levels of texture %u (%d x %d), radius %g, numbers %g %g "
		    "%g; the mask's coordinates at the first corner %g %g\n", levels, chain->picture, chain->width, chain->height,
		    (double)function_values[FUNCTION_VARIABLE_BLUR][0], (double)function_values[FUNCTION_VARIABLE_BLUR][1],
		    (double)function_values[FUNCTION_VARIABLE_BLUR][2], (double)function_values[FUNCTION_VARIABLE_BLUR][3],
		    (double)first[0], (double)first[1]);
	}
	if (vblur_on == 2 && told <= 2) {
		/* the mask itself, for the log: a pixel in every twelve, blue green red opacity */
		uint8_t column[4 * 512];
		GLint height = 0;
		char said[1024];
		size_t used = 0;

		glActiveTexture(GL_TEXTURE0 + 1);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glActiveTexture(GL_TEXTURE0 + e->unit);
		if (height > 0 && height <= 512) {
			if (e->reader == 0) {
				glGenFramebuffers(1, &e->reader);
			}
			glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, e->bound[1], 0);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadPixels(0, 0, 1, height, GL_BGRA, GL_UNSIGNED_BYTE, column);
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
			glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
			for (GLint y = 0; y < height && used < sizeof(said) - 32; y += 12) {
				used += (size_t)snprintf(said + used, sizeof(said) - used, " %d:%u,%u,%u,%u", y, column[4 * y], column[4 * y + 1],
				    column[4 * y + 2], column[4 * y + 3]);
			}
			say("mondrian-gl: the mask of the blur whose radius varies (texture %u, 1 x %d), from its first row:%s (error %#x)\n",
			    e->bound[1], height, said, glGetError());
		}
	}
	return true;
}

/*
 * A vibrant layer inside a group. While a layer of Control Center fades in (its opacity below 1),
 * CoreAnimation draws it and what is in it into a picture of its own, a group, and lays that over
 * the screen at the layer's opacity; at 1 it draws them straight onto the screen. The round
 * buttons of the connectivity module and the "Not Playing" title are vibrant: function 45 ("vcm",
 * our program for a colour matrix over what is behind, which reads the picture it draws into),
 * and in a group what is behind them is the group's picture, cleared to nothing: the colour matrix
 * of nothing is nothing, and they were missing from the screen until the fade was over, the
 * buttons' discs and the title coming in at once some half a second after the rest.
 *
 * So a vibrant draw into a group that holds nothing yet keeps there what it covers (its layer's
 * opacity times its mask), and the matrix with it; when that group is laid over the screen (or
 * over another picture with something in it), our program puts the matrix over what is there
 * by that coverage times the group's opacity -- which is what the group would have given had it
 * been started from what is behind it, and what the draw at full opacity gives. A group that
 * holds a vibrant layer's coverage and is then drawn into, or read any other way, is first made
 * what it would have been (the colour matrix of nothing, by the coverage). A group laid into
 * another group that holds nothing yet passes its coverage on. Boot-arg glgroup=0: as before.
 */

static const char group_cover_fragment[] =
    "#version 120\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 texmat;\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  gl_FragColor = color * texture2D(texture0, texcoord * texmat.xy + texmat.zw);\n"
    "}\n";
static const char group_over_fragment[] =
    "#version 120\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 texmat;\n"
    "uniform vec4 colours[5];\n"
    "varying vec4 color;\n"
    "varying vec2 texcoord;\n"
    "void main() {\n"
    "  vec4 layer = color * texture2D(texture0, texcoord * texmat.xy + texmat.zw);\n"
    "  vec4 behind = gl_LastFragData[0], s = behind;\n"
    "  s.rgb = s.rgb / max(s.a, .005);\n"
    "  s = s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4];\n"
    "  s.a = clamp(s.a, 0., 1.);\n"
    "  s.rgb = clamp(s.rgb * s.a, 0., 1.);\n"
    "  gl_FragColor = mix(behind, s, layer.a);\n"
    "}\n";
static const char group_flat_fragment[] =
    "#version 120\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform vec4 flat_colour;\n"
    "void main() {\n"
    "  gl_FragColor = flat_colour * gl_LastFragData[0].a;\n"
    "}\n";

#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA              0x80cb
#define GL_BLEND_DST_ALPHA              0x80ca
#endif
#define GL_ONE                          1
#define GL_ZERO                         0
#define GL_ONE_MINUS_SRC_ALPHA          0x0303

static GLfloat
clamp01(GLfloat value)
{
	return value < 0 ? 0 : value > 1 ? 1 : value;
}

/* The state of a texture of CoreAnimation's own (not one that stands for an IOSurface), or NULL. */
static struct group_texture *
group_of(struct eagl *e, GLuint texture)
{
	if (!group_vibrant_on || texture == 0 || texture >= GROUP_TEXTURES || image_of(e, texture) != NULL) {
		return NULL;
	}
	if (e->groups == NULL && (e->groups = calloc(GROUP_TEXTURES, sizeof(*e->groups))) == NULL) {
		return NULL;
	}
	return &e->groups[texture];
}

/* Our programs for it, made the first time. */
static bool
group_programs(struct eagl *e)
{
	if (e->group_cover != 0 || e->group_failed) {
		return !e->group_failed;
	}
	e->group_cover = plain_program(group_cover_fragment, "a vibrant layer's coverage, in a group");
	e->group_over = plain_program(group_over_fragment, "a group's vibrant layer over what is behind it");
	e->group_flat = plain_program(group_flat_fragment, "a group's vibrant layer as it would have been");
	e->group_failed = e->group_cover == 0 || e->group_over == 0 || e->group_flat == 0;
	if (e->group_failed) {
		return false;                   /* (plain_program() has said which, and why) */
	}
	e->group_cover_matrix = glGetUniformLocation(e->group_cover, "vertex_matrix");
	e->group_cover_texmat = glGetUniformLocation(e->group_cover, "texmat");
	e->group_over_matrix = glGetUniformLocation(e->group_over, "vertex_matrix");
	e->group_over_texmat = glGetUniformLocation(e->group_over, "texmat");
	e->group_over_colours = glGetUniformLocation(e->group_over, "colours");
	e->group_flat_matrix = glGetUniformLocation(e->group_flat, "vertex_matrix");
	e->group_flat_colour = glGetUniformLocation(e->group_flat, "flat_colour");
	return true;
}

/*
 * Our own picture-reading programs (group_over, group_flat) read the destination through
 * gl_LastFragData like CoreAnimation's vibrant shaders, but they are bound by group_draw_begin()
 * outside the program-read tracking of flush_before_draw(). During the Control Center's
 * open/close fade the groups are laid over the home screen, and without a submit before the
 * first such draw the driver's tile read returned remnants of another app's icon over the
 * Calendar and Stocks text (measured 2026-12-17). Submit before every one of these draws.
 */
static void
picture_read_flush(struct eagl *e)
{
	if (flush_draws == 0) {
		return;
	}
	flush_for(e, 0);
	e->written_count = 0;
	e->fetch_flushes++;
	e->fetch_run = 1;
}

/*
 * A group that holds a vibrant layer's coverage made what CoreAnimation drew into it: the colour
 * matrix of nothing (its numbers added, opacity and all), by the coverage. Drawn through a
 * framebuffer of ours, the whole texture; everything of CoreAnimation's put back after.
 */
static void
group_flatten(struct eagl *e, GLuint texture, struct group_texture *g)
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static const GLfloat corners[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	GLint view[4], box[4], width = 0, height = 0, enabled[3];
	GLboolean scissored, blending;
	GLfloat flat[4], alpha = clamp01(g->colours[19]);

	g->state = GROUP_NONE;
	group_flattened++;
	picture_read_flush(e);
	flat[3] = alpha;
	for (int i = 0; i < 3; i++) {
		flat[i] = clamp01(g->colours[16 + i] * alpha);
	}
	glGetIntegerv(GL_VIEWPORT, view);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	scissored = glIsEnabled(GL_SCISSOR_TEST);
	blending = glIsEnabled(GL_BLEND);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	glBindTexture(GL_TEXTURE_2D, e->bound[0]);
	glActiveTexture(GL_TEXTURE0 + e->unit);
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glViewport(0, 0, width, height);
	glDisable(GL_SCISSOR_TEST);
	if (flat[3] == 0) {
		GLfloat colour[4];

		/* (nothing by any coverage is nothing: the numbers add no opacity, as they do not in Control Center) */
		glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
		glClearColor(0, 0, 0, 0);
		glClear(GL_COLOR_BUFFER_BIT);
		glClearColor(colour[0], colour[1], colour[2], colour[3]);
	} else if (group_programs(e)) {
		glDisable(GL_BLEND);
		glUseProgram(e->group_flat);
		set_texture_size(e->group_flat, texture, e);            /* (no such uniform there: nothing to set) */
		glUniformMatrix4fv(e->group_flat_matrix, 1, 0, identity);
		glUniform4fv(e->group_flat_colour, 1, flat);
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		}
		glDisableVertexAttribArray(1);
		glDisableVertexAttribArray(2);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, corners);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glVertexAttribPointer(0, e->arrays[0].size, e->arrays[0].type, 0, e->arrays[0].stride, e->arrays[0].pointer);
		for (GLuint i = 0; i < 3; i++) {
			(enabled[i] ? glEnableVertexAttribArray : glDisableVertexAttribArray)(i);
		}
		glUseProgram(e->program);
		(blending ? glEnable : glDisable)(GL_BLEND);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	glViewport(view[0], view[1], view[2], view[3]);
	glScissor(box[0], box[1], box[2], box[3]);
	(scissored ? glEnable : glDisable)(GL_SCISSOR_TEST);
}

/* A texture's contents are made anew (an upload, a copy into it): whatever it held is gone. */
static void
group_forget(struct eagl *e, GLuint texture)
{
	struct group_texture *g = e->groups != NULL && texture < GROUP_TEXTURES ? &e->groups[texture] : NULL;

	if (g != NULL) {
		g->state = GROUP_NONE;
	}
}

/* A texture is about to be read other than by a draw that lays a group over a picture: it is made what it would have been. */
static void
group_read(struct eagl *e, GLuint texture)
{
	struct group_texture *g = e->groups != NULL && texture != 0 && texture < GROUP_TEXTURES ? &e->groups[texture] : NULL;

	if (g != NULL && g->state == GROUP_VIBRANT) {
		group_flatten(e, texture, g);
	}
}

/* CoreAnimation's own uniform of its program in use, by name (a matrix of 16 numbers, or a vector of 4); false if it has none. */
static bool
group_uniform(struct eagl *e, const char *name, GLfloat *values)
{
	GLint location = glGetUniformLocation(e->program, name);

	if (location < 0) {
		return false;
	}
	glGetUniformfv(e->program, location, values);
	return true;
}

/*
 * Before a draw: is it one of the above, and if so, set up for it (the draw itself is CoreAnimation's,
 * with its arrays). Returns 0 for a draw left as it is, 1 for one of ours (group_draw_end() after it).
 */
static int
group_draw_begin(struct eagl *e, GLint enabled[4])
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static uint8_t said[90];
	unsigned function = ca_context != NULL ? *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) : 90;
	struct group_texture *into = group_of(e, e->colour), *from = NULL;
	const GLfloat *colours = NULL;
	GLfloat matrix[16], texmat[4] = { 1, 1, 0, 0 };
	bool cover;

	if (!group_vibrant_on || e->colour == 0 || e->framebuffer == 0) {
		return 0;
	}
	if (e->program == 0 && function == FUNCTION_VIBRANT_MATRIX && fetch_offered && function_given[function] == 20 &&
	    e->bound[0] != 0 && e->bound[0] != e->colour && into != NULL && (into->state == GROUP_FRESH ||
	    (into->state == GROUP_VIBRANT && memcmp(into->colours, function_values[function], sizeof(into->colours)) == 0))) {
		/* a vibrant layer drawn into a group with nothing in it: its coverage */
		GLint width = 1, height = 1;

		glActiveTexture(GL_TEXTURE0);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glActiveTexture(GL_TEXTURE0 + e->unit);
		texmat[0] = 1.f / (GLfloat)(width > 0 ? width : 1);
		texmat[1] = 1.f / (GLfloat)(height > 0 ? height : 1);
		memcpy(matrix, e->matrix != NULL ? e->matrix : identity, sizeof(matrix));
		colours = function_values[function];
		cover = true;
	} else if (e->program != 0 && e->bound[0] != 0 && e->bound[0] != e->colour && (from = group_of(e, e->bound[0])) != NULL &&
	    from->state == GROUP_VIBRANT) {
		/* a group that holds a vibrant layer laid over something */
		bool laid = function == 1 || function == 3;    /* ("img", "cim": the picture as it is, by the colour) */

		if (function < 90 && !said[function]) {
			said[function] = 1;
			say("mondrian-gl: a group that holds a vibrant layer is drawn with CoreAnimation's function %u (\"%s\"): %s\n",
			    function, census_name(function), laid ? "the layer over what is behind it" : "made what it would have been");
		}
		if (!laid || !group_uniform(e, "vertex_matrix", matrix)) {
			group_flatten(e, e->bound[0], from);
			from = NULL;
		} else {
			if (!group_uniform(e, "texmat0", texmat)) {
				texmat[0] = texmat[1] = 1;
			}
			colours = from->colours;
			cover = into != NULL && (into->state == GROUP_FRESH ||
			    (into->state == GROUP_VIBRANT && memcmp(into->colours, colours, sizeof(into->colours)) == 0));
		}
	}
	if (colours == NULL || !group_programs(e)) {
		/* not one of ours: what it reads is what CoreAnimation drew, and what it draws into is no longer a
		 * vibrant layer's coverage, nor empty */
		for (unsigned unit = 0; unit < 4 && e->groups != NULL; unit++) {
			group_read(e, e->bound[unit]);
		}
		if (into != NULL) {
			if (into->state == GROUP_VIBRANT) {
				group_flatten(e, e->colour, into);
			}
			into->state = GROUP_NONE;
		}
		return 0;
	}
	clear_now(e);
	if (cover) {
		glUseProgram(e->group_cover);
		set_texture_size(e->group_cover, e->bound[0], e);       /* (no such uniform there: nothing to set) */
		glUniformMatrix4fv(e->group_cover_matrix, 1, 0, matrix);
		glUniform4fv(e->group_cover_texmat, 1, texmat);
		e->group_blend = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->group_blend_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->group_blend_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->group_blend_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->group_blend_func[3]);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		if (into->state != GROUP_VIBRANT) {
			memcpy(into->colours, colours, sizeof(into->colours));
		}
		into->state = GROUP_VIBRANT;
		group_covered++;
	} else {
		picture_read_flush(e);
		glUseProgram(e->group_over);
		set_texture_size(e->group_over, e->bound[0], e);        /* (no such uniform there: nothing to set) */
		glUniformMatrix4fv(e->group_over_matrix, 1, 0, matrix);
		glUniform4fv(e->group_over_texmat, 1, texmat);
		glUniform4fv(e->group_over_colours, 5, colours);
		e->group_blend = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->group_blend_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->group_blend_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->group_blend_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->group_blend_func[3]);
		glDisable(GL_BLEND);            /* (the program blends) */
		if (into != NULL) {
			if (into->state == GROUP_VIBRANT) {
				group_flatten(e, e->colour, into);
			}
			into->state = GROUP_NONE;
		}
		group_laid++;
	}
	for (GLuint i = 0; i < 3; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	return 1;
}

static void
group_draw_end(struct eagl *e, const GLint enabled[4])
{
	for (GLuint i = 0; i < 3; i++) {
		if (!enabled[i]) {
			glDisableVertexAttribArray(i);
		}
	}
	(e->group_blend ? glEnable : glDisable)(GL_BLEND);
	glBlendFuncSeparate((GLenum)e->group_blend_func[0], (GLenum)e->group_blend_func[1], (GLenum)e->group_blend_func[2],
	    (GLenum)e->group_blend_func[3]);
	glUseProgram(e->program);
}

/*
 * glfbflush=0: leave it as it was, with every draw that reads the picture the one it draws into
 * left to the driver.
 *
 * A draw that reads the picture (a vibrant layer's colour matrix over what is behind, the blur
 * whose radius varies, the luma boost and the EDR scale) reads what earlier draws in the same
 * submission wrote. On this driver that read came back with pixels of another tile -- fragments
 * of other icons inside the blurred glass, changing while the glass moved -- until the batch was
 * ended before it: what the earlier draws wrote is then in memory, not only in the colour cache
 * the read does not see. One submit per run of such draws. Off in the compiled default since
 * 2026-12-18 (the program-read submit with the dirty-framebuffer and sampled-unit checks keeps
 * the pieces ordered); glfbflush=1 or runtime mode 0 arms it per boot.
 */
/*
 * Compiled default since 2026-12-18: the plain picture-read fetch flush is off;
 * the picture-read submit (with dirty-framebuffer and sampled-unit checks) is
 * the one that keeps the vibrant/blur pieces ordered. Runtime mode 0 (a
 * mondrian-gl-flush file holding "0") restores the old fetch flush and all-unit
 * checks without a rebuild.
 */
static int fetch_flush_on = 0;
static unsigned fetch_flushes_told;

/*
 * glflushdraws=0: nothing (what the port shipped until 2026-11-21).
 * glflushdraws=1: end the submission before every draw, which is the valve for a frame whose
 *   pieces read pixels another draw wrote and see the old ones (a black band where the lock
 *   screen's clock was, a blurred strip built of pieces of an older frame).
 * glflushdraws=2 (the default, runtime mode 0): before a draw that samples a texture written
 *   since the last submit, or at the start of a run of draws whose shader reads the picture it
 *   draws into (consecutive picture-reading draws are ordered by the hardware and share a
 *   submit). Measured 2026-11-21: with 0 the Control Center's module backdrop captured the frame
 *   before it -- the wallpaper where the Bluetooth pane should be, a sheared cyan block -- and
 *   the media module's next glyph was a blue blob.
 * glflushdraws=3 (runtime mode 1): no program-read submit at all. Measured 2026-12-17: 7.1 ms a
 *   frame and 13 submits against 14.7 ms and 39, but on the phone the blur and switcher
 *   transitions glitched (user, 2026-12-17: home <-> widgets / App Library and moving a card in
 *   the switcher); with mode 0 the same gestures were clean. Mode 1 stays as an experiment only.
 *
 * The submit rules are three switches, so a runtime mode can separate
 * them (2026-12-17): `flush_draws` 0 no shim submits, 1 before every draw, 2 the
 * rule-based path below; `program_read_submit` the picture-read submit;
 * `narrow_writes` mark only what was actually drawn into (draw-time) instead
 * of every texture bound as a framebuffer attachment; and `fetch_flush_on`
 * the submit before a picture-reading plain draw that follows a draw that did
 * not read the picture.
 */
static int flush_draws = 2;
static int program_read_submit = 1;
static int narrow_writes = 0;
/*
 * Compiled default since 2026-12-17: one submit per run of consecutive
 * picture-reading draws. Same-boot A/B on home page swipes plus Control
 * Center open/close: coalesced 24-27 submits a frame and 4-5 ms of GL calls
 * against 39-42 submits and 7-10 ms uncoalesced, with the Control Center
 * capture clean. Runtime digit 8 selects the uncoalesced rule for the A/B.
 * (An earlier "coalesced default wedges 3 of 3 boots" observation was the GL
 * library linked against /usr/lib/libOSMesa.8.dylib instead of the patched
 * /private/var/vm one; see docs/COREANIMATION_GLES.md.)
 */
static int coalesce_reads = 1;
static int texture_written_submit = 1;
/* Mode 10: a picture-read submit only when its own framebuffer was drawn into
 * since the last submit. An earlier non-reading draw to another target does
 * not need to be in memory for this draw's gl_LastFragData. */
static int read_only_dirty_fb = 1;
/* The texture-written hazard checks only the units the current program's
 * active sampler uniforms actually use (all bound units otherwise). Part of
 * the compiled default since 2026-12-18; runtime mode 0 turns both off. */
static int only_sampled_textures = 1;

/*
 * What each of those submits costs at the boundary: every glFlush below is a
 * batch flush in the driver, a kernel submission and a fence. The draw times
 * carry them because they happen inside a draw, so the summary could not say
 * how much of a draw was the submit and how much the drawing. Timed here, with
 * the reason, so a change in the flush rule can be weighed against its cost.
 */
static void
flush_for(struct eagl *e, unsigned cause)
{
	uint64_t began = now_us();
	uint64_t took;

	glFlush();
	e->dirty_fb_count = 0;
	took = now_us() - began;
	if (took > e->fetch_flush_max) {
		e->fetch_flush_max = took;
	}
	e->fetch_flush_us += took;
	e->fetch_flush_n++;
	if (cause < 5) {
		e->fetch_cause[cause]++;
	}
}

/*
 * Whether the draw about to happen samples a texture something has been
 * drawn into since the last submit. That hazard applies to a picture-reading
 * draw as much as to any other: a program that reads the picture still
 * samples its bound textures, and skipping the check there left a vibrant
 * layer over a freshly rendered texture with the texture's old contents
 * (the Calendar icon / media button / switcher preview glitches of
 * 2026-12-17).
 */
static uint32_t sampled_units(struct eagl *e);

static bool
samples_written_texture(struct eagl *e)
{
	if (!texture_written_submit) {
		return false;
	}
	uint32_t units = only_sampled_textures ? sampled_units(e) : 0xff;
	for (unsigned i = 0; i < 8; i++) {
		if (e->bound[i] == 0 || !(units & (1u << i))) {
			continue;
		}
		for (unsigned k = 0; k < e->written_count; k++) {
			if (e->written[k] == e->bound[i]) {
				return true;
			}
		}
	}
	return false;
}

/*
 * The framebuffers drawn into since the last submit. Any flush submits all
 * pending draws, so it clears the list; each draw adds the framebuffer it is
 * about to render into. The picture-read rule in mode 10 only needs this
 * draw's own target to have earlier draws in memory.
 */
static void
dirty_mark(struct eagl *e)
{
	for (unsigned i = 0; i < e->dirty_fb_count; i++) {
		if (e->dirty_fb[i] == e->framebuffer) {
			return;
		}
	}
	if (e->dirty_fb_count < sizeof(e->dirty_fb) / sizeof(e->dirty_fb[0])) {
		e->dirty_fb[e->dirty_fb_count++] = e->framebuffer;
	}
}

static bool
framebuffer_dirty(struct eagl *e)
{
	for (unsigned i = 0; i < e->dirty_fb_count; i++) {
		if (e->dirty_fb[i] == e->framebuffer) {
			return true;
		}
	}
	return false;
}

static void
flush_before_draw(struct eagl *e)
{
	if (flush_draws == 0) {
		e->fetch_run = 0;
		return;
	}
	if (flush_draws == 1) {
		flush_for(e, 4);
		e->written_count = 0;
		e->fetch_flushes++;
		e->fetch_run = 0;
		return;
	}
	/*
	 * 2 (the default, runtime mode 0): the draw reads a texture something has been drawn into
	 * since the last submit, or its shader reads the picture it draws into (gl_LastFragData,
	 * EXT_shader_framebuffer_fetch). The picture-reading submit is coalesced: one per run of
	 * consecutive picture-reading draws (the hardware orders those among themselves), because
	 * an earlier draw that did not read the picture may not have left it in memory yet.
	 * Runtime mode 4 skips that submit but keeps the fetch flush; mode 1
	 * glitched on the phone during blur/switcher transitions (it skipped
	 * both), so 0 keeps the submit.
	 */
	if (e->program_reads_picture) {
		if (samples_written_texture(e)) {
			flush_for(e, 1);
			e->written_count = 0;
			e->fetch_flushes++;
		} else if (program_read_submit &&
		    (!coalesce_reads || e->fetch_run == 0) &&
		    (!read_only_dirty_fb || framebuffer_dirty(e))) {
			flush_for(e, 0);
			e->written_count = 0;
			e->fetch_flushes++;
		}
		e->fetch_run = 1;
		return;
	}
	e->fetch_run = 0;
	if (samples_written_texture(e)) {
		flush_for(e, 1);
		e->written_count = 0;
		e->fetch_flushes++;
	}
}

static void
written_mark(struct eagl *e, GLuint texture)
{
	if (texture == 0) {
		return;
	}
	for (unsigned k = 0; k < e->written_count; k++) {
		if (e->written[k] == texture) {
			return;
		}
	}
	if (e->written_count >= sizeof(e->written) / sizeof(e->written[0])) {
		flush_for(e, 2);                /* (a submit is always safe, and it empties the list) */
		e->written_count = 0;
		return;
	}
	e->written[e->written_count++] = texture;
}

/*
 * Mode 4 narrows the texture-written rule to what was actually drawn into:
 * the bind-time marks below are skipped, and this marks the colour target of
 * each draw instead (a framebuffer attachment that was only bound is not a
 * hazard). Modes 0-3 keep the bind-time marks they shipped with.
 */
static void
written_mark_draw(struct eagl *e)
{
	if (narrow_writes && e->colour != 0) {
		written_mark(e, e->colour);
	}
}

/*
 * The runtime flush switch: /private/var/vm/mondrian-gl-flush holds one digit.
 *   0: today (program-read and texture-written submits, fetch flush on)
 *   1: texture-written submits only (no program-read submit, fetch flush off)
 *   2: like 1, texture-written only for textures actually drawn into
 *   3: no shim submits at all (draws only, fetch flush off)
 * Read every 120 frames in frame_end; a change resets the profile counters so
 * the next `mondrian-gl: profile/submits` lines describe this mode alone.
 * Without the file the boot arguments decide, as before.
 */
static int flush_mode = -1;

static void
flush_stats_reset(struct eagl *e)
{
	e->stat_frames = 0;
	e->all_calls = e->all_draws = e->all_triangles = 0;
	e->readback_us = e->wait_us = e->attach_us = e->flush_us = e->frame_us = e->gl_us = 0;
	e->frames_on_p = e->frames_on_e = 0;
	e->most_calls = e->most_triangles = 0;
	e->fetch_flush_us_all = e->fetch_flush_n_all = e->fetch_flush_max_all = 0;
	bzero(e->fetch_cause_all, sizeof(e->fetch_cause_all));
}

static void
flush_mode_poll(struct eagl *e)
{
	char text[16];
	ssize_t got;
	int fd, mode = -1;

	fd = open("/private/var/vm/mondrian-gl-flush", O_RDONLY);
	if (fd < 0) {
		flush_mode = -1;
		return;
	}
	got = read(fd, text, sizeof(text) - 1);
	if (got > 0) {
		text[got] = '\0';
		mode = atoi(text);
	}
	close(fd);
	if (mode < 0 || mode == flush_mode) {
		return;
	}
	flush_mode = mode;
	/*
	 * Every mode checks the sampled-texture hazard on all draws (since
	 * 2026-12-17); the switches below only change the picture-read submit,
	 * the written-texture submit, the narrow (draw-time) mark and the
	 * fetch flush:
	 *
	 *   0  picture-read submit (coalesced, the compiled default rule)
	 *   1  written-texture only (the old experimental mode 1)
	 *   2  written-texture only, narrow marks (old mode 2)
	 *   3  no shim submits at all
	 *   4  no picture-read submit, written-texture + fetch flush
	 *   5  no picture-read submit, narrow marks + fetch flush
	 *   6  picture-read submit + narrow marks + fetch flush
	 *   7  picture-read submit + written-texture, no fetch flush
	 *   8  the uncoalesced picture-read submit (runtime A/B)
	 *   9  no picture-read submit, no written-texture submit, fetch flush
	 *   10 picture-read submit only if the draw's own framebuffer was drawn into
	 *   11 only the texture units the current program samples are checked
	 *   12 mode 11 plus the mode 10 dirty-framebuffer picture-read rule
	 *   13 mode 12 with the plain picture-read fetch flush off
	 */
	flush_draws = 2;
	program_read_submit = 0;
	narrow_writes = 0;
	coalesce_reads = 1;
	texture_written_submit = 1;
	fetch_flush_on = 1;
	read_only_dirty_fb = 0;
	only_sampled_textures = 0;
	switch (mode) {
	case 0:
		program_read_submit = 1;
		fetch_flush_on = 1;
		read_only_dirty_fb = 0;
		only_sampled_textures = 0;
		break;
	case 1:
		fetch_flush_on = 0;
		break;
	case 2:
		narrow_writes = 1;
		fetch_flush_on = 0;
		break;
	case 3:
		flush_draws = 0;
		fetch_flush_on = 0;
		break;
	case 4:
		break;
	case 5:
		narrow_writes = 1;
		break;
	case 6:
		program_read_submit = 1;
		narrow_writes = 1;
		break;
	case 7:
		program_read_submit = 1;
		texture_written_submit = 1;
		fetch_flush_on = 0;
		break;
	case 8:
		program_read_submit = 1;
		coalesce_reads = 0;
		break;
	case 10:
		program_read_submit = 1;
		read_only_dirty_fb = 1;
		break;
	case 11:
		program_read_submit = 1;
		only_sampled_textures = 1;
		break;
	case 12:
		program_read_submit = 1;
		read_only_dirty_fb = 1;
		only_sampled_textures = 1;
		break;
	case 13:
		program_read_submit = 1;
		read_only_dirty_fb = 1;
		only_sampled_textures = 1;
		fetch_flush_on = 0;
		break;
	default:
		texture_written_submit = 0;
		break;
	}
	e->written_count = 0;
	e->dirty_fb_count = 0;
	flush_stats_reset(e);
	say("mondrian-gl: flush mode %d (%s), profile counters reset\n", mode,
	    mode == 0 ? "default" :
	    mode == 1 ? "written textures only" :
	    mode == 2 ? "written textures, narrow" :
	    mode == 3 ? "no shim submits" :
	    mode == 4 ? "no picture-read submit, fetch flush on" :
	    mode == 5 ? "narrow textures, fetch flush on" :
	    mode == 6 ? "narrow textures" :
	    mode == 7 ? "no fetch flush" :
	    mode == 8 ? "uncoalesced picture-read submit" :
	    mode == 10 ? "picture-read submit only for a dirty framebuffer" :
	    mode == 11 ? "written textures only on sampled units" :
	    mode == 12 ? "dirty framebuffer and sampled units" :
	    mode == 13 ? "mode 12 without fetch flush" :
	    "written textures off");

}

static void
blitbox_poll(void)
{
	char text[8];
	ssize_t got;
	int fd, on = 0, old = blit_box_on;
	static bool first = true;

	fd = open("/private/var/vm/mondrian-gl-blitbox", O_RDONLY);
	if (fd >= 0) {
		got = read(fd, text, sizeof(text) - 1);
		if (got > 0) {
			text[got] = '\0';
			on = atoi(text) != 0;
		}
		close(fd);
	}
	blit_box_on = on;
	if (first || on != old) {
		first = false;
		say("mondrian-gl: scissor blit %s\n", on ? "on" : "off");
	}
}

static void
fetch_flush(struct eagl *e)
{
	if (e->picture_read) {
		return;
	}
	e->picture_read = true;
	if (!fetch_flush_on) {
		return;
	}
	if (read_only_dirty_fb && !framebuffer_dirty(e)) {
		return;
	}
	flush_for(e, 3);
	if (fetch_flushes_told++ < 4) {
		say("mondrian-gl: a draw that reads the picture follows one that does not: flushed first (%u)\n",
		    e->fetch_flushes);
	}
	e->fetch_flushes++;
}

static bool
plain_draw_begin(struct eagl *e, GLint enabled[4])
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static uint8_t said[90];
	unsigned function = ca_context != NULL ? *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) : 90;      /* (90: not known yet) */
	GLint rows = 0;
	GLuint program;

	if (e->program == 0) {
		e->line.vrd += function == FUNCTION_VARIABLE_DOWNSAMPLE;
		e->line.vrb += function == FUNCTION_VARIABLE_BLUR;
	}

	if (e->unclear != 0 && reads_what_it_writes(e)) {
		e->unclear = 0;
	}
	clear_now(e);
	if (e->program != 0) {
		return false;
	}
	/*
	 * CoreAnimation's luma boost (66) and EDR scale (61): passes over the picture that is already
	 * there (luma_boost_fragment has both), drawn last in the frame, with no texture of the
	 * picture's own. They are drawn before the rule below that leaves a draw with no texture alone,
	 * since what they add is wanted.
	 */
	if (plain_draws != 0 && e->framebuffer != 0 && function == FUNCTION_LUMA_BOOST && luma_boost_on &&
	    function_given[function] >= 3) {
		if (e->boost == 0 && !e->no_boost) {
			if (driver_fetches()) {
				e->boost = plain_program(luma_boost_fragment, "CoreAnimation's luma boost, by the picture's luma");
				e->boost_fetch = e->boost != 0;
			}
			if (e->boost == 0) {
				e->boost = plain_program(luma_boost_plain_fragment, "CoreAnimation's luma boost, at the floor of a black picture");
			}
			e->no_boost = e->boost == 0;
			if (e->boost != 0) {
				e->boost_matrix = glGetUniformLocation(e->boost, "vertex_matrix");
				e->boost_numbers = glGetUniformLocation(e->boost, "boost");
			}
		}
		program = e->boost;
		if (program == 0) {
			census_draw(e, function, CENSUS_NOT_DRAWN);
			return false;
		}
		e->reads_picture = true;
		census_draw(e, function, CENSUS_BOOST);
		glUseProgram(program);
		glUniformMatrix4fv(e->boost_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform3fv(e->boost_numbers, 1, function_values[function]);
		e->blended_ours = 1;            /* (it adds itself: ONE, ONE, and the alpha untouched) */
		e->blended_was = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->blended_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->blended_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->blended_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->blended_func[3]);
		glEnable(GL_BLEND);
		glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
		if (!said[function]) {
			said[function] = 1;
			say("mondrian-gl: the luma boost of function %u (%s) is added to the picture: scale %g, of headroom %g, "
			    "amplitude %g%s\n", function, census_name(function), (double)function_values[function][0],
			    (double)function_values[function][1], (double)function_values[function][2],
			    e->boost_fetch ? "" : " (at the floor of a black picture: this driver reads no picture)");
		}
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (plain_draws != 0 && e->framebuffer != 0 && function == FUNCTION_EDR_SCALE && edr_scale_on &&
	    function_given[function] >= 2) {
		const GLfloat *factors = function_values[function];
		bool apply;

		if (e->edr == 0 && !e->no_edr) {
			if (driver_fetches()) {
				e->edr = plain_program(edr_scale_fragment, "CoreAnimation's EDR scale, over the picture");
				e->edr_fetch = e->edr != 0;
			}
			if (e->edr == 0) {
				e->edr = plain_program(edr_scale_plain_fragment, "CoreAnimation's EDR scale, with nothing to apply");
			}
			e->no_edr = e->edr == 0;
			if (e->edr != 0) {
				e->edr_matrix = glGetUniformLocation(e->edr, "vertex_matrix");
				e->edr_factors = glGetUniformLocation(e->edr, "factors");
			}
		}
		program = e->edr;
		if (program == 0) {
			census_draw(e, function, CENSUS_NOT_DRAWN);
			return false;
		}
		apply = e->edr_fetch && factors[0] == factors[0] && factors[1] == factors[1] && factors[0] > 0 &&
		    factors[1] > 0 && factors[0] < 1e30f && factors[1] < 1e30f;
		e->reads_picture = true;
		census_draw(e, function, CENSUS_EDR);
		glUseProgram(program);
		glUniformMatrix4fv(e->edr_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform2fv(e->edr_factors, 1, factors);
		e->blended_ours = 1;
		e->blended_was = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->blended_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->blended_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->blended_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->blended_func[3]);
		if (apply) {
			glDisable(GL_BLEND);            /* (the program writes the picture it has scaled) */
		} else {
			glEnable(GL_BLEND);             /* (no headroom to apply: the picture stays exactly as it is) */
			glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ZERO, GL_ONE);
		}
		if (!said[function]) {
			said[function] = 1;
			say("mondrian-gl: the EDR scale of function %u (%s): factors %g and %g, %s\n", function,
			    census_name(function), (double)factors[0], (double)factors[1],
			    apply ? "applied in 2.2 gamma" : "no headroom to apply, the picture is left as it is");
		}
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (vblur_on && reads_what_it_writes(e) && function_given[FUNCTION_VARIABLE_DOWNSAMPLE] != 0) {
		static unsigned told;

		vblur_level(e, (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0]);
		census_draw(e, function, CENSUS_LEVEL);
		if (told++ < 8) {
			say("mondrian-gl: a blur whose radius varies: level %d of texture %u made of level %d\n",
			    (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0] + 1, e->bound[0],
			    (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0]);
		}
		return false;
	}
	/*
	 * Nor is any other draw with no program that would read the very texture it draws into. The
	 * window server's snapshots end with one: function 61 ("edr", by its numbers the display's
	 * headroom, infinite: nothing to change) over the whole picture, with that picture as its
	 * texture. Drawn as the picture it is given, it read what the GPU had not yet written out of
	 * its own memory -- nothing -- and wrote that over everything: every launch image SpringBoard
	 * keeps came out black, and with it the zoom that opens an application the first time.
	 */
	if (!plain_draws || (plain_draws == 1 && e->bound[0] == 0) || reads_what_it_writes(e) ||
	    (e->colour != 0 && e->colour == e->bound[0])) {
		census_draw(e, function, CENSUS_NOT_DRAWN);
		return false;
	}
	if (function < 90 && !said[function]) {
		said[function] = 1;
		say("mondrian-gl: a draw with no program is CoreAnimation's function %u (\"%s\")\n", function, census_name(function));
	}
	if ((int)function == trace_function && --trace_function_after == 0) {
		trace_function_met = 1;
	}
	e->blended = 0;
	e->reads_picture = false;
	if (e->bound[0] != 0 && plain_draws != 3 && function < 90 && ((function == FUNCTION_VIBRANT_MATRIX && fetch_offered) ||
	    function == FUNCTION_MATRIX_PREMULTIPLIED) && function_given[function] == 20) {
		bool vibrant = function == FUNCTION_VIBRANT_MATRIX;

		if (vibrant && e->vibrant == 0 && !e->no_vibrant) {
			e->vibrant = plain_program(vibrant_fragment, "a colour matrix over what is behind");
			e->no_vibrant = e->vibrant == 0;        /* (a library without the extension: Mesa's software one) */
			if (e->vibrant != 0) {
				e->vibrant_matrix = glGetUniformLocation(e->vibrant, "vertex_matrix");
				e->vibrant_colours = glGetUniformLocation(e->vibrant, "colours");
			}
		} else if (!vibrant && e->masking == 0 && !e->no_masking) {
			e->masking = plain_program(masking_fragment, "a colour matrix over premultiplied pixels");
			e->no_masking = e->masking == 0;
			if (e->masking != 0) {
				e->masking_matrix = glGetUniformLocation(e->masking, "vertex_matrix");
				e->masking_colours = glGetUniformLocation(e->masking, "colours");
			}
		}
		if (vibrant && e->no_vibrant) {
			census_draw(e, function, CENSUS_NOT_DRAWN);     /* better nothing than the mask as a picture */
			return false;
		}
		program = vibrant ? e->vibrant : e->masking;
		if (program == 0) {
			census_draw(e, function, CENSUS_NOT_DRAWN);     /* (it could not be made: nothing is drawn rather than with none) */
			return false;
		}
		census_draw(e, function, vibrant ? CENSUS_VIBRANT : CENSUS_MASKING);
		glUseProgram(program);
		set_texture_size(program, e->bound[0], e);
		glUniformMatrix4fv(vibrant ? e->vibrant_matrix : e->masking_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform4fv(vibrant ? e->vibrant_colours : e->masking_colours, 5, function_values[function]);
		e->reads_picture = true;
		if (vibrant && glIsEnabled(GL_BLEND)) {
			e->blended = 1;                 /* the program has blended already */
			glDisable(GL_BLEND);
		}
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (vblur_on && e->bound[0] != 0 && e->bound[1] != 0 && function == FUNCTION_VARIABLE_BLUR && function_given[function] >= 2) {
		struct vblur_chain *chain = vblur_chain_of(e, e->bound[0], false);

		if (chain != NULL && chain->made > 0 && vblur_draw_begin(e, chain, enabled)) {
			e->reads_picture = true;
			census_draw(e, function, CENSUS_VBLUR);
			return true;
		}
	}
	if (e->bound[0] != 0 && plain_draws != 3 && function == FUNCTION_DOWNSAMPLE_8 && function_given[function] == 8) {
		if (e->box == 0 && !e->no_box) {
			e->box = plain_program(box_fragment, "eight times smaller, sixteen samples");
			e->no_box = e->box == 0;
			if (e->box != 0) {
				e->box_matrix = glGetUniformLocation(e->box, "vertex_matrix");
				e->box_places = glGetUniformLocation(e->box, "places");
			}
		}
		if (e->box == 0) {
			census_draw(e, function, CENSUS_NOT_DRAWN);
			return false;
		}
		census_draw(e, function, CENSUS_BOX);
		glUseProgram(e->box);
		set_texture_size(e->box, e->bound[0], e);
		glUniformMatrix4fv(e->box_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform2fv(e->box_places, 4, function_values[function]);
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (e->bound[0] != 0 && e->bound[1] != 0) {
		glActiveTexture(GL_TEXTURE0 + 1);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &rows);
		glActiveTexture(GL_TEXTURE0 + e->unit);
	}
	if (rows == 1) {
		if (e->lookup == 0 && !e->no_lookup) {
			e->lookup = plain_program(table_fragment, "through a table");
			e->no_lookup = e->lookup == 0;
			if (e->lookup != 0) {
				e->lookup_matrix = glGetUniformLocation(e->lookup, "vertex_matrix");
				glUseProgram(e->lookup);
				glUniform1i(glGetUniformLocation(e->lookup, "table"), 1);
			}
		}
		program = e->lookup;
	} else {
		if (e->plain == 0 && !e->no_plain) {
			e->plain = plain_program(plain_fragment, "as they are");
			e->no_plain = e->plain == 0;
			if (e->plain != 0) {
				e->plain_matrix = glGetUniformLocation(e->plain, "vertex_matrix");
				e->plain_textured = glGetUniformLocation(e->plain, "textured");
			}
		}
		program = e->plain;
	}
	if (program == 0) {
		census_draw(e, function, CENSUS_NOT_DRAWN);     /* (it could not be made: nothing is drawn rather than with none) */
		return false;
	}
	census_draw(e, function, rows == 1 ? CENSUS_TABLE : CENSUS_PLAIN);
	glUseProgram(program);
	set_texture_size(program, e->bound[0], e);
	glUniformMatrix4fv(program == e->plain ? e->plain_matrix : e->lookup_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
	if (program == e->plain) {
		glUniform1f(e->plain_textured, e->bound[0] != 0 ? 1 : 0);
	}
	for (GLuint i = 0; i < 3; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	if (eagl_tracing || e->plain_said < 4) {
		const GLfloat *position = e->arrays[0].pointer, *where = e->arrays[2].pointer;

		e->plain_said++;
		say("mondrian-gl: a draw with no program, into framebuffer %u: texture %u on the first unit%s; arrays %d %d %d; first "
		    "corner %g %g, texture coordinates %g %g\n", e->framebuffer, e->bound[0], rows == 1 ? ", a table on the second" : "",
		    enabled[0], enabled[1], enabled[2], position ? (double)position[0] : 0, position ? (double)position[1] : 0,
		    where ? (double)where[0] : 0, where ? (double)where[1] : 0);
	}
	return true;
}

static void
plain_draw_end(struct eagl *e, const GLint enabled[4])
{
	for (GLuint i = 0; i < 4; i++) {
		if (!enabled[i]) {
			glDisableVertexAttribArray(i);
		}
	}
	if (e->vblur_bound) {
		/* the textures of units 2 to 5 back as CoreAnimation had them */
		for (unsigned k = 2; k < 6; k++) {
			glActiveTexture(GL_TEXTURE0 + k);
			glBindTexture(GL_TEXTURE_2D, e->bound[k]);
		}
		glActiveTexture(GL_TEXTURE0 + e->unit);
		e->vblur_bound = false;
	}
	glUseProgram(0);
	if (e->blended) {
		glEnable(GL_BLEND);
		e->blended = 0;
	}
	if (e->blended_ours) {
		e->blended_ours = 0;
		(e->blended_was ? glEnable : glDisable)(GL_BLEND);
		glBlendFuncSeparate((GLenum)e->blended_func[0], (GLenum)e->blended_func[1], (GLenum)e->blended_func[2],
		    (GLenum)e->blended_func[3]);
	}
}

static bool
sampler_type(GLenum type)
{
	/* GL_SAMPLER_2D, _3D, _CUBE, _2D_SHADOW, _2D_ARRAY and the integer forms */
	return type == 0x8b5e || type == 0x8b5f || type == 0x8b60 || type == 0x8b62 ||
	    type == 0x8dc1 || type == 0x8dc4 || type == 0x8dc5 ||
	    (type >= 0x8dca && type <= 0x8dd7);
}

static struct eagl_sampler_program *
sampler_program_of(struct eagl *e, GLuint program)
{
	struct eagl_sampler_program *sp;

	for (unsigned i = 0; i < e->sampler_program_count; i++) {
		if (e->sampler_programs[i].program == program) {
			return &e->sampler_programs[i];
		}
	}
	if (program == 0 || e->sampler_program_count >= EAGL_SAMPLER_PROGRAMS) {
		return NULL;
	}
	sp = &e->sampler_programs[e->sampler_program_count++];
	memset(sp, 0, sizeof(*sp));
	sp->program = program;
	GLint uniforms = 0;
	glGetProgramiv(program, 0x8b86, &uniforms);       /* GL_ACTIVE_UNIFORMS */
	for (GLint i = 0; i < uniforms && i < 96; i++) {
		GLchar name[96];
		GLsizei length = 0, size = 0;
		GLenum type = 0;
		glGetActiveUniform(program, (GLuint)i, sizeof(name), &length, &size, &type, name);
		if (!sampler_type(type)) {
			continue;
		}
		if (size > 1 || sp->count >= EAGL_SAMPLER_UNITS) {
			sp->unknown = true;
			break;
		}
		GLint loc = glGetUniformLocation(program, name);
		if (loc >= 0) {
			sp->loc[sp->count] = loc;
			sp->unit[sp->count] = 0;              /* GL's default sampler value */
			sp->count++;
		}
	}
	return sp;
}

static uint32_t
sampled_units(struct eagl *e)
{
	struct eagl_sampler_program *sp = e->samplers;

	if (sp == NULL) {
		/* CoreAnimation's no-program filters we draw ourselves read units 0 and 1. */
		return e->program == 0 ? 0x03 : 0xff;
	}
	if (sp->unknown) {
		return 0xff;
	}
	uint32_t mask = 0;
	for (uint8_t i = 0; i < sp->count; i++) {
		if (sp->unit[i] >= 0 && sp->unit[i] < EAGL_SAMPLER_UNITS) {
			mask |= 1u << sp->unit[i];
		}
	}
	return mask;
}

static void
my_glUniform1i(void *context, GLint location, GLint x)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_UNIFORM_1I);
	if (eagl_tracing) {
		eagl_trace("glUniform1i(%d, %d)\n", location, x);
	}
	if (e->samplers != NULL && !e->samplers->unknown) {
		for (uint8_t i = 0; i < e->samplers->count; i++) {
			if (e->samplers->loc[i] == location) {
				e->samplers->unit[i] = x;
				break;
			}
		}
	}
	glUniform1i(location, x);
	EAGL_LEAVE(e, MONDIAN_GL_UNIFORM_1I);
}

static void
my_glUseProgram(void *context, GLuint program)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_USE_PROGRAM);
	if (eagl_tracing) {
		eagl_trace("glUseProgram(%u)\n", program);
	}
	e->program = program;
	e->samplers = sampler_program_of(e, program);
	e->program_reads_picture = false;
	for (unsigned i = 0; i < e->fetch_program_count; i++) {
		if (e->fetch_programs[i] == program) {
			e->program_reads_picture = true;
			break;
		}
	}
	glUseProgram(program);
	EAGL_LEAVE(e, MONDIAN_GL_USE_PROGRAM);
}

static void
my_glActiveTexture(void *context, GLenum unit)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_ACTIVE_TEXTURE);
	if (eagl_tracing) {
		eagl_trace("glActiveTexture(%#x)\n", unit);
	}
	e->unit = unit - 0x84c0;
	glActiveTexture(unit);
	EAGL_LEAVE(e, MONDIAN_GL_ACTIVE_TEXTURE);
}

static void
my_glUniformMatrix4fv(void *context, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_UNIFORM_MATRIX_4FV);
	if (eagl_tracing) {
		eagl_trace("glUniformMatrix4fv(%d, %d, %d, %p)\n", location, count, transpose, (const void *)value);
		eagl_trace_floats(value, 16);
	}
	e->matrix = value;
	glUniformMatrix4fv(location, count, transpose, value);
	EAGL_LEAVE(e, MONDIAN_GL_UNIFORM_MATRIX_4FV);
}

static void
my_glVertexAttribPointer(void *context, GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
    const void *pointer)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_VERTEX_ATTRIB_POINTER);
	if (eagl_tracing) {
		eagl_trace("glVertexAttribPointer(%u, %d, %#x, %d, %d, %p)\n", index, size, type, normalized, stride, pointer);
	}
	if (index < 8) {
		e->arrays[index].pointer = pointer;
		e->arrays[index].stride = stride;
		e->arrays[index].size = size;
		e->arrays[index].type = type;
	}
	glVertexAttribPointer(index, size, type, normalized, stride, pointer);
	EAGL_LEAVE(e, MONDIAN_GL_VERTEX_ATTRIB_POINTER);
}

/*
 * The first draw that reads one of those small shown surfaces (icon_texture_shown()) says what it
 * was made with: a texture that is right and a draw that is clipped, scissored or not blended
 * look the same on the screen. Once a texture, and only for those, so it costs nothing else.
 */
static void
draw_reads_icon(struct eagl *e)
{
	static bool said[ICON_TEXTURES];
	GLint blend[2] = { 0, 0 }, scissor[4] = { 0, 0, 0, 0 }, view[4] = { 0, 0, 0, 0 };
	unsigned at;

	if (icon_textures_count == 0) {
		return;
	}
	for (at = 0; at < icon_textures_count; at++) {
		if (!said[at] && icon_textures[at] == e->bound[0]) {
			break;
		}
	}
	if (at == icon_textures_count) {
		return;
	}
	said[at] = true;
	glGetIntegerv(GL_BLEND_SRC_RGB, &blend[0]);
	glGetIntegerv(GL_BLEND_DST_RGB, &blend[1]);
	glGetIntegerv(GL_SCISSOR_BOX, scissor);
	glGetIntegerv(GL_VIEWPORT, view);
	say("mondrian-gl: a draw reads texture %u, a small shown surface: into framebuffer %u (texture %u), %s %#x %#x, "
	    "%s %d,%d %dx%d, viewport %d,%d %dx%d, program %u\n", e->bound[0], e->framebuffer, e->colour,
	    glIsEnabled(GL_BLEND) ? "blend on" : "blend off", blend[0], blend[1],
	    glIsEnabled(GL_SCISSOR_TEST) ? "scissor on" : "no scissor", scissor[0], scissor[1], scissor[2], scissor[3],
	    view[0], view[1], view[2], view[3], e->program);
}

static void
my_glDrawArrays(void *context, GLenum mode, GLint first, GLsizei count)
{
	struct eagl *e = eagl_resolve(context);
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, MONDIAN_GL_DRAW_ARRAYS);
	bind_nothing(e);
	draw_reads_icon(e);
	drawing(e);
	count_spans(e, mode, count);
	e->draws++;
	e->triangles += triangles_of(mode, count);
	if (eagl_tracing) {
		eagl_trace("glDrawArrays(%#x, %d, %d)\n", mode, first, count);
		trace_draw(e, 0, NULL, first, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, 0, NULL, first, count);
	}
	flush_before_draw(e);
	written_mark_draw(e);
	if (group_draw_begin(e, enabled)) {
		dirty_mark(e);
		glDrawArrays(mode, first, count);
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
		if (plain && e->reads_picture) {
			fetch_flush(e);                 /* (before the draw, not after it: see fetch_flush()) */
		}
		dirty_mark(e);
		glDrawArrays(mode, first, count);
		if (plain) {
			plain_draw_end(e, enabled);
		}
		if (!(plain && e->reads_picture)) {
			e->picture_read = false;
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	EAGL_LEAVE(e, MONDIAN_GL_DRAW_ARRAYS);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

/* What the draw is made of, before Mesa's state tracker trips over it (first four draws only). */
static void
dump_draw_state(void)
{
	static unsigned dumps;
	GLint program = 0, max = 0;

	if (dumps >= 4) {
		return;
	}
	dumps++;
	glGetIntegerv(GL_CURRENT_PROGRAM, &program);
	glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &max);
	say("mondrian-gl: draw state %u: program %d, %d attribs\n", dumps, program, max);
	for (GLint i = 0; i < max; i++) {
		GLint enabled = 0, buffer = 0, size = 0, kind = 0, stride = 0, normalized = 0;
		void *pointer = NULL;

		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
		if (enabled == 0) {
			continue;
		}
		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &kind);
		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
		glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized);
		glGetVertexAttribPointerv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
		say("mondrian-gl:   attrib %d: buffer %d, size %d, type %#x, stride %d, normalized %d, pointer %p\n",
		    i, buffer, size, kind, stride, normalized, pointer);
	}
}

/* A draw of CoreAnimation's own that has bound no texture reads this instead of white. */
static void
bind_nothing(struct eagl *e)
{
	if (e->program != 0 && e->bound[0] == 0 && e->nothing != 0) {
		if (e->empty_said++ < 4) {
			say("mondrian-gl: a draw with CoreAnimation's program %u and no texture on unit 0 (function %u): drawn as nothing\n",
			    e->program, ca_context != NULL ? *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) : 90);
		}
		glBindTexture(GL_TEXTURE_2D, e->nothing);
		e->bound[0] = e->nothing;
	}
}

static void
my_glDrawElements(void *context, GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	struct eagl *e = eagl_resolve(context);
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, MONDIAN_GL_DRAW_ELEMENTS);
	bind_nothing(e);
	draw_reads_icon(e);
	dump_draw_state();
	drawing(e);
	count_spans(e, mode, count);
	e->draws++;
	e->triangles += triangles_of(mode, count);
	if (eagl_tracing) {
		eagl_trace("glDrawElements(%#x, %d, %#x, %p)\n", mode, count, type, indices);
		trace_draw(e, type, indices, 0, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, type, indices, 0, count);
	}
	flush_before_draw(e);
	written_mark_draw(e);
	if (group_draw_begin(e, enabled)) {
		dirty_mark(e);
		glDrawElements(mode, count, type, indices);
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
		if (plain && e->reads_picture) {
			fetch_flush(e);
		}
		dirty_mark(e);
		glDrawElements(mode, count, type, indices);
		if (plain) {
			plain_draw_end(e, enabled);
		}
		if (!(plain && e->reads_picture)) {
			e->picture_read = false;
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	EAGL_LEAVE(e, MONDIAN_GL_DRAW_ELEMENTS);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

/*
 * glmark=1: paint the whole render target magenta just before the frame is
 * handed on. The kernel's mondrianfb_probe (`0227`) reads the surface the panel
 * scans, so magenta there proves that a shader draw reached the memory the
 * panel reads, and zeros prove it did not. That is the one question
 * glReadPixels cannot answer: its own copy is a GPU blit too, so a broken blit
 * and a broken draw both read black.
 */
static int mark_draws;                  /* boot-arg glmark=1 */

static void
mark_draw(void)
{
	static GLuint program;
	static int tried;
	GLint previous_program = 0;
	GLboolean blend, depth, scissor;
	static const char *vertex_source =
	    "attribute vec2 p;\n"
	    "void main() { gl_Position = vec4(p, 0.0, 1.0); }\n";
	static const char *fragment_source =
	    "void main() { gl_FragColor = vec4(1.0, 0.0, 1.0, 1.0); }\n";
	static const float vertices[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

	if (!mark_draws) {
		return;
	}
	if (!tried) {
		GLuint vs, fs;

		tried = 1;
		vs = glCreateShader(GL_VERTEX_SHADER);
		fs = glCreateShader(GL_FRAGMENT_SHADER);
		program = glCreateProgram();
		glShaderSource(vs, 1, &vertex_source, NULL);
		glCompileShader(vs);
		glShaderSource(fs, 1, &fragment_source, NULL);
		glCompileShader(fs);
		glAttachShader(program, vs);
		glAttachShader(program, fs);
		glBindAttribLocation(program, 0, "p");
		glLinkProgram(program);
		glDeleteShader(vs);
		glDeleteShader(fs);
		while (glGetError() != 0) {
		}
	}
	if (program == 0) {
		return;
	}
	glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
	blend = glIsEnabled(0x0be2 /* GL_BLEND */);
	depth = glIsEnabled(0x0b71 /* GL_DEPTH_TEST */);
	scissor = glIsEnabled(0x0c11 /* GL_SCISSOR_TEST */);
	glDisable(0x0c11 /* GL_SCISSOR_TEST */);
	glDisable(0x0be2 /* GL_BLEND */);
	glDisable(0x0b71 /* GL_DEPTH_TEST */);
	glColorMask(1, 1, 1, 1);
	glUseProgram(program);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, vertices);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray(0);
	glUseProgram((GLuint)previous_program);
	if (blend) {
		glEnable(0x0be2 /* GL_BLEND */);
	}
	if (depth) {
		glEnable(0x0b71 /* GL_DEPTH_TEST */);
	}
	if (scissor) {
		glEnable(0x0c11 /* GL_SCISSOR_TEST */);
	}
}

static void
my_glFinish(void *context)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_FINISH);
	if (eagl_tracing) {
		eagl_trace("glFinish()\n");
	}
	clear_now(e);
	mark_draw();
	glFinish();
	frame_end(e, true);
	EAGL_LEAVE(e, MONDIAN_GL_FINISH);
}

static void
my_glFlush(void *context)
{
	struct eagl *e = eagl_resolve(context);
	uint64_t began;

	EAGL_ENTER(e, MONDIAN_GL_FLUSH);
	if (eagl_tracing) {
		eagl_trace("glFlush()\n");
	}
	clear_now(e);
	mark_draw();
	began = now_us();
	glFlush();
	e->written_count = 0;
	e->flushing += now_us() - began;
	frame_end(e, false);
	EAGL_LEAVE(e, MONDIAN_GL_FLUSH);
}

/* APPLE_fence: wait for one object to be done with. Everything is done with after glFinish. */
static void
my_glFinishObjectAPPLE(void *context, GLenum object, GLint name)
{
	struct eagl *e = eagl_resolve(context);

	(void)object;
	(void)name;
	EAGL_ENTER(e, MONDIAN_GL_FINISH_OBJECT_APPLE);
	clear_now(e);
	glFinish();
	frame_end(e, true);
	EAGL_LEAVE(e, MONDIAN_GL_FINISH_OBJECT_APPLE);
}

static void
my_glDeleteTextures(void *context, GLsizei n, const GLuint *textures)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_DELETE_TEXTURES);
	clear_now(e);
	for (GLsizei i = 0; i < n; i++) {
		image_forget(e, textures[i]);
		vblur_forget(e, textures[i]);
		group_forget(e, textures[i]);
		if (textures[i] == e->colour) {
			e->colour = 0;          /* (a texture that is deleted leaves the framebuffer bound) */
		}
	}
	glDeleteTextures(n, textures);
	EAGL_LEAVE(e, MONDIAN_GL_DELETE_TEXTURES);
}

static const GLubyte *
my_glGetString(void *context, GLenum name)
{
	struct eagl *e = eagl_resolve(context);
	const GLubyte *string;

	EAGL_ENTER(e, MONDIAN_GL_GET_STRING);
	/* 0x8a1e is no name of OpenGL ES's; iOS's library answers it (the constructor of CA::OGL::GLESContext asks) */
	string = name == 0x8a1e ? (const GLubyte *)"" : glGetString(name);
	if (name == GL_EXTENSIONS && string != NULL && !fetch_offered) {
		static char without[8192];      /* (the list less that extension: see fetch_offered) */
		size_t used = 0;

		for (const char *word = (const char *)string; *word != 0;) {
			size_t length = strcspn(word, " ");

			if (strncmp(word, "GL_EXT_shader_framebuffer_fetch", 31) != 0 && used + length + 2 < sizeof(without)) {
				memcpy(without + used, word, length);
				used += length;
				without[used++] = ' ';
			}
			word += length + (word[length] == ' ');
		}
		without[used] = 0;
		string = (const GLubyte *)without;
	}
	say("mondrian-gl: asked for string %#x: %.900s\n", name, string ? (const char *)string : "(none)");
	EAGL_LEAVE(e, MONDIAN_GL_GET_STRING);
	return string;
}

static void
my_glGetIntegerv(void *context, GLenum name, GLint *values)
{
	struct eagl *e = eagl_resolve(context);
	static unsigned said;

	EAGL_ENTER(e, MONDIAN_GL_GET_INTEGERV);
	glGetIntegerv(name, values);
	if (said < 40) {
		said++;
		say("mondrian-gl: asked for number %#x: %d\n", name, values[0]);
	}
	EAGL_LEAVE(e, MONDIAN_GL_GET_INTEGERV);
}

static void
my_glTexImage2D(void *context, GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height, GLint border,
    GLenum format, GLenum type, const void *pixels)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_TEX_IMAGE_2D);
	if (level == 0) {
		GLint bound_texture = 0;

		note_format(pixels ? "filled" : "empty", (GLenum)internal, format, type, width, height);
		if (target == GL_TEXTURE_2D) {
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound_texture);
			note_created((GLuint)bound_texture, width, height, internal, type, 0);
		}
		/*
		 * A picture handed over by the window server: is it a photograph or
		 * a coverage mask? The lock screen's wallpaper is a 1326x1326 surface
		 * whose bytes are 0xFF everywhere, and painted as the picture it is,
		 * that is a white rectangle. Eight bytes and the share of 0xFF in the
		 * first row say which it is, once per size. The four quadrant pixels
		 * also say whether an image arrived coloured or already blank, which
		 * is the question the black photograph leaves: it is 800 x 600, so
		 * the old one-megapixel floor never asked about it.
		 */
		if (pixels != NULL && (size_t)width * (size_t)height >= 320u * 240u && level == 0 &&
		    (format == GL_BGRA || format == 0x1908) && type == GL_UNSIGNED_BYTE) {
			static unsigned said;
			const uint8_t *bytes = pixels;
			GLint unpack = 0;
			size_t count = (size_t)width * 4, all = 0;
			size_t stride;
			char quadrants[128];

			for (size_t at = 0; at < count; at++) {
				all += bytes[at] == 0xff;
			}
			glGetIntegerv(GL_UNPACK_ROW_LENGTH, &unpack);
			stride = ((size_t)unpack > 0 ? (size_t)unpack : (size_t)width) * 4;
			photo_quadrants(bytes, stride, (unsigned)width, (unsigned)height, 4, quadrants, sizeof(quadrants));
			if (said++ < 16) {
				say("mondrian-gl: a %dx%d picture (format %#x, %zu bytes a row): quadrants %s, %zu of %zu bytes "
				    "0xff\n", width, height, format, stride, quadrants, all, count);
			}
		}
	}
	if (eagl_tracing) {
		eagl_trace("glTexImage2D(%#x, %d, %#x, %d, %d, %d, %#x, %#x, %p)\n", target, level, internal, width, height, border,
		    format, type, pixels);
		if (pixels != NULL && type == 0x140b && format == GL_RGBA) {            /* half floats: the first and the last pixel */
			const uint16_t *half = pixels;

			eagl_trace("    half floats: %#x %#x %#x %#x ... %#x %#x %#x %#x\n", half[0], half[1], half[2], half[3],
			    half[4 * (width - 1)], half[4 * (width - 1) + 1], half[4 * (width - 1) + 2], half[4 * (width - 1) + 3]);
		}
	}
	clear_now(e);
	if (target == GL_TEXTURE_2D && e->unit < 8) {
		group_forget(e, e->bound[e->unit]);
	}
	uint64_t began = slow_calls_us != 0 ? now_us() : 0;
	glTexImage2D(target, level, (GLint)internal_format((GLenum)internal, format), width, height, border, format, type, pixels);
	if (began != 0 && now_us() - began >= slow_calls_us) {
		/* (with glslow=US: which pictures take long to hand over) */
		say("tl: slow-tex %dx%d level %d format %#x type %#x%s %llu at %llu\n", width, height, level, format, type,
		    pixels ? "" : " (empty)", now_us() - began, began);
	}
	EAGL_LEAVE(e, MONDIAN_GL_TEX_IMAGE_2D);
}

/* An upload into part of a texture: a group with a vibrant layer in it is made what it would have been first. */
static void
my_glTexSubImage2D(void *context, GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
    GLenum type, const void *pixels)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_TEX_SUB_IMAGE_2D);
	if (eagl_tracing) {
		eagl_trace("glTexSubImage2D(%#x, %d, %d, %d, %d, %d, %#x, %#x, %p)\n", target, level, x, y, width, height, format, type,
		    pixels);
	}
	clear_now(e);
	if (target == GL_TEXTURE_2D && e->unit < 8 && e->groups != NULL) {
		group_read(e, e->bound[e->unit]);
		group_forget(e, e->bound[e->unit]);
	}
	glTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
	EAGL_LEAVE(e, MONDIAN_GL_TEX_SUB_IMAGE_2D);
}

/* A copy of what is drawn into a texture: both made what they would have been first (see group_draw_begin()). */
static void
my_glCopyTexSubImage2D(void *context, GLenum target, GLint level, GLint x0, GLint y0, GLint x, GLint y, GLsizei width,
    GLsizei height)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_COPY_TEX_SUB_IMAGE_2D);
	if (eagl_tracing) {
		eagl_trace("glCopyTexSubImage2D(%#x, %d, %d, %d, %d, %d, %d, %d)\n", target, level, x0, y0, x, y, width, height);
	}
	clear_now(e);
	if (e->groups != NULL) {
		group_read(e, e->colour);
		if (target == GL_TEXTURE_2D && e->unit < 8) {
			group_read(e, e->bound[e->unit]);
			group_forget(e, e->bound[e->unit]);
		}
	}
	glCopyTexSubImage2D(target, level, x0, y0, x, y, width, height);
	EAGL_LEAVE(e, MONDIAN_GL_COPY_TEX_SUB_IMAGE_2D);
}

/*
 * CoreAnimation's own renderer reaches some of its full-screen quads through the
 * instanced entry points. They were left as generated forwarders, so those
 * draws never met plain_draw_begin()/group_draw_begin(), never appeared in a
 * trace, and drew with whatever program was current: a material whose backdrop
 * is one of them samples a picture nobody set up. Measured 2026-11-21: the
 * Control Center's module backdrop is such a quad, and this is the path it
 * takes. One instance is what CoreAnimation uses; more are passed through.
 */
static void
my_glDrawArraysInstancedEXT(void *context, GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
	struct eagl *e = eagl_resolve(context);
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, MONDIAN_GL_DRAW_ARRAYS_INSTANCED);
	bind_nothing(e);
	draw_reads_icon(e);
	drawing(e);
	count_spans(e, mode, count);
	e->draws++;
	e->triangles += triangles_of(mode, count) * (unsigned)(instances > 0 ? instances : 1);
	if (eagl_tracing) {
		eagl_trace("glDrawArraysInstancedEXT(%#x, %d, %d, %d)\n", mode, first, count, instances);
		trace_draw(e, 0, NULL, first, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, 0, NULL, first, count);
	}
	flush_before_draw(e);
	written_mark_draw(e);
	if (group_draw_begin(e, enabled)) {
		dirty_mark(e);
		glDrawArraysInstancedEXT(mode, first, count, instances);
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
		if (plain && e->reads_picture) {
			fetch_flush(e);
		}
		dirty_mark(e);
		glDrawArraysInstancedEXT(mode, first, count, instances);
		if (plain) {
			plain_draw_end(e, enabled);
		}
		if (!(plain && e->reads_picture)) {
			e->picture_read = false;
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	EAGL_LEAVE(e, MONDIAN_GL_DRAW_ARRAYS_INSTANCED);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

static void
my_glDrawElementsInstancedEXT(void *context, GLenum mode, GLsizei count, GLenum type, const void *indices,
    GLsizei instances)
{
	struct eagl *e = eagl_resolve(context);
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, MONDIAN_GL_DRAW_ELEMENTS_INSTANCED);
	bind_nothing(e);
	draw_reads_icon(e);
	dump_draw_state();
	drawing(e);
	count_spans(e, mode, count);
	e->draws++;
	e->triangles += triangles_of(mode, count) * (unsigned)(instances > 0 ? instances : 1);
	if (eagl_tracing) {
		eagl_trace("glDrawElementsInstancedEXT(%#x, %d, %#x, %p, %d)\n", mode, count, type, indices, instances);
		trace_draw(e, type, indices, 0, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, type, indices, 0, count);
	}
	flush_before_draw(e);
	written_mark_draw(e);
	if (group_draw_begin(e, enabled)) {
		dirty_mark(e);
		glDrawElementsInstancedEXT(mode, count, type, indices, instances);
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
		if (plain && e->reads_picture) {
			fetch_flush(e);
		}
		dirty_mark(e);
		glDrawElementsInstancedEXT(mode, count, type, indices, instances);
		if (plain) {
			plain_draw_end(e, enabled);
		}
		if (!(plain && e->reads_picture)) {
			e->picture_read = false;
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	EAGL_LEAVE(e, MONDIAN_GL_DRAW_ELEMENTS_INSTANCED);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

static void
my_glCompressedTexImage2D(void *context, GLenum target, GLint level, GLenum internal, GLsizei width, GLsizei height,
    GLint border, GLsizei size, const void *data)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_COMPRESSED_TEX_IMAGE_2D);
	if (level == 0) {
		note_format("compressed", internal, 0, 0, width, height);
	}
	glCompressedTexImage2D(target, level, internal, width, height, border, size, data);
	EAGL_LEAVE(e, MONDIAN_GL_COMPRESSED_TEX_IMAGE_2D);
}

static void
my_glBindFramebuffer(void *context, GLenum target, GLuint framebuffer)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_BIND_FRAMEBUFFER);
	if (eagl_tracing) {
		eagl_trace("glBindFramebuffer(%#x, %u)\n", target, framebuffer);
	}
	clear_now(e);                   /* (a clear put off is of what was drawn into until now) */
	glBindFramebuffer(target, framebuffer);
	if (target == GL_READ_FRAMEBUFFER) {
		EAGL_LEAVE(e, MONDIAN_GL_BIND_FRAMEBUFFER);
		return;                 /* (not what is drawn into) */
	}
	/*
	 * What is drawn into from here on is asked of the library, not kept by the framebuffer's
	 * name: CoreAnimation makes a framebuffer for every frame and the names do not come back,
	 * so there is no end of them (a table of 4096 was past its end six minutes into a tour,
	 * and from then on no frame was known to have been drawn into anything, or waited for).
	 */
	e->framebuffer = framebuffer;
	e->colour = 0;
	if (framebuffer != 0) {
		GLint kind = 0, name = 0;

		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
		if (kind == GL_TEXTURE) {
			glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
			    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
			e->colour = (GLuint)name;
			if (!narrow_writes) {
				written_mark(e, e->colour);
			}
		}
	}
	EAGL_LEAVE(e, MONDIAN_GL_BIND_FRAMEBUFFER);
}

static void
my_glFramebufferTexture2D(void *context, GLenum target, GLenum attachment, GLenum to, GLuint texture, GLint level)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_FRAMEBUFFER_TEXTURE_2D);
	clear_now(e);
	if (attachment == GL_COLOR_ATTACHMENT0 && target != GL_READ_FRAMEBUFFER) {
		e->colour = texture;
		if (!narrow_writes) {
			written_mark(e, texture);
		}
	}
	if (eagl_tracing) {
		eagl_trace("glFramebufferTexture2D(%#x, %#x, %#x, %u, %d)\n", target, attachment, to, texture, level);
	}
	glFramebufferTexture2D(target, attachment, to, texture, level);
	EAGL_LEAVE(e, MONDIAN_GL_FRAMEBUFFER_TEXTURE_2D);
}

static void
my_glDeleteFramebuffers(void *context, GLsizei n, const GLuint *framebuffers)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_DELETE_FRAMEBUFFERS);
	clear_now(e);
	for (GLsizei i = 0; i < n; i++) {
		if (framebuffers[i] == e->framebuffer) {
			e->framebuffer = e->colour = 0;
		}
	}
	glDeleteFramebuffers(n, framebuffers);
	EAGL_LEAVE(e, MONDIAN_GL_DELETE_FRAMEBUFFERS);
}

/* A private entry of iOS's library (CA::OGL::GLESContext::set_surface calls it); nobody else has it. */
static void
my_glFramebufferParameteriAPPLE(void *context, GLenum target, GLenum name, GLint value)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_FRAMEBUFFER_PARAMETERI_APPLE);
	if (slot_calls[MONDIAN_GL_FRAMEBUFFER_PARAMETERI_APPLE / 8] <= 4) {
		say("mondrian-gl: glFramebufferParameteriAPPLE(%#x, %#x, %d): nothing done\n", target, name, value);
	}
}

/* EXT_debug_marker: names for a debugger's list of calls. */
static void
my_glInsertEventMarkerEXT(void *context, GLsizei length, const GLchar *marker)
{
	(void)length;
	(void)marker;
	EAGL_ENTER(context, MONDIAN_GL_INSERT_EVENT_MARKER_EXT);
}

static void
my_glPushGroupMarkerEXT(void *context, GLsizei length, const GLchar *marker)
{
	(void)length;
	(void)marker;
	EAGL_ENTER(context, MONDIAN_GL_PUSH_GROUP_MARKER_EXT);
}

static void
my_glPopGroupMarkerEXT(void *context)
{
	EAGL_ENTER(context, MONDIAN_GL_POP_GROUP_MARKER_EXT);
}

/*
 * CoreAnimation's shaders are in the first version of the shading language, with one thing of
 * Apple's own in them: sampler2DRect and texture2DRect(), a texture read at coordinates counted in
 * its pixels (what it shows of IOSurfaces is read so). The language has no such thing, and in
 * its first version no way to make one, since a shader cannot ask how big a texture is. In
 * version 3.00 it can. So every shader is handed on as a 3.00 one: the words of the first
 * version that 3.00 dropped are defined back, and texture2DRect() divides by textureSize().
 * (All of a program's shaders must be of one version, so all are treated alike.)
 */
/*
 * CoreAnimation's shaders say "lowp" and "mediump" for nearly everything, as shaders written for
 * Apple's GPUs do. On an Adreno mediump is a float of sixteen bits, eleven of them the number: a
 * place in a texture of 1024 rows worked out so is right to half a row, and the table CoreAnimation
 * looks a gradient's colours up in (32 x 1024, a cube of colour laid out flat; its fragment shader
 * with "c_st") then gives sixty-odd shades where it has thousands. The Weather widget's sky was
 * drawn in horizontal bands by that. Everything is computed in full precision instead (the two
 * words are defined away, in vertex shaders as well: a uniform must be the same in both).
 * Boot-arg glprecision=0: as the shaders say.
 */
static int full_precision = 1;
/* GLSL 120 has no precision qualifiers: they are words the compiler drops. */
static const char all_highp[] =
    "#define highp\n"
    "#define lowp\n"
    "#define mediump\n";

/*
 * GLSL 120 (the compatibility profile the Mesa test draws with): attribute,
 * varying, texture2D and gl_FragData are the language itself, so the ES 3
 * rewrites above are not needed. The precision words are dropped by all_highp.
 */
static const char fragment_start[] =
    "#line 1\n";
/*
 * The ES path renamed main() to fill an out variable (there is no gl_FragData
 * in 3.00). In 120 the shader writes gl_FragData itself, so the wrapper is a
 * pass-through.
 */
static const char fragment_plain[] =
    "#line 1\n";
static const char fragment_plain_end[] = "\n";
static const char fragment_fetch[] = "#line 1\n";
static const char fragment_fetch_end[] = "\n";
static const char vertex_start[] =
    "#line 1\n";

static GLuint
my_glCreateShader(void *context, GLenum type)
{
	struct eagl *e = eagl_resolve(context);
	GLuint shader;

	EAGL_ENTER(e, MONDIAN_GL_CREATE_SHADER);
	shader = glCreateShader(type);
	if (shader == 0) {
		/*
		 * A zero here with no GL error is Mesa's no-op dispatch: the
		 * context is not what this thread has current. Say what the
		 * thread sees, then make it current again and retry once.
		 */
		const GLubyte *version = glGetString(0x1f02);

		say("mondrian-gl: createShader[%p] e %p gl %p current %p"
		    " version %s -> retry\n", (void *)pthread_self(), (void *)e,
		    (void *)e->gl, (void *)current,
		    version != NULL ? (const char *)version : "(none)");
		mondrian_gl_make_current(e->gl);
		shader = glCreateShader(type);
		say("mondrian-gl: retry glCreateShader(%#x) -> %u, error %#x\n",
		    type, shader, glGetError());
	}
	if (e->shaders < 6 && shader != 0) {
		say("mondrian-gl: glCreateShader(%#x) -> %u, error %#x\n",
		    type, shader, glGetError());
	}
	e->fragment[shader % 64] = type == GL_FRAGMENT_SHADER;
	EAGL_LEAVE(e, MONDIAN_GL_CREATE_SHADER);
	return shader;
}

/*
 * CoreAnimation does not ask whether its shaders compiled. Here it is asked, and what the
 * compiler said is written down with the shader's text.
 */
static void
my_glShaderSource(void *context, GLuint shader, GLsizei count, const GLchar *const *strings, const GLint *lengths)
{
	struct eagl *e = eagl_resolve(context);
	bool fragment = e->fragment[shader % 64], fetch;
	const GLchar *parts[6] = { "#version 120\n", fragment ? fragment_start : vertex_start, "", NULL, "",
		                   full_precision ? all_highp : "" };
	size_t size = 1, extensions = 0;
	char *text, *line, *head;

	EAGL_ENTER(e, MONDIAN_GL_SHADER_SOURCE);
	if (e->shaders < 6) {
		say("mondrian-gl: glShaderSource(%u, %d strings, first %u bytes)\n",
		    shader, count, count > 0 ? (unsigned)strlen(strings[0]) : 0u);
	}
	for (GLsizei i = 0; i < count; i++) {
		size += lengths != NULL && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]);
	}
	if ((text = calloc(1, 2 * size + 64)) == NULL) {
		e->shader_fetch_id[shader % 64] = shader;
		e->shader_fetch[shader % 64] = false;
		glShaderSource(shader, count, strings, lengths);
		return;
	}
	for (GLsizei i = 0; i < count; i++) {
		strncat(text, strings[i], lengths != NULL && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]));
	}
	/* "#extension" lines must stay ahead of everything that is not the preprocessor's: they move to the top */
	head = text + size;
	strcpy(head, parts[0]);
	for (line = text; (line = strstr(line, "#extension")) != NULL; line += 2) {
		size_t length = strcspn(line, "\n");

		strncat(head, line, length);
		strcat(head, "\n");
		line[0] = line[1] = '/';
		extensions++;
	}
	parts[0] = head;
	parts[3] = text;
	if (fragment) {
		fetch = strstr(text, "gl_LastFragData") != NULL;
		parts[2] = fetch ? fragment_fetch : fragment_plain;
		parts[4] = fetch ? fragment_fetch_end : fragment_plain_end;
	} else {
		fetch = false;
	}
	e->shader_fetch_id[shader % 64] = shader;
	e->shader_fetch[shader % 64] = fetch;
	{
		const char *previous = e->sources[shader % 64];

		if (previous != NULL && (uintptr_t)previous > 0x10000 &&
		    (uintptr_t)previous < 0x800000000000ull) {
			free((void *)previous);
		} else if (previous != NULL) {
			say("mondrian-gl: source for shader %u was %p, not freed\n",
			    shader, (void *)previous);
		}
		e->sources[shader % 64] = text;
	}
	glShaderSource(shader, 6, (const GLchar *const[6]){ parts[0], parts[5], parts[1], parts[2], parts[3], parts[4] }, NULL);
	EAGL_LEAVE(e, MONDIAN_GL_SHADER_SOURCE);
}

static void
say_long(const char *what, const char *text)
{
	say("mondrian-gl: %s:\n", what);
	for (size_t at = 0, length = strlen(text); at < length; at += 900) {
		write(2, text + at, length - at < 900 ? length - at : 900);
	}
	say("\n");
}

static void
my_glCompileShader(void *context, GLuint shader)
{
	struct eagl *e = eagl_resolve(context);
	GLint good = 0;
	char said[1024] = "";

	EAGL_ENTER(e, MONDIAN_GL_COMPILE_SHADER);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
	if (e->shaders < 6) {
		say("mondrian-gl: glCompileShader(%u) -> good %d, error %#x\n",
		    shader, (int)good, glGetError());
	}
	e->shaders++;
	if (!good) {
		glGetShaderInfoLog(shader, sizeof(said), NULL, said);
		say("mondrian-gl: A SHADER DOES NOT COMPILE (shader %u): %s\n", shader, said);
		if (e->sources[shader % 64] != NULL) {
			say_long("its text", e->sources[shader % 64]);
		}
	} else if ((e->shaders <= 2 || all_shaders) && e->sources[shader % 64] != NULL) {
		say("mondrian-gl: shader %u:\n", shader);
		say_long(all_shaders ? "a shader" : "the first shaders, for the record", e->sources[shader % 64]);
	}
	EAGL_LEAVE(e, MONDIAN_GL_COMPILE_SHADER);
}

/* Drop the cached sampler state of a program whose uniform locations may
 * change (relink) or whose name may be reused after deletion. Leaving a stale
 * entry behind made sampled_units() check the wrong texture units and skip a
 * flush the draw needed (black/flat-colour flicker and stale bands in mode
 * 11/12/13); falling back to NULL checks every bound unit. */
static void
sampler_program_drop(struct eagl *e, GLuint program)
{
	for (unsigned i = 0; i < e->sampler_program_count; i++) {
		if (e->sampler_programs[i].program == program) {
			e->sampler_programs[i] =
			    e->sampler_programs[--e->sampler_program_count];
			e->samplers = NULL;
			return;
		}
	}
}

static void
my_glLinkProgram(void *context, GLuint program)
{
	struct eagl *e = eagl_resolve(context);
	GLint good = 0;
	char said[1024] = "";

	EAGL_ENTER(e, MONDIAN_GL_LINK_PROGRAM);
	glLinkProgram(program);
	sampler_program_drop(e, program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	e->programs++;
	if (!good) {
		glGetProgramInfoLog(program, sizeof(said), NULL, said);
		say("mondrian-gl: A PROGRAM DOES NOT LINK (program %u): %s\n", program, said);
	}
	if (good && dump_program != 0 && program == dump_program) {
		GLuint asked[16];
		GLsizei asked_count = 0;

		glGetAttachedShaders(program, 16, &asked_count, asked);
		say("mondrian-gl: program %u is made of %d shader(s)\n", program, (int)asked_count);
		for (GLsizei i = 0; i < asked_count && i < 16; i++) {
			if (e->sources[asked[i] % 64] != NULL) {
				char which[64];

				(void)snprintf(which, sizeof(which), "shader %u of program %u", asked[i], program);
				say_long(which, e->sources[asked[i] % 64]);
			}
		}
	}
	if (good) {
		GLuint attached[8];
		GLsizei attached_count = 0, i;
		bool reads = false, known = false;

		glGetAttachedShaders(program, 8, &attached_count, attached);
		for (i = 0; i < attached_count; i++) {
			GLuint shader = attached[i];

			if (e->shader_fetch_id[shader % 64] == shader && e->shader_fetch[shader % 64]) {
				reads = true;
			}
		}
		for (i = 0; i < (GLsizei)e->fetch_program_count; i++) {
			if (e->fetch_programs[i] == program) {
				known = true;
			}
		}
		if (reads && !known && e->fetch_program_count < sizeof(e->fetch_programs) / sizeof(e->fetch_programs[0])) {
			e->fetch_programs[e->fetch_program_count++] = program;
		}
	}
	EAGL_LEAVE(e, MONDIAN_GL_LINK_PROGRAM);
}

/* iOS's library has one entry for deleting a program and deleting a shader. */
static void
my_glDeleteProgram(void *context, GLuint name)
{
	struct eagl *e = eagl_resolve(context);

	EAGL_ENTER(e, MONDIAN_GL_DELETE_PROGRAM);
	if (glIsProgram(name)) {
		for (unsigned i = 0; i < e->fetch_program_count; i++) {
			if (e->fetch_programs[i] == name) {
				e->fetch_programs[i] = e->fetch_programs[--e->fetch_program_count];
				break;
			}
		}
		sampler_program_drop(e, name);
		glDeleteProgram(name);
	} else {
		glDeleteShader(name);
	}
	EAGL_LEAVE(e, MONDIAN_GL_DELETE_PROGRAM);
}

#define EAGL_GEN_TABLE
#include "eagl_gen.h"
#undef EAGL_GEN_TABLE

_Static_assert(EAGL_TABLE_SIZE <= SLOTS * 8, "the table has grown");

/* ---- EAGLContext ---------------------------------------------------------------------------------- */

/*
 * Whether the kernel's boot arguments name `argument`, for the switches that
 * change what this library does (the constructor reads the rest once).
 */
static int
boot_argument(const char *argument)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;

	if (argument == NULL || sysctlbyname("kern.bootargs", arguments, &size,
	    NULL, 0) != 0) {
		return 0;
	}
	return strstr(arguments, argument) != NULL;
}

/*
 * Once, at the first context: clear a texture of the renderer's own to a known
 * colour and read it back. Everything the compositor draws can be black for
 * reasons of its own state; this says whether the GPU's pixels reach memory at
 * all, which no log line of CoreAnimation's can.
 */
static void
gpu_self_test(void)
{
	static int done;
	GLuint texture = 0, fbo = 0;
	unsigned char pixel[4] = { 0xaa, 0xaa, 0xaa, 0xaa };
	GLenum status = 0, error;

	/*
	 * Opt-in (glselftest=1): the test's own submission -- a fresh texture, a
	 * clear and a readback -- is a stream of its own, and while the event
	 * writes are being bisected one more stream in front of CoreAnimation's
	 * is one more thing in the way.
	 */
	if (!boot_argument("glselftest=1")) {
		return;
	}
	if (done) {
		return;
	}
	done = 1;
	while (glGetError() != 0) {
	}
	/*
	 * The caller's context is CoreAnimation's: whatever framebuffer and
	 * viewport are bound here belong to the frame it was assembling, and a
	 * test that leaves its own behind makes the next frame land in a 64x64
	 * texture or in a 64x64 corner -- a compositor that commits and draws
	 * nothing the panel can show. Both are restored at the end.
	 */
	GLint prev_fbo = 0, prev_viewport[4] = { 0, 0, 0, 0 };

	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_fbo);
	glGetIntegerv(GL_VIEWPORT, prev_viewport);
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	glViewport(0, 0, 64, 64);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadPixels(32, 32, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, pixel);
	error = glGetError();
	say("mondrian-gl: gpu self test: fbo status 0x%x, clear+read %02x %02x %02x %02x, error 0x%x\n",
	    status, pixel[0], pixel[1], pixel[2], pixel[3], error);
	/*
	 * The upload the shaders arrive in: fill one texel of this texture from
	 * the CPU (glTexSubImage2D, which becomes a CP_LOAD_STATE6 state load)
	 * and read it back through the GPU. Black here means the state-load
	 * packets do not reach the GPU, which would also carry the shaders --
	 * and would be one missing piece for a pipeline whose clear and draw
	 * both read as zeros.
	 */
	{
		unsigned char *tex = NULL;
		unsigned char loaded[4] = { 0xdd, 0xdd, 0xdd, 0xdd };

		glBindTexture(GL_TEXTURE_2D, texture);
		unsigned char fill[64 * 64 * 4];
		memset(fill, 0x11, sizeof(fill));
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_BGRA,
		    GL_UNSIGNED_BYTE, fill);
		{
			const unsigned char texel[4] = { 255, 0, 0, 255 };

			glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 8, 1, 1, GL_BGRA,
			    GL_UNSIGNED_BYTE, texel);
			(void)tex;
		}
		glBindTexture(GL_TEXTURE_2D, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		    GL_TEXTURE_2D, texture, 0);
		glReadPixels(8, 8, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, loaded);
		error = glGetError();
		say("mondrian-gl: gpu self test: texsub+read %02x %02x %02x %02x, error 0x%x\n",
		    loaded[0], loaded[1], loaded[2], loaded[3], error);
	}
	/*
	 * The clear above goes through the RB blit engine. The draw below goes
	 * through the shader pipeline, and the two fail for different reasons:
	 * a black clear with a green draw means the engine that writes memory is
	 * the broken half, and the other way round means the shaders are.
	 */
	{
		static const char *vertex_source =
		    "attribute vec2 p;\n"
		    "void main() { gl_Position = vec4(p, 0.0, 1.0); }\n";
		static const char *fragment_source =
		    "void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }\n";
		static const float vertices[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
		GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
		GLuint program = glCreateProgram();
		unsigned char drawn[4] = { 0xbb, 0xbb, 0xbb, 0xbb };
		GLint ok = 0;
		GLenum draw_error;

		while (glGetError() != 0) {
		}
		glShaderSource(vs, 1, &vertex_source, NULL);
		glCompileShader(vs);
		glShaderSource(fs, 1, &fragment_source, NULL);
		glCompileShader(fs);
		glAttachShader(program, vs);
		glAttachShader(program, fs);
		glBindAttribLocation(program, 0, "p");
		glLinkProgram(program);
		glGetProgramiv(program, GL_LINK_STATUS, &ok);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glViewport(0, 0, 64, 64);
		glUseProgram(program);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, vertices);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		glReadPixels(32, 32, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, drawn);
		draw_error = glGetError();
		say("mondrian-gl: gpu self test: draw linked %d, drew %02x %02x %02x %02x, error 0x%x\n",
		    (int)ok, drawn[0], drawn[1], drawn[2], drawn[3], draw_error);
		glDisableVertexAttribArray(0);
		glUseProgram(0);
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
		glDeleteProgram(program);
		glDeleteShader(vs);
		glDeleteShader(fs);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
	glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &texture);
}

static id
my_initWithAPI(id self, SEL selector, unsigned long api, id properties)
{
	struct eagl *e;
	unsigned place;

	(void)selector;
	(void)properties;
	for (place = 0; place < sizeof(contexts) / sizeof(contexts[0]) && contexts[place] != NULL; place++) {
	}
	if (api < 2 || api > 3 || place == sizeof(contexts) / sizeof(contexts[0]) || (e = calloc(1, sizeof(*e))) == NULL) {
		say("mondrian-gl: no context of API %lu\n", api);
		return nil;
	}
	/*
	 * One OSMesa context for every EAGLContext. CoreAnimation makes three,
	 * and a second OSMesa context's framebuffer validation in the same
	 * process crashed inside OSMesaMakeCurrent (measured: SIGBUS in
	 * _platform_memmove through OSMesaMakeCurrent, from this init). The
	 * window server has one renderer, so sharing is what it wants anyway.
	 */
	for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
		if (contexts[i] != NULL && contexts[i]->gl != NULL) {
			e->gl = contexts[i]->gl;
			break;
		}
	}
	if (e->gl == NULL && the_gl != NULL) {
		/*
		 * The one OSMesa context outlives every EAGLContext
		 * (mondrian_gl_destroy() is a no-op), so reuse it after the last
		 * EAGLContext has been deallocated. A second one asks the GPU for
		 * its screen buffers and, when that allocation is refused, faults
		 * inside OSMesaCreateContextAttribs and takes backboardd with it
		 * (measured: SIGSEGV at 0x1c after "gem_new 0x4000 refused"; the UI
		 * then stays frozen because the compositor is gone).
		 */
		e->gl = the_gl;
	}
	if (e->gl == NULL) {
		e->gl = mondrian_gl_create((int)api);
	}
	if (e->gl != NULL) {
		the_gl = e->gl;
	}
	say("mondrian-gl: init e %p create -> gl %p (the_gl %p)\n",
	    (void *)e, (void *)e->gl, (void *)the_gl);
	if (e->gl == NULL || !mondrian_gl_make_current(e->gl)) {
		say("mondrian-gl: %s gives no OpenGL ES %lu context\n", mondrian_gl_library(), api);
		free(e);
		return nil;
	}
	say("mondrian-gl: init e %p after make_current -> gl %p\n",
	    (void *)e, (void *)e->gl);
	gpu_self_test();
	current = e;
	e->object = self;
	e->api = api;
	e->table[0] = e;
	eagl_fill_table(e->table);
	contexts[place] = e;
	/*
	 * In a compatibility profile texture object 0 is a 1x1 white texel, and a
	 * draw of CoreAnimation's own that binds no texture samples it: the lock
	 * screen's wallpaper area came out as a white rectangle exactly so, because
	 * the poster behind it is never delivered (CollectionsPoster is killed with
	 * "extension check-in timeout"). Nothing is what such a draw should read.
	 */
	{
		static const uint8_t none[4] = { 0, 0, 0, 0 };

		glGenTextures(1, &e->nothing);
		glBindTexture(GL_TEXTURE_2D, e->nothing);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, none);
		glTexParameteri(GL_TEXTURE_2D, 0x2801 /* GL_TEXTURE_MIN_FILTER */, 0x2600 /* GL_NEAREST */);
		glTexParameteri(GL_TEXTURE_2D, 0x2800 /* GL_TEXTURE_MAG_FILTER */, 0x2600 /* GL_NEAREST */);
		glBindTexture(GL_TEXTURE_2D, 0);
	}
	say("mondrian-gl: context %p (object %p, gl %p) at slot %u\n",
	    (void *)e, (void *)self, (void *)e->gl, place);
	say("mondrian-gl: an OpenGL ES %lu context for CoreAnimation, by %s: %s; %s; shaders %s\n", api, mondrian_gl_library(),
	    (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER),
	    (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
	return self;
}

static unsigned long
my_API(id self, SEL selector)
{
	struct eagl *e = context_of(self);

	(void)selector;
	return e ? e->api : 0;
}

static unsigned long
my_setParameter(id self, SEL selector, unsigned parameter, const int32_t *values)
{
	(void)self;
	(void)selector;
	say("mondrian-gl: -setParameter:%#x to:%d: noted\n", parameter, values ? values[0] : 0);
	return 0;
}

static void *
my_getMacroContextPrivate(id self, SEL selector)
{
	struct eagl *e = context_of(self);

	(void)selector;
	return e ? e->table : NULL;
}

/* (the types are the method's own: the last three arrive on the stack, where sizes matter) */
static BOOL
my_texImageIOSurface(id self, SEL selector, IOSurfaceRef surface, unsigned long target, unsigned long internal,
    GLsizei width, GLsizei height, unsigned long format, unsigned long type, uint32_t plane, BOOL invert)
{
	static unsigned shown;
	struct eagl *e = context_of(self);
	struct image *image;
	GLint texture = 0;
	uint64_t began;

	(void)selector;
	if (e == NULL || surface == NULL) {
		return NO;
	}
	eagl_enter(e, 0);
	clear_now(e);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	if (target != GL_TEXTURE_2D || texture == 0 || (image = image_new(e, (GLuint)texture, surface)) == NULL) {
		say("mondrian-gl: -texImageIOSurface: target %#lx, texture %d: not done\n", target, texture);
		return NO;
	}
	image->to = (GLenum)target;
	image->internal = (GLenum)internal;
	image->format = (GLenum)format;
	image->type = (GLenum)type;
	image->plane = plane;
	image->invert = invert;
	image->width = width;
	image->height = height;
	note_format(invert ? "IOSurface shown, inverted" : "IOSurface shown", image->internal, image->format, image->type, width,
	    height);
	if (shown++ < 24) {
		say("mondrian-gl: -texImageIOSurface: surface %u ('%.4s' %zu x %zu, %zu planes) as texture %d: %d x %d, plane %u%s\n",
		    IOSurfaceGetID(surface), (const char *)&(uint32_t){ __builtin_bswap32(IOSurfaceGetPixelFormat(surface)) },
		    IOSurfaceGetWidth(surface), IOSurfaceGetHeight(surface), IOSurfaceGetPlaneCount(surface), texture, width,
		    height, plane, invert ? ", inverted" : "");
	}
	image->wrapped = IOSurfaceGetPixelFormat(surface) == 0;
	/*
	 * A shown surface with no pixel format is a 32-bit picture CoreAnimation made a surface
	 * around: the home screen's icons come as 192 x 192 surfaces of that kind, and composited
	 * with premultiplied alpha a texture whose alpha is taken from the wrong byte draws nothing
	 * at all. Which byte that is is not in the surface: icon_order says where to look -- blue,
	 * green, red, opacity by default, the order CoreAnimation and ImageIO make of a 32-bit
	 * picture (surface_to_texture() uploads it as GL_BGRA), opacity first as the attached ones
	 * were measured to be, or whichever the bytes say. Those small ones are also kept for
	 * draw_reads_icon(), which writes down what the draws that read them were made with.
	 */
	if (image->wrapped && IOSurfaceGetBytesPerElement(surface) == 4 && image->type == GL_UNSIGNED_BYTE &&
	    (image->format == GL_BGRA || image->format == 0x1908)) {
		image->alpha_at = icon_order == 0 ? 0 : icon_order == 1 ? 3 : -2;
	}
	if (IOSurfaceGetBytesPerElement(surface) == 4 && image->type == GL_UNSIGNED_BYTE &&
	    width > 0 && height > 0 && width <= 256 && height <= 256) {
		icon_texture_shown((GLuint)texture);
	}
	began = now_us();
	if (!surface_shared(e, image)) {
		surface_changed(e, image);              /* (what it adds up to now) */
		surface_to_texture(e, image);
	}
	e->attaching += now_us() - began;
	eagl_leave(e, MONDIAN_GL_TEX_IMAGE_2D);
	return YES;
}

/* (the "image" is the target, GL_TEXTURE_2D, and means the texture bound to it) */
static BOOL
my_attachImage(id self, SEL selector, unsigned long target, IOSurfaceRef surface, BOOL inverted)
{
	struct eagl *e = context_of(self);
	static unsigned attached;
	struct image *image;
	GLint texture = 0;
	uint32_t pixels;
	uint64_t began;

	(void)selector;
	if (e == NULL || surface == NULL) {
		return NO;
	}
	eagl_enter(e, 0);
	clear_now(e);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	pixels = IOSurfaceGetPixelFormat(surface);
	if (target != GL_TEXTURE_2D || texture == 0 ||
	    IOSurfaceGetBytesPerElement(surface) != 4 ||
	    (image = image_new(e, (GLuint)texture, surface)) == NULL) {
		say("mondrian-gl: -attachImage: target %#lx, texture %d, an IOSurface of '%.4s': not done\n", target, texture,
		    (const char *)&(uint32_t){ __builtin_bswap32(pixels) });
		return NO;
	}
	image->target = true;
	image->to = GL_TEXTURE_2D;
	image->invert = inverted;
	image->plane = 0;
	/*
	 * CoreAnimation's render target is not always a plain BGRA surface:
	 * measured, the display surface is 1440x3200 with pixel format 0x38613362
	 * ('b3a8') and two planes. Its plane 0 is the picture, and the draw only
	 * needs four bytes per element. Refusing it left the framebuffer
	 * incomplete and every glDrawElements answered 0x506.
	 */
	if (IOSurfaceGetPlaneCount(surface) > 0) {
		image->width = (GLsizei)IOSurfaceGetWidthOfPlane(surface, 0);
		image->height = (GLsizei)IOSurfaceGetHeightOfPlane(surface, 0);
	} else {
		image->width = (GLsizei)IOSurfaceGetWidth(surface);
		image->height = (GLsizei)IOSurfaceGetHeight(surface);
	}
	image->internal = image->format = GL_BGRA;
	image->type = GL_UNSIGNED_BYTE;
	/*
	 * A surface with no pixel format is memory CoreAnimation has made a surface around: a
	 * picture to be shown, as an application has drawn it. Those that come this way are mostly
	 * the signs applications draw to be tinted -- black, so nothing but opacity -- and their
	 * memory is opacity first, then blue, green, red (seen: the first byte of every four is all
	 * there is in the black ones, and the one sign with colours in it, blue in the software
	 * renderer's picture, comes out orange if red is taken to follow the opacity). Read
	 * blue-first, like the surfaces that are drawn into, the black ones have no opacity at all
	 * and are not seen. iOS's library has the order from the surface; here it is taken from
	 * there being no pixel format.
	 */
	image->wrapped = image->alpha_first = pixels == 0;
	note_format("IOSurface attached", GL_BGRA, GL_BGRA, GL_UNSIGNED_BYTE, image->width, image->height);
	/*
	 * What is attached is as often read as drawn into (a picture CoreAnimation has made a surface
	 * around, to be shown): a texture that is not the surface's memory starts with what the surface holds.
	 */
	began = now_us();
	if (surface_mirrored(e, image) || !surface_shared(e, image)) {
		surface_changed(e, image);              /* (what it adds up to now) */
		surface_to_texture(e, image);
	}
	e->attaching += now_us() - began;
	if (attached++ < 24) {
		say("mondrian-gl: -attachImage: texture %d is IOSurface %u ('%.4s' %d x %d, %zu bytes a row,"
		    " %zu planes, alloc %zu)%s%s\n", texture,
		    IOSurfaceGetID(surface), (const char *)&(uint32_t){ __builtin_bswap32(pixels) }, image->width, image->height,
		    IOSurfaceGetBytesPerRow(surface), IOSurfaceGetPlaneCount(surface), IOSurfaceGetAllocSize(surface),
		    inverted ? ", drawn inverted" : "", image->shared ? ": its memory" :
		    image->mirror != 0 ? ": a texture, copied into its memory by the GPU" : ": a copy");
	}
	eagl_leave(e, MONDIAN_GL_TEX_IMAGE_2D);
	return YES;
}

static void
my_dealloc(id self, SEL selector)
{
	struct objc_super super = { self, class_getSuperclass(objc_getClass("EAGLContext")) };
	struct eagl *e = context_of(self);

	if (e != NULL) {
		say("mondrian-gl: the context goes (%p, object %p, gl %p)\n",
		    (void *)e, (void *)self, (void *)e->gl);
		summary(e);
		for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
			if (contexts[i] == e) {
				contexts[i] = NULL;
			}
		}
		if (current == e) {
			mondrian_gl_make_current(NULL);
			current = NULL;
		}
		/*
		 * The struct is not freed. CoreAnimation keeps the function table
		 * it was given and can call through it after the context goes; a
		 * freed struct then reads as pointers and the window server dies
		 * in mondrian_gl_make_current (measured: signal 11 at
		 * 0xff0000ffff0000ff). One kilobyte per context, never reused.
		 */
		if (e->gl != NULL) {
			mondrian_gl_destroy(e->gl);
			e->gl = NULL;
		}
	}
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&super, selector);
}

/* Does the display's driver wait for the GPU before it shows a surface (iokit/Kernel/MiniIOMobileFramebuffer.cpp)? */
static bool
display_waits(void)
{
	io_service_t display = IOServiceGetMatchingService(0, IOServiceMatching("IOMobileFramebuffer"));
	CFTypeRef says;
	bool waits;

	if (display == 0) {
		return false;
	}
	says = IORegistryEntryCreateCFProperty(display, CFSTR("MondrianWaitsForGPU"), kCFAllocatorDefault, 0);
	waits = says == kCFBooleanTrue;
	if (says != NULL) {
		CFRelease(says);
	}
	IOObjectRelease(display);
	return waits;
}

__attribute__((constructor)) static void
install(void)
{
	static const struct {
		const char *name;
		IMP ours;
	} methods[] = {
		{ "initWithAPI:properties:", (IMP)my_initWithAPI },
		{ "API", (IMP)my_API },
		{ "setParameter:to:", (IMP)my_setParameter },
		{ "getMacroContextPrivate", (IMP)my_getMacroContextPrivate },
		{ "texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:", (IMP)my_texImageIOSurface },
		{ "attachImage:toCoreSurface:invertedRender:", (IMP)my_attachImage },
		{ "dealloc", (IMP)my_dealloc },
	};
	Class class = objc_getClass("EAGLContext");
	unsigned replaced = 0;
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	const char *argument;

	/* the kernel's boot-args are where a run is told things */
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0) {
		if ((argument = strstr(arguments, "gltrace=")) != NULL) {
			trace_last = trace_first = (unsigned)strtoul(argument + 8, (char **)&argument, 10);
			if (*argument == '-') {
				trace_last = (unsigned)strtoul(argument + 1, NULL, 10);
			}
		}
		if ((argument = strstr(arguments, "gltrace_at=")) != NULL) {
			trace_at = now_us() + strtoull(argument + 11, NULL, 10) * 1000000;
		}
		if ((argument = strstr(arguments, "gltrace_draws=")) != NULL) {
			trace_draws = (unsigned)strtoul(argument + 14, NULL, 10);
		}
		if ((argument = strstr(arguments, "gltrace_function=")) != NULL) {
			trace_function = (int)strtoul(argument + 17, (char **)&argument, 10);
			trace_function_after = *argument == ',' ? (int)strtoul(argument + 1, NULL, 10) : 1;
		}
		if ((argument = strstr(arguments, "gltrace_frames=")) != NULL) {
			trace_frames = (unsigned)strtoul(argument + 15, NULL, 10);
		}
		trace_lit = strstr(arguments, "gltrace_lit=1") != NULL;
		trace_look = strstr(arguments, "gltrace_look=1") != NULL;
		fetch_offered = fetch_switch() && strstr(arguments, "glfetch=0") == NULL;
		/* Off by default since 2026-12-18 (mode 13); glfbflush=1 arms it. */
		fetch_flush_on = strstr(arguments, "glfbflush=1") != NULL;
		if ((argument = strstr(arguments, "glflushdraws=")) != NULL) {
			int draws = (int)strtoul(argument + 13, NULL, 10);

			program_read_submit = draws <= 2;
			narrow_writes = draws == 4;
			flush_draws = draws <= 2 ? 2 : draws == 3 || draws == 4 ? 2 : draws;
		}
		texture_written_submit = strstr(arguments, "gltexflush=0") == NULL;
		group_vibrant_on = strstr(arguments, "glgroup=0") == NULL;
		if ((argument = strstr(arguments, "gltrace_place=")) != NULL) {
			char *end = (char *)argument + 14;

			for (unsigned i = 0; i < 4; i++) {
				trace_place[i] = strtof(end, &end);
				end += *end == ',';
			}
			trace_placed = 1;
		}
		arm_place_from_file(true);
		all_shaders = strstr(arguments, "glshaders=1") != NULL;
		{
			/*
			 * The file holds the number of one program: at its link,
			 * the text of the shaders attached to it is written down,
			 * which is a hundredth of what glshaders=1 costs and the
			 * only way to read what CoreAnimation asks a draw to do
			 * with what it samples.
			 */
			FILE *asked = fopen("/private/var/vm/mondrian-gl-shaders", "r");
			unsigned wanted = 0;

			if (asked != NULL) {
				if (fscanf(asked, "%u", &wanted) == 1) {
					dump_program = wanted;
				}
				(void)fclose(asked);
			}
		}
		census_on = strstr(arguments, "glcensus=1") != NULL ||
		    switch_file("/private/var/vm/mondrian-gl-census");
		frame_lines = strstr(arguments, "glframes=1") != NULL;
		latency_lines = strstr(arguments, "touch_lat=1") != NULL;
		if ((argument = strstr(arguments, "glslow=")) != NULL) {
			slow_calls_us = strtoull(argument + 7, NULL, 10);
		}
		full_precision = strstr(arguments, "glprecision=0") == NULL;
		vblur_on = strstr(arguments, "vblur=0") != NULL ? 0 : strstr(arguments, "vblur=2") != NULL ? 2 : 1;
		luma_boost_on = strstr(arguments, "glfunc66=0") == NULL;
		edr_scale_on = strstr(arguments, "glfunc61=0") == NULL;
		if ((argument = strstr(arguments, "glplain=")) != NULL) {
			plain_draws = (int)strtoul(argument + 8, NULL, 10);
		}
		if ((argument = strstr(arguments, "glshow=")) != NULL) {
			shown_texture = (GLuint)strtoul(argument + 7, NULL, 10);
		}
		if ((argument = strstr(arguments, "glicon=")) != NULL) {
			icon_order = (int)strtoul(argument + 7, NULL, 10);
		}
		share_surfaces = strstr(arguments, "glcopy=1") == NULL;
		mark_draws = strstr(arguments, "glmark=1") != NULL;
		if (mark_draws) {
			say("mondrian-gl: glmark=1: every frame ends with a magenta draw into its target\n");
		}
		blit_targets = strstr(arguments, "glblit=0") == NULL;
		sync_frames = strstr(arguments, "glsync=0") == NULL;
		still_seldom = strstr(arguments, "glstill=0") == NULL;
		if (strstr(arguments, "glwait=0") != NULL || (strstr(arguments, "glwait=1") == NULL && display_waits())) {
			wait_for_frames = 0;
		}
		say("mondrian-gl: a frame is waited for %s\n", wait_for_frames ? "here, before it is handed to the display" :
		    "by the display's driver, not here");
		say("mondrian-gl: this library: place trace by file %s, row check by file, fetch switch by file\n",
		    trace_placed ? "ARMED" : "off");
		for (argument = arguments; (argument = strstr(argument, "glenv=")) != NULL; argument += 6) {
			char setting[128];
			size_t length = strcspn(argument + 6, " ");
			char *value;

			if (length < sizeof(setting)) {
				memcpy(setting, argument + 6, length);
				setting[length] = 0;
				if ((value = strchr(setting, '=')) != NULL) {
					*value = 0;
					setenv(setting, value + 1, 1);
					say("mondrian-gl: in the environment: %s=%s\n", setting, value + 1);
				}
			}
		}
	}

	if (class == Nil) {
		say("mondrian-gl: this program has no EAGLContext: nothing to do\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
		SEL selector = sel_registerName(methods[i].name);
		Method method = class_getInstanceMethod(class, selector);

		if (method == NULL) {
			say("mondrian-gl: EAGLContext has no -%s\n", methods[i].name);
			continue;
		}
		say("mondrian-gl: -[EAGLContext %s] (%s) replaced\n", methods[i].name, method_getTypeEncoding(method));
		if (method == class_getInstanceMethod(class_getSuperclass(class), selector)) {
			/* inherited: the class gets one of its own, the one it inherits is everybody's */
			class_addMethod(class, selector, methods[i].ours, method_getTypeEncoding(method));
		} else {
			method_setImplementation(method, methods[i].ours);
		}
		replaced++;
	}
	say("mondrian-gl: %u of %zu methods of EAGLContext are ours; OpenGL ES by %s\n", replaced,
	    sizeof(methods) / sizeof(methods[0]), mondrian_gl_library());
}
