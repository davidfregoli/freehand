#include "dr_cells.h"
#include <float.h>

static dr_v2 Centroid(const dr_mesh *M, u32 I)
{
    dr_v3 A=M->Vertices[M->Indices[I]].P;
    dr_v3 B=M->Vertices[M->Indices[I+1]].P;
    dr_v3 D=M->Vertices[M->Indices[I+2]].P;
    return DrV2((f32)(((double)A.X+B.X+D.X)/3), (f32)(((double)A.Z+B.Z+D.Z)/3));
}

static u32 Bin(f32 X, f32 Lo, f32 Hi, u32 N)
{
    if(Lo==Hi) return 0;
    u32 I=(u32)((X-(double)Lo)*N/(Hi-(double)Lo));
    return I<N ? I : N-1;
}

static u32 Bucket(dr_v2 P, dr_v2 Lo, dr_v2 Hi)
{
    return Bin(P.Y,Lo.Y,Hi.Y,DR_CELL_ROWS)*DR_CELL_COLUMNS + Bin(P.X,Lo.X,Hi.X,DR_CELL_COLUMNS);
}

u32 DrCellsBuild(dr_cells *C, dr_mesh *M)
{
    if(!C) return 0;
    *C=(dr_cells){0};
    if(!M || !M->Vertices || !M->Indices || !M->IndexCount || M->IndexCount%3) return 0;

    /* Fit the grid to the centroids so long edges don't set the cell size. */
    dr_v2 Lo={FLT_MAX,FLT_MAX}, Hi={-FLT_MAX,-FLT_MAX};
    for(u32 I=0; I<M->IndexCount; I+=3)
    {
        for(u32 J=0; J<3; ++J)
        {
            u32 V=M->Indices[I+J];
            if(V>=M->VertexCount) return 0;
            dr_v3 P=M->Vertices[V].P;
            if(!DrFinite(P.X) || !DrFinite(P.Y) || !DrFinite(P.Z)) return 0;
        }
        dr_v2 P=Centroid(M,I);
        Lo=DrV2(DrMin(Lo.X,P.X),DrMin(Lo.Y,P.Y));
        Hi=DrV2(DrMax(Hi.X,P.X),DrMax(Hi.Y,P.Y));
    }

    for(u32 I=0; I<M->IndexCount; I+=3)
    {
        dr_cell *B=C->Cells+Bucket(Centroid(M,I),Lo,Hi);
        if(!B->Range.Count) B->Min=B->Max=M->Vertices[M->Indices[I]].P;
        for(u32 J=0; J<3; ++J)
        {
            dr_v3 P=M->Vertices[M->Indices[I+J]].P;
            B->Min=DrV3(DrMin(B->Min.X,P.X),DrMin(B->Min.Y,P.Y),DrMin(B->Min.Z,P.Z));
            B->Max=DrV3(DrMax(B->Max.X,P.X),DrMax(B->Max.Y,P.Y),DrMax(B->Max.Z,P.Z));
        }
        B->Range.Count+=3;
    }

    /* In-place counting sort. Each swap fills the next free triangle in
       its destination bucket, leaving any displaced triangle to retry. */
    u32 Next[DR_CELL_MAX], First=0;
    for(u32 K=0; K<DR_CELL_MAX; ++K)
    {
        Next[K]=C->Cells[K].Range.First=First;
        First+=C->Cells[K].Range.Count;
    }
    for(u32 K=0; K<DR_CELL_MAX; ++K)
    {
        dr_cell *B=C->Cells+K;
        while(Next[K]<B->Range.First+B->Range.Count)
        {
            u32 I=Next[K], Dest=Bucket(Centroid(M,I),Lo,Hi);
            u32 To=Next[Dest];
            Next[Dest]+=3;
            if(Dest==K) continue;
            for(u32 J=0; J<3; ++J)
            {
                u32 V=M->Indices[I+J];
                M->Indices[I+J]=M->Indices[To+J];
                M->Indices[To+J]=V;
            }
        }
        if(B->Range.Count) C->Cells[C->Count++]=*B;
    }
    return 1;
}

/* Project the entire box onto each clip axis. Allow for rounding in the
   shader's dot product, including cancellation against the translation. */
static u32 Outside(const dr_cell *B, const f32 *E)
{
    for(u32 I=0; I<3; ++I)
    {
        f32 X=E[I]*B->Min.X, U=E[I]*B->Max.X;
        f32 Y=E[I+4]*B->Min.Y, V=E[I+4]*B->Max.Y;
        f32 Z=E[I+8]*B->Min.Z, W=E[I+8]*B->Max.Z;
        f32 T=E[I+12];
        f32 Pad=8*FLT_EPSILON*(1+DrAbs(T)+DrAbs(X)+DrAbs(U)+DrAbs(Y)+DrAbs(V)+DrAbs(Z)+DrAbs(W));
        if(DrMin(X,U)+DrMin(Y,V)+DrMin(Z,W)+T>1+Pad ||
           DrMax(X,U)+DrMax(Y,V)+DrMax(Z,W)+T<(I==2 ? 0 : -1)-Pad) return 1;
    }
    return 0;
}

u32 DrCellsVisible(const dr_cells *C, dr_m4 VP, dr_range Out[DR_CELL_MAX])
{
    if(!C || !Out) return 0;
    u32 Ortho=VP.E[3]==0 && VP.E[7]==0 && VP.E[11]==0 && VP.E[15]==1;
    u32 N=0;
    for(u32 K=0; K<C->Count; ++K)
    {
        const dr_cell *B=C->Cells+K;
        if(Ortho && Outside(B,VP.E)) continue;
        dr_range R=B->Range;
        if(N && Out[N-1].First+Out[N-1].Count==R.First) Out[N-1].Count+=R.Count;
        else Out[N++]=R;
    }
    return N;
}
