#ifndef DR_CAMERA_H
#define DR_CAMERA_H
#include "dr_math.h"

static inline dr_m4 DrIsometric(dr_v3 Focus, f32 Height, f32 Aspect)
{
    dr_v3 Back=DrV3Normalize(DrV3(1,1,1));
    dr_v3 Eye=DrV3Add(Focus,DrV3Scale(Back,320));
    return DrMultiply(DrOrtho(Height*Aspect*.5f,Height*.5f,120,520),
                      DrLookAt(Eye,Focus,DrV3(0,1,0)));
}

static inline dr_m4 DrSunCamera(dr_v3 Focus, f32 Height, f32 Aspect,
                                dr_v3 Sun, u32 Resolution, f32 CasterHeight)
{
    DrAssert(Resolution && Sun.Y < 0 && Height > 0 && Aspect > 0);
    Sun=DrV3Normalize(Sun);
    f32 Radius=Height*.5f*DrSqrt(Aspect*Aspect+3)+6;
    Radius=(floorf(Radius*.25f)+1)*4;
    dr_v3 Up=DrV3(0,0,-1);
    dr_v3 S=DrV3Normalize(DrV3Cross(Sun,Up)), U=DrV3Cross(S,Sun);
    f32 Texel=2*Radius/(f32)Resolution;
    f32 X=DrV3Dot(S,Focus), Y=DrV3Dot(U,Focus);
    dr_v3 Centre=DrV3Add(Focus,DrV3Add(
        DrV3Scale(S,floorf(X/Texel+.5f)*Texel-X),
        DrV3Scale(U,floorf(Y/Texel+.5f)*Texel-Y)));
    f32 Depth=Radius+DrMax(14,CasterHeight/-Sun.Y);
    dr_m4 View=DrLookAt(DrV3Sub(Centre,DrV3Scale(Sun,Depth+1)),Centre,Up);
    return DrMultiply(DrOrtho(Radius,Radius,1,2*Depth+1),View);
}
#endif
