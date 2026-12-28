#include "../src/dr_cells.h"
#include "../src/dr_camera.h"
#include "../src/dr_view.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Every omitted triangle must be wholly outside at least one clip plane.
   This also checks triangles crossing the view with no vertex inside. */
static u32 Check(const dr_mesh *M, const dr_cells *C, dr_m4 VP)
{
    dr_range R[DR_CELL_MAX];
    u32 N=DrCellsVisible(C,VP,R), Total=0;
    assert(N<=DR_CELL_MAX);
    for(u32 K=0; K<N; ++K)
    {
        assert(R[K].Count && !(R[K].Count%3) && !(R[K].First%3));
        assert(R[K].First<M->IndexCount && R[K].Count<=M->IndexCount-R[K].First);
        if(K) assert(R[K-1].First+R[K-1].Count<R[K].First);
        Total+=R[K].Count;
    }
    u32 K=0;
    for(u32 I=0; I<M->IndexCount;)
    {
        if(K<N && I==R[K].First) { I+=R[K++].Count; continue; }
        u32 Mask=63;
        for(u32 J=0; J<3; ++J)
        {
            dr_v3 P=M->Vertices[M->Indices[I++]].P;
            dr_v4 Q=DrTransform(VP,(dr_v4){P.X,P.Y,P.Z,1});
            Mask&=(Q.X<-Q.W) | ((Q.X>Q.W)<<1) | ((Q.Y<-Q.W)<<2) |
                  ((Q.Y>Q.W)<<3) | ((Q.Z<0)<<4) | ((Q.Z>Q.W)<<5);
        }
        assert(Mask);
    }
    return Total;
}

int main(void)
{
    dr_view view = DrComputeView(1024,768,16,9);
    assert(view.X==0 && view.Y==96 && view.W==1024 && view.H==576);
    u32 x,y;
    assert(DrViewCursor(view,1023,671,&x,&y) && x==65535 && y==65535);
    assert(!DrViewCursor(view,0,95,&x,&y) && x==0 && y==0);

    enum { Grid=32*24, Count=3*(Grid+1) };
    static dr_vertex V[Count];
    u32 Indices[Count], Copy[Count], Seen[Grid+1]={0};
    dr_mesh M={.Vertices=V,.Indices=Indices,.VertexCount=Count,.IndexCount=Count};
    dr_cells C, D;
    for(u32 I=0; I<Grid; ++I)
    {
        f32 X=6.f*(I%32)-96, Z=6.f*(I/32)-72;
        V[3*I].P=DrV3(X,0,Z);
        V[3*I+1].P=DrV3(X+2,0,Z);
        V[3*I+2].P=DrV3(X,1+I%13,Z+2);
        for(u32 J=0; J<3; ++J) Indices[3*I+J]=3*((I*127)%Grid)+J;
    }
    V[Count-3].P=DrV3(-150,-1,-120);
    V[Count-2].P=DrV3(150,-1,120);
    V[Count-1].P=DrV3(150,-1,-120);
    for(u32 I=Count-3; I<Count; ++I) Indices[I]=I;
    memcpy(Copy,Indices,sizeof Copy);
    assert(DrCellsBuild(&C,&M) && C.Count>1 && C.Count<=DR_CELL_MAX);
    for(u32 I=0; I<Count; I+=3)
    {
        u32 A=Indices[I];
        assert(A<Count && !(A%3) && !Seen[A/3]++);
        assert(Indices[I+1]==A+1 && Indices[I+2]==A+2);
    }
    M.Indices=Copy;
    assert(DrCellsBuild(&D,&M) && D.Count==C.Count && !memcmp(Copy,Indices,sizeof Copy));
    assert(Check(&M,&C,DrOrtho(200,200,-200,200))==Count);
    assert(!Check(&M,&C,DrOrtho(200,200,130,200)));
    assert(!Check(&M,&C,DrOrtho(200,200,-200,-130)));
    for(i32 I=-4; I<=4; ++I)
    {
        dr_v3 P=DrV3(20.f*I,0,-12.f*I);
        u32 Camera=Check(&M,&C,DrIsometric(P,30,16.f/9));
        u32 Light=Check(&M,&C,DrSunCamera(P,30,16.f/9,DrV3(-1.04f,-1,.54f),4096,9));
        assert(Camera && Camera<Count/2 && Light && Light<3*Count/4);
    }

    /* Only the large triangle reaches this view. Its centroid and all
       three vertices lie outside, and it crosses the whole viewport. */
    dr_m4 Corner=DrOrtho(2,2,100,110);
    Corner.E[12]=-65;
    assert(Check(&M,&C,Corner));

    /* A flat axis and exact D3D near/far boundaries. */
    M.IndexCount=3;
    for(u32 I=0; I<3; ++I) Copy[I]=I;
    V[0].P=DrV3(-1,-1,0);
    V[1].P=DrV3(1,-1,0);
    V[2].P=DrV3(0,1,0);
    assert(DrCellsBuild(&C,&M) && C.Count==1);
    assert(Check(&M,&C,DrIdentity())==3);
    assert(Check(&M,&C,DrOrtho(1,1,-1,0))==3);
    assert(!Check(&M,&C,DrOrtho(1,1,.1f,1)));

    V[0].P.X=NAN;
    assert(!DrCellsBuild(&C,&M) && !C.Count);
    V[0].P.X=-1;
    Copy[2]=Count;
    assert(!DrCellsBuild(&C,&M) && !C.Count);
    M.IndexCount=2;
    assert(!DrCellsBuild(&C,&M) && !C.Count);
    puts("PASS: static cells, triangle permutation, camera and shadow coverage, merged ranges");
    return 0;
}
