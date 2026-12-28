/* Aspect-fit viewport shared by presentation and pointer picking. */
#ifndef DR_VIEW_H
#define DR_VIEW_H

#include "dr_math.h"

typedef struct dr_view
{
    i32 X, Y; /* top-left of the view in the client area, pixels */
    i32 W, H; /* its size in pixels */
} dr_view;

static inline dr_view
DrComputeView(i32 ClientW, i32 ClientH, u32 OutputW, u32 OutputH)
{
    dr_view V = {0, 0, ClientW, ClientH};
    if(ClientW <= 0 || ClientH <= 0 || !OutputW || !OutputH) return V;
    /* The larger of the two fits that stays inside: width-bound when the
       window is relatively taller than the target. Integer maths: no rounding
       drift between the present pass and the cursor. */
    if((i64)ClientW * OutputH <= (i64)ClientH * OutputW)
    {
        V.W = ClientW;
        V.H = (i32)(((i64)ClientW * OutputH + OutputW / 2) / OutputW);
    }
    else
    {
        V.H = ClientH;
        V.W = (i32)(((i64)ClientH * OutputW + OutputH / 2) / OutputH);
    }
    if(V.W < 1) V.W = 1;
    if(V.H < 1) V.H = 1;
    V.X = (ClientW - V.W) / 2;
    V.Y = (ClientH - V.H) / 2;
    return V;
}

/* A client-area point over the view, as the cursor record carries it:
   0..65535 across each axis; returns 0 (and clamps) when outside it. */
static inline u32
DrViewCursor(dr_view V, i32 X, i32 Y, u32 *OutX, u32 *OutY)
{
    i64 Nx = ((i64)(X - V.X) * 65535 + (V.W - 1) / 2) / (V.W > 1 ? V.W - 1 : 1);
    i64 Ny = ((i64)(Y - V.Y) * 65535 + (V.H - 1) / 2) / (V.H > 1 ? V.H - 1 : 1);
    u32 Inside = X >= V.X && X < V.X + V.W && Y >= V.Y && Y < V.Y + V.H;
    *OutX = (u32)(Nx < 0 ? 0 : Nx > 65535 ? 65535 : Nx);
    *OutY = (u32)(Ny < 0 ? 0 : Ny > 65535 ? 65535 : Ny);
    return Inside;
}

#endif
