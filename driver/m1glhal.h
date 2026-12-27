/* What ATIM1DD.DLL gives to the OpenGL driver ATIM1GL.DLL: the calls that it
 * makes for Direct3D's runtime, for use without it. Call them with the Win16
 * lock held.
 * SPDX-License-Identifier: MIT */
#ifndef M1GLHAL_H
#define M1GLHAL_H
#define M1GLHAL_VERSION 1
typedef struct {
    DWORD (WINAPI *ContextCreate)(LPD3DHAL_CONTEXTCREATEDATA d);
    DWORD (WINAPI *ContextDestroy)(LPD3DHAL_CONTEXTDESTROYDATA d);
    DWORD (WINAPI *DrawPrimitives2)(LPD3DHAL_DRAWPRIMITIVES2DATA d);
    DWORD (WINAPI *CreateSurfaceEx)(LPDDHAL_CREATESURFACEEXDATA d);
    void (WINAPI *Wait)(void);          /* until the chip has finished */
} M1GLHAL;
/* exported as OpenGLCalls; NULL: another version, or no mode is set */
typedef const M1GLHAL *(WINAPI *M1GLHAL_GET)(DWORD version);
#endif
