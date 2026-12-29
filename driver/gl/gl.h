/* ATIM1GL.DLL - OpenGL 1.1 for the Rage Mobility M1 (an installable client
 * driver: OPENGL32.DLL loads it and calls through table.h's table).
 *
 *   main.c    what OPENGL32 calls: pixel formats, contexts, SwapBuffers
 *   state.c   states, matrices, glGet, glPushAttrib
 *   vertex.c  glBegin to glEnd and arrays: transforms, lights, clips
 *   tex.c     textures and their formats
 *   pixels.c  glDrawPixels, glBitmap, glReadPixels: as textures
 *   list.c    display lists
 *   eval.c    evaluators
 *   chip.c    windows, and states and triangles as the commands of
 *             ATIM1DD.DLL's DrawPrimitives2
 *
 * The CPU computes vertices; every pixel is the chip's work. What the chip
 * cannot draw is left out and named once in the debug output.
 * SPDX-License-Identifier: MIT */
#ifndef M1GL_H
#define M1GL_H

#define _GDI32_
#define _OPENGL32_
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>

typedef BYTE UBYTE;
#define API(type, name) type WINAPI gl_##name
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define RARELY(x) __builtin_expect(!!(x), 0)

#define UNITS      2
#define LIGHTS     8
#define CLIPS     6
#define MAX_SIZE   1024                 /* of textures */
#define LEVELS     11
#define MV_DEPTH   32
#define P_DEPTH    4
#define T_DEPTH    4
#define ATTRIBS    16
#define NAMES      64

/* ------------------------------------------------------------ states */

/* what glEnable knows; the order is that of enables[] in state.c */
enum {
    E_ALPHA_TEST, E_AUTO_NORMAL, E_BLEND, E_COLOR_MATERIAL, E_CULL_FACE, E_DEPTH_TEST, E_DITHER, E_FOG, E_LIGHTING,
    E_LINE_SMOOTH, E_LINE_STIPPLE, E_INDEX_LOGIC_OP, E_COLOR_LOGIC_OP, E_NORMALIZE, E_RESCALE_NORMAL, E_POINT_SMOOTH,
    E_POLYGON_OFFSET_FILL, E_POLYGON_OFFSET_LINE, E_POLYGON_OFFSET_POINT, E_POLYGON_SMOOTH, E_POLYGON_STIPPLE,
    E_SCISSOR_TEST, E_STENCIL_TEST, E_SHARED_PALETTE,
    E_LIGHT0, E_CLIP0 = E_LIGHT0 + LIGHTS, E_MAP1 = E_CLIP0 + CLIPS, E_MAP2 = E_MAP1 + 9,
    /* for each texture unit */
    E_TEXTURE_1D = E_MAP2 + 9, E_TEXTURE_2D, E_GEN_S, E_GEN_T, E_GEN_R, E_GEN_Q, E_UNIT = 6,
    E_COUNT = E_TEXTURE_1D + E_UNIT * UNITS
};

typedef struct {                        /* front and back */
    float ambient[4], diffuse[4], specular[4], emission[4], shininess;
} MATERIAL;

typedef struct {
    float ambient[4], diffuse[4], specular[4], position[4] /* eye */, direction[3] /* eye */;
    float exponent, cutoff, constant, linear, quadratic;
} LIGHT;

typedef struct {
    GLenum mode;                        /* GL_MODULATE.. */
    float color[4];
    float bias;
    struct { GLenum mode; float object[4], eye[4]; } gen[4];
    struct TEX *bound[2];               /* 1D, 2D */
} UNIT;

typedef struct { GLenum type; int size, stride; const BYTE *p; BOOL on; } ARRAY;
typedef struct { int swap, lsb, row, skip_rows, skip_pixels, align; } STORE;

/* The groups of glPushAttrib: state.c copies them whole. */
typedef struct {
    struct { float color[4], normal[3], st[UNITS][4], index; BYTE edge;
             float raster[4], raster_color[4], raster_st[4], raster_distance; BOOL raster_valid; } cur;  /* see gc->color */
    struct { float clear[4]; GLenum alpha_func, src, dst, logic, draw; float alpha_ref; BYTE mask[4]; float clear_index;
             DWORD index_mask; } buf;
    struct { GLenum func; BYTE mask; float clear; } depth;
    struct { float color[4], start, end, density, index; GLenum mode; } fog;
    struct { GLenum perspective, point, line, polygon, fog; } hint;
    struct { MATERIAL mat[2]; LIGHT light[LIGHTS]; float ambient[4]; BYTE local, two; GLenum control, shade, cm_face, cm_mode; } light;
    struct { float width; int factor; WORD pattern; } line;
    struct { DWORD base; } list;
    struct { float zoom[2], scale[4], bias[4], zscale, zbias; int ishift, ioffset; BYTE map_color, map_stencil; GLenum read; } pixel;
    struct { float size, min, max, fade, att[3]; } point;
    struct { GLenum front, back, cull, face; float factor, units; } polygon;
    struct { BYTE bits[128]; } stipple;
    struct { int x, y, w, h; } scissor;
    struct { GLenum func, fail, zfail, zpass; int ref; DWORD vmask, wmask; int clear; } stencil;
    struct { UNIT unit[UNITS]; int active; } tex;
    struct { GLenum matrix; float plane[CLIPS][4]; } xform;
    struct { int x, y, w, h; float n, f; } view;
    struct { float clear[4]; } accum;
    struct { float d1[2], d2[4]; int n1, n2[2]; } eval;
    BYTE on[E_COUNT];
} STATE;

typedef struct { float m[16]; } MATRIX;

/* a vertex between glBegin and glEnd: what is not used is not written */
typedef struct {
    float x, y, z, w;
    DWORD argb;
    float s, t, q;
    float s1, t1, q1;
    float nx, ny, nz;
    DWORD edge, pad;
} IV;                                   /* 64 bytes */
#define MAX_IV 2048                     /* of one piece of a primitive */

typedef struct LISTS LISTS;

typedef struct GC {
    struct GC *link;                    /* all of them: contexts */
    /* the current values that change most; cur has them for glPushAttrib only */
    DWORD argb;                         /* the colour, clamped */
    float st[UNITS][4], normal[3];
    DWORD edge;
    IV *next, *last;                    /* where the next vertex goes */
    int prim;                           /* glBegin's mode, or OUTSIDE */
    BYTE more;                          /* vertices also have what is after s and t */
    BYTE has_q;                         /* since glBegin some q was not 1 */
    DWORD first_argb, varies;           /* the colour of the first vertex; varies: others differ */
    int loop;                           /* a line loop that has already lost its beginning */

    STATE s;
    float color[4];                     /* as the program gave it */
    BYTE color_exact;                   /* color[] is what argb came from */
    DWORD dirty;                        /* D_... */
    GLenum error;

    MATRIX mv[MV_DEPTH], p[P_DEPTH], t[UNITS][T_DEPTH];
    int nmv, np, nt[UNITS];
    BYTE t_used[UNITS];                 /* its texture matrix is not the identity */
    MATRIX mvp;
    float inverse[16];                  /* of the modelview matrix, transposed: for normals */
    float plane[CLIPS][4];             /* in clip space */
    float sx, sy, sz, ox, oy, oz;       /* clip space to the window, y down */
    float gx, gy;                       /* what the chip clips itself, in units of w */

    ARRAY vertex, normals, colors, indices, coords[UNITS], edges;
    int client;                         /* the unit of glClientActiveTexture */
    int locked, nlocked;
    STORE pack, unpack;
    struct { STORE pack, unpack; ARRAY a[7]; int client; BYTE what; } cstack[ATTRIBS];
    int ncstack;
    struct { GLbitfield mask; STATE s; } *stack;   /* ATTRIBS of them */
    int nstack;

    GLenum render;                      /* GL_RENDER, GL_SELECT, GL_FEEDBACK */
    float *fb; GLenum fbtype; int fbsize, fbused;
    GLuint *sel; int selsize, selused, hits; BOOL hit; float hitmin, hitmax;
    GLuint names[NAMES]; int nnames;

    float map[10][256]; int nmap[10];   /* glPixelMap */
    struct WIN *win;                    /* the window drawn to */
    HDC dc;
    LISTS *lists;                       /* shared: display lists and textures */
    struct TEX *none[2];                /* textures 0 */
    GLuint list; GLenum list_mode;      /* being compiled */
    struct MAP *maps[2][9];
    BYTE pal[256][4]; int npal;         /* EXT_shared_texture_palette */
    DWORD pal_id;
} GC;

#define OUTSIDE (-1)

#define D_STATE   1                     /* anything the chip's states come from */
#define D_MATRIX  2                     /* modelview or projection */
#define D_PIPE    4                     /* which steps vertices need */
#define D_VIEW    8                     /* viewport, scissor, depth range */
#define D_LIGHT   16
#define D_QUADS   32                    /* the chip has chip_quad_states() instead */
#define D_BIND    64                    /* other textures, nothing else */
#define D_DRAW    (D_STATE | D_QUADS | D_BIND)
#define D_ALL     0xFFFFFFFF

extern GC *contexts;
extern GC *gc;                          /* one thread draws at a time */

void error(GLenum e);
void lacks(const char *what);           /* says once what the chip cannot do */
/* first thing in most functions: not between glBegin and glEnd */
#define OUT_OF_PRIM(...) do { if (RARELY(gc->prim != OUTSIDE)) { error(GL_INVALID_OPERATION); return __VA_ARGS__; } } while (0)
#define FAIL(e) do { error(e); return; } while (0)

/* ------------------------------------------------------------- main.c */

void *get(DWORD bytes);                 /* zeroed memory */
void *regrow(void *p, DWORD bytes);
void drop(void *p);
extern HINSTANCE self;
void switch_table(BOOL compile);

/* ------------------------------------------------------------ state.c */

BOOL new_state(GC *c);
void matrices_changed(void);
void update_matrices(void);             /* mvp and the rest, when D_MATRIX or D_VIEW */
BOOL invert(float *to, const float *m);
void current_out(void);                 /* gc's current values into s.cur */
void current_in(void);
void copy_groups(STATE *to, const STATE *from, DWORD mask);
static inline float to_unit(BYTE b) { return (float)b * (1.0f / 255.0f); }

/* 0..1 to 0..255, clamped */
static inline DWORD unit_byte(float f)
{
    union { float f; LONG i; } u = { f };
    if ((DWORD)u.i >= 0x3F800000)       /* negative or at least 1 */
        return u.i < 0 ? 0 : 255;
    u.f = f * 255.0f + 12582912.0f;
    return (DWORD)u.i & 255;
}
static inline DWORD pack_argb(float r, float g, float b, float a)
{
    return unit_byte(a) << 24 | unit_byte(r) << 16 | unit_byte(g) << 8 | unit_byte(b);
}
static inline int iround(float f)
{
    int i;
    __asm__("fistpl %0" : "=m"(i) : "t"(f) : "st");
    return i;
}
static inline int ifloor(float f) { int i = iround(f); return (float)i > f ? i - 1 : i; }
static inline float fsqrt(float f) { __asm__("fsqrt" : "+t"(f)); return f; }
static inline float fabs1(float f) { return __builtin_fabsf(f); }
float fpow(float a, float b);           /* a > 0 */
float fexp_minus(float x);              /* e to the minus x, x >= 0 */
void fsincos(double a, double *s, double *c);

/* ----------------------------------------------------------- vertex.c */

typedef struct { const BYTE *p; int stride, size; } ATTR;
typedef struct {
    ATTR pos, st[2], nrm;
    const BYTE *col; int cstride;       /* NULL: the constant argb */
    BOOL rgba;                          /* bytes as OpenGL has them, not as Direct3D */
    DWORD argb;
    BOOL varies;
    BOOL q;                             /* st have q as third number */
} BATCH;

void vertex_init(void);
void pipe_changed(void);                /* D_PIPE, D_LIGHT */
void shininess_changed(void);
typedef struct { float pos[4], color[4], normal[3], st[UNITS][4]; BYTE edge; } ELEMENT;
void fetch(int i, ELEMENT *e);          /* element i of the arrays */
void raster_pos(float x, float y, float z, float w);
void window_quad(float x0, float y0, float x1, float y1, float z, DWORD argb, float s0, float t0, float s1, float t1);
void vertex_out(void);                  /* as if by glVertex: the vertices are full */
void light_vertex(const float *eye, const float *n, DWORD argb, BOOL back, DWORD *color, DWORD *specular);

/* -------------------------------------------------------------- tex.c */

/* formats in memory, as the chip has them */
enum { F_NONE, F_565, F_1555, F_4444, F_8888, F_P8 };
#define F_BYTES(f) ((f) == F_P8 ? 1 : (f) == F_8888 ? 4 : 2)

typedef struct {
    int w, h, border;                   /* 0: not given */
    GLint internal;
    BYTE *data;                         /* rows close together, the first is t = 0 */
    BOOL dirty; int y0, y1;             /* rows that the video memory has not */
} LEVEL;

typedef struct TEX {
    GLuint name;
    struct TEX *link;                   /* in the hash */
    int target;                         /* 0: 1D, 1: 2D, -1: never bound */
    GLenum min, mag, wrap_s, wrap_t, base;   /* base: GL_RGB, GL_RGBA, GL_ALPHA.. */
    float border[4], priority;
    LEVEL level[LEVELS];
    int format;
    BYTE changed;                       /* complete and the surface have to be looked at again */
    BYTE complete;
    BYTE inverted, want_inverted;       /* bits: its red, green, blue is 1 - what was given: for GL_BLEND */
    BYTE pal[256][4]; int npal;
    BYTE direct;                        /* P8 whose surface has the colours themselves, 5-6-5 */
    BYTE pal_changes;                   /* how often they had to be made anew; MOST_CHANGES: stay with P8 */
    DWORD pal_id, pal_shown;            /* a new number for each change; the one the chip has */
    /* in the video memory (chip.c) */
    struct IDirectDrawSurface7 *surface[LEVELS];
    int nsurface;
    DWORD handle, used, palette;
    struct TEX *older, *newer;          /* those with surfaces */
} TEX;
/* where a texture's colours are from. Half-Life loads the shared palette and
 * never enables it: textures without one of their own get it all the same. */
static inline BOOL shared_palette(const TEX *t) { return gc->s.on[E_SHARED_PALETTE] || (!t->npal && gc->npal); }

struct LISTS {
    int refs;
    TEX *tex[256];
    struct LIST *list[256];
};
TEX *new_tex(GLuint name);
void unref_tex(TEX *t);
BOOL look_at(TEX *t);                   /* TRUE: it can be drawn with */
void free_textures(LISTS *l);
int components(GLenum format);          /* 0: unknown */
/* a picture of the program's to RGBA, a byte each; NULL: error() was called */
BYTE *unpack_picture(int w, int h, GLenum format, GLenum type, const void *data);
BOOL picture_layout(const STORE *st, int w, GLenum format, GLenum type, DWORD *pixel, DWORD *row, DWORD *skip);
void to_format(int format, BYTE *to, const BYTE *rgba, int n);
void from_format(int format, BYTE *rgba, const BYTE *from, int n, const TEX *t);
void pack_row(BYTE *to, const BYTE *rgba, int n, GLenum format, GLenum type);

/* ------------------------------------------------------------- list.c */

void free_lists(LISTS *l);
#define CALLS 336                       /* in OPENGL32's table */
extern const PROC exec_table[], save_table[];
extern const PROC *now_table;           /* one of the two: for extensions */
PROC extension(const char *name);
DWORD packed_size(int w, int h, GLenum format, GLenum type);

/* ------------------------------------------------------------- eval.c */

BOOL has_map(int dim, int i);
void free_maps(GC *c);

/* ------------------------------------------------------------- chip.c */

/* a vertex as ATIM1DD.DLL takes it: FVF XYZRHW, DIFFUSE, SPECULAR and one or
 * two pairs of texture coordinates */
typedef struct {
    float x, y, z, rhw;
    DWORD color, specular;
    float s, t;                         /* another pair with chip.stride 40 */
} HV;

typedef struct WIN {
    struct WIN *link;
    HWND wnd;
    int w, h, bpp;
    struct IDirectDrawSurface7 *back, *z;
    DWORD context;                      /* the HAL's */
    int interval;                       /* of wglSwapIntervalEXT */
    LONGLONG shown;                     /* when the last frame was, by QueryPerformanceCounter */
} WIN;

#define VB_SIZE 6144                    /* vertices */
#define VB_FLUSH 1024                   /* so many are enough for one call */
extern struct CHIP {
    BYTE *vb;                           /* VB_SIZE of 40 bytes */
    int nv;                             /* used */
    int stride;                         /* 32 or 40 */
    WORD *index;                        /* the next index of the open list of triangles; NULL: none is open */
    BYTE *end;                          /* of the commands' room */
    int unit[2];                        /* the texture unit of each pair of coordinates */
    int cull;                           /* 1: clockwise triangles go away, 2: the others, 0: none */
    BOOL flat;                          /* the first vertex's colour, as the states say now */
    BOOL draws;                         /* FALSE: nothing can come of it */
    BYTE blend_env;                     /* vertex colours are to be changed, see environments() */
    DWORD env_down;                     /* FFh for each colour that the texture lowers */
    BOOL specular;                      /* vertices bring it */
} chip;

BOOL chip_start(void);
WIN *chip_window(HWND wnd);             /* with surfaces of its present size */
void chip_window_gone(WIN *w);
void chip_target(void);                 /* gc->win may be another one or have other surfaces */
void chip_states(void);                 /* gc's states to the chip's */
BOOL chip_rebind(void);                 /* the same after nothing but glBindTexture; FALSE: chip_states() has to */
void chip_flat(BOOL flat);
void chip_flush(void);
void chip_wait(void);
BOOL chip_swap(WIN *w);
void chip_clear(GLbitfield mask);
void chip_drop(TEX *t);                 /* its surfaces, not the picture */
WORD *chip_lines(int n);                /* a list of n lines, two indices each, complete */
WORD *chip_triangles(int n);            /* room for n triangles in the list; NULL is impossible */
void chip_quad_states(TEX *t, BOOL blend_alpha);     /* for pixels.c: a window_quad() of t follows */
void draw_bitmap(int w, int h, const float *move, const BYTE *bits, DWORD row, int first, BOOL lsb, DWORD *known);  /* pixels.c */
BYTE *chip_lock(BOOL depth, int *pitch);
void chip_unlock(BOOL depth);
void chip_upload(TEX *t);
void chip_end(void);                    /* the process goes */
int chip_bpp(void);

/* all functions */
#include "protos.h"
API(void, ActiveTextureARB)(GLenum u);
API(void, ClientActiveTextureARB)(GLenum u);
API(void, ColorTableEXT)(GLenum target, GLenum internal, GLsizei n, GLenum format, GLenum type, const GLvoid *data);
API(void, GetColorTableEXT)(GLenum target, GLenum format, GLenum type, GLvoid *data);
API(void, GetColorTableParameterivEXT)(GLenum target, GLenum name, GLint *v);
API(void, GetColorTableParameterfvEXT)(GLenum target, GLenum name, GLfloat *v);
API(void, DrawRangeElementsEXT)(GLenum mode, GLuint a, GLuint z, GLsizei n, GLenum type, const GLvoid *q);
API(void, LockArraysEXT)(GLint first, GLsizei n);
API(void, UnlockArraysEXT)(void);
API(void, PointParameterfEXT)(GLenum name, GLfloat v);
API(void, PointParameterfvEXT)(GLenum name, const GLfloat *v);
#define COORD_PROTOS(s, t) \
    API(void, MultiTexCoord1##s##ARB)(GLenum, t); API(void, MultiTexCoord1##s##vARB)(GLenum, const t *); \
    API(void, MultiTexCoord2##s##ARB)(GLenum, t, t); API(void, MultiTexCoord2##s##vARB)(GLenum, const t *); \
    API(void, MultiTexCoord3##s##ARB)(GLenum, t, t, t); API(void, MultiTexCoord3##s##vARB)(GLenum, const t *); \
    API(void, MultiTexCoord4##s##ARB)(GLenum, t, t, t, t); API(void, MultiTexCoord4##s##vARB)(GLenum, const t *);
COORD_PROTOS(d, GLdouble) COORD_PROTOS(f, GLfloat) COORD_PROTOS(i, GLint) COORD_PROTOS(s, GLshort)
#endif
