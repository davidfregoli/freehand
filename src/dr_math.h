/* Right handed, Y up. Column-major matrices, clip depth 0..1. */
#ifndef DR_MATH_H
#define DR_MATH_H
#include <math.h>
#include <assert.h>
#include <stdint.h>
typedef int32_t i32;
typedef uint32_t u32;
typedef int64_t i64;
typedef float f32;

#define DR_PI 3.14159265358979323846f
#define DR_TAU (2.0f * DR_PI)
#ifdef DR_INTERNAL
#define DrAssert(Condition) assert(Condition)
#else
#define DrAssert(Condition) ((void)0)
#endif

typedef struct dr_v2 { f32 X, Y; } dr_v2;
typedef struct dr_v3 { f32 X, Y, Z; } dr_v3;
typedef struct dr_v4 { f32 X, Y, Z, W; } dr_v4;
typedef struct dr_m4 { f32 E[16]; } dr_m4;

static inline f32 DrAbs(f32 X) { return X < 0 ? -X : X; }
static inline f32 DrMin(f32 A, f32 B) { return A < B ? A : B; }
static inline f32 DrMax(f32 A, f32 B) { return A > B ? A : B; }
static inline f32 DrClamp(f32 X, f32 Lo, f32 Hi) { return DrMin(DrMax(X, Lo), Hi); }
static inline u32 DrFinite(f32 X) { union { f32 F; u32 U; } V = {X}; return (V.U & 0x7f800000u) != 0x7f800000u; }
static inline f32 DrSqrt(f32 X) { DrAssert(DrFinite(X) && X >= 0); return X > 0 ? sqrtf(X) : 0; }
static inline f32
DrWrapAngle(f32 X)
{
    /* Simulation angles stay bounded; reject corrupt state before any cast. */
    DrAssert(DrFinite(X) && DrAbs(X) < 1000000.0f);
    if(!DrFinite(X) || DrAbs(X) >= 1000000.0f) return 0;
    X -= (f32)(i32)(X / DR_TAU) * DR_TAU;
    if(X > DR_PI) X -= DR_TAU;
    if(X < -DR_PI) X += DR_TAU;
    return X;
}
static inline f32
DrSin(f32 X)
{
    X = DrWrapAngle(X);
    if(X > DR_PI * 0.5f) X = DR_PI - X;
    if(X < -DR_PI * 0.5f) X = -DR_PI - X;
    f32 Q = X * X;
    return X * (1.0f + Q * (-1.0f/6.0f + Q * (1.0f/120.0f + Q * (-1.0f/5040.0f +
        Q * (1.0f/362880.0f + Q * (-1.0f/39916800.0f + Q * (1.0f/6227020800.0f)))))));
}
static inline f32 DrCos(f32 X) { return DrSin(DrWrapAngle(X) + DR_PI * 0.5f); }
static inline dr_v2 DrV2(f32 X, f32 Y) { dr_v2 R = {X,Y}; return R; }
static inline dr_v2 DrV2Add(dr_v2 A, dr_v2 B) { return DrV2(A.X+B.X,A.Y+B.Y); }
static inline dr_v2 DrV2Sub(dr_v2 A, dr_v2 B) { return DrV2(A.X-B.X,A.Y-B.Y); }
static inline dr_v2 DrV2Scale(dr_v2 A, f32 S) { return DrV2(A.X*S,A.Y*S); }
static inline f32 DrV2Dot(dr_v2 A, dr_v2 B) { return A.X*B.X + A.Y*B.Y; }
static inline f32 DrV2Length(dr_v2 A) { return DrSqrt(DrV2Dot(A,A)); }
static inline dr_v3 DrV3(f32 X, f32 Y, f32 Z) { dr_v3 R = {X,Y,Z}; return R; }
static inline dr_v3 DrV3Add(dr_v3 A, dr_v3 B) { return DrV3(A.X+B.X,A.Y+B.Y,A.Z+B.Z); }
static inline dr_v3 DrV3Sub(dr_v3 A, dr_v3 B) { return DrV3(A.X-B.X,A.Y-B.Y,A.Z-B.Z); }
static inline dr_v3 DrV3Scale(dr_v3 A, f32 S) { return DrV3(A.X*S,A.Y*S,A.Z*S); }
static inline f32 DrV3Dot(dr_v3 A, dr_v3 B) { return A.X*B.X + A.Y*B.Y + A.Z*B.Z; }
static inline dr_v3 DrV3Cross(dr_v3 A, dr_v3 B) { return DrV3(A.Y*B.Z-A.Z*B.Y,A.Z*B.X-A.X*B.Z,A.X*B.Y-A.Y*B.X); }
static inline dr_v3 DrV3Normalize(dr_v3 A) { f32 L = DrSqrt(DrV3Dot(A,A)); return L > 0.000001f ? DrV3Scale(A,1/L) : DrV3(0,0,0); }
static inline dr_m4
DrIdentity(void)
{
    dr_m4 M = {{0}}; M.E[0] = M.E[5] = M.E[10] = M.E[15] = 1; return M;
}
static inline dr_m4
DrMultiply(dr_m4 A, dr_m4 B)
{
    dr_m4 R = {{0}};
    for(u32 C = 0; C < 4; ++C) for(u32 Row = 0; Row < 4; ++Row)
        for(u32 K = 0; K < 4; ++K) R.E[C*4+Row] += A.E[K*4+Row] * B.E[C*4+K];
    return R;
}
static inline dr_v4
DrTransform(dr_m4 M, dr_v4 V)
{
    dr_v4 R = {
        M.E[0]*V.X + M.E[4]*V.Y + M.E[8]*V.Z + M.E[12]*V.W,
        M.E[1]*V.X + M.E[5]*V.Y + M.E[9]*V.Z + M.E[13]*V.W,
        M.E[2]*V.X + M.E[6]*V.Y + M.E[10]*V.Z + M.E[14]*V.W,
        M.E[3]*V.X + M.E[7]*V.Y + M.E[11]*V.Z + M.E[15]*V.W}; return R;
}
static inline dr_m4
DrLookAt(dr_v3 Eye, dr_v3 Target, dr_v3 Up)
{
    dr_v3 Z = DrV3Normalize(DrV3Sub(Eye,Target));
    dr_v3 X = DrV3Normalize(DrV3Cross(Up,Z));
    dr_v3 Y = DrV3Cross(Z,X);
    dr_m4 M = DrIdentity();
    M.E[0]=X.X; M.E[4]=X.Y; M.E[8]=X.Z; M.E[12]=-DrV3Dot(X,Eye);
    M.E[1]=Y.X; M.E[5]=Y.Y; M.E[9]=Y.Z; M.E[13]=-DrV3Dot(Y,Eye);
    M.E[2]=Z.X; M.E[6]=Z.Y; M.E[10]=Z.Z; M.E[14]=-DrV3Dot(Z,Eye);
    return M;
}
/* Orthographic projection for the fixed isometric camera: view space looks
   down -Z, clip depth 0 at Near and 1 at Far. */
static inline dr_m4
DrOrtho(f32 HalfWidth, f32 HalfHeight, f32 Near, f32 Far)
{
    DrAssert(HalfWidth > 0 && HalfHeight > 0 && Far > Near);
    dr_m4 M = {{0}};
    M.E[0] = 1/HalfWidth; M.E[5] = 1/HalfHeight; M.E[10] = 1/(Near-Far);
    M.E[14] = Near/(Near-Far); M.E[15] = 1; return M;
}
static inline f32 DrMoveTowards(f32 A, f32 B, f32 Step) { return A + DrClamp(B-A, -Step, Step); }
static inline dr_v2 DrForward(f32 Yaw) { return DrV2(DrSin(Yaw),DrCos(Yaw)); }
#endif
