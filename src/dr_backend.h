#ifndef DR_BACKEND_H
#define DR_BACKEND_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* All pointers passed in are borrowed for one call. Single render thread.
   NativeWindow is a HWND on Windows and SDL_Window* on Linux. */
enum dr_program {
    DrShadowVS,DrPropLightVS,DrWorldVS,DrPropVS,DrHudVS,
    DrWorldPS,DrDepthPS,DrParticlePS,DrPreparePS,DrFinishPS,DrHudPS,DrProgramCount
};
typedef struct dr_code { const void *Data; uint32_t Bytes; } dr_code;
typedef struct dr_surface {
    uint32_t Width,Height; /* requested */
    uint32_t RenderWidth,RenderHeight;
#ifndef _WIN32
    uint32_t Deck;
#endif
} dr_surface;
enum dr_pass {
    DrShadow,DrMirror,DrPrepass,DrOpaque,DrGlass,DrParticles,DrPrepare,DrFinish,DrOverlay,DrPassCount
};
/* No culling. Triangle lists. Depth D32F, clear 1. HDR RGBA16F.
   Shadow 4096 square (1024 on the Deck preset) depth only, LESS/write, ShadowVS or PropLightVS.
   Mirror ceil(render/2) (1x1 sky on Deck) HDR clear Sky, LESS/write, WorldVS/PropVS + WorldPS.
   Prepass render size LESS/write, DepthPS with R32F depth (clear 1),
   RG16F velocity and R8 reactive (clear 0). Always runs, at native resolution.
   Opaque HDR clear Sky, same DSV LEQUAL/read, WorldPS.
   Glass/Particles load HDR and DSV, LEQUAL/read SRC_ALPHA INV_SRC_ALPHA
   WorldPS/ParticlePS. Prepare fullscreen HDR with PreparePS, then Finish fullscreen output UNORM with FinishPS,
   Overlay aspect fitted using Ui, premultiplied HudPS. All fullscreen use HudVS.
   Registers b0 per draw, b1 material b2 lights per frame, t0 shadow, t1 BGRA HUD,
   t2 mirror (dummy during mirror), t3 HDR for Prepare then prepared color for Finish, t4 main DSV, t5 RGBA8 GI array. s0 linear
   comparison LEQUAL, s1 linear, both clamp. Vulkan shifts b0 t3 s9, set 0.
   Vertex stride 48, float3 POSITION NORMAL float4 COLOR float2 TEXCOORD.
   Instance stride 32 float4 PLACEMENT0/1. Vulkan locations in that order.
   Fullscreen draws and trailing particles have no index buffer. */
typedef struct dr_batch {
    void *Mesh; /* opaque handle, null for fullscreen or streaming vertices */
    const void *Scene; /* b0 */
    const void *Stream; /* nonindexed vertices OR instance rows */
    uint32_t First,Count,Instances; /* Instances=0 ordinary draw. Stream starts at instance zero. */
} dr_batch;
typedef struct dr_list { const dr_batch *Draws; uint32_t Count; } dr_list;
typedef struct dr_frame {
    dr_list Pass[DrPassCount];
    const void *Material,*Lighting;
    uint32_t SceneBytes,MaterialBytes,LightingBytes;
    const uint32_t *Hud; /* null if unchanged, tightly packed 1280x720 BGRA */
    uint32_t Ui[4]; /* x,y,width,height */
    float Sky[4];
    uint8_t *Capture; /* optional output, tightly packed top-down BGRA */
    double *GpuMs; /* optional, remains valid until Drain */
#ifndef _WIN32
    uint32_t HudRect[4]; /* dirty x,y,width,height. Zero width requests a full upload. */
#endif
} dr_frame;
typedef struct dr_backend {
    int (*Start)(void *NativeWindow,int Offscreen,int Vsync,const dr_code *Programs);
    void (*Stop)(void);
    int (*Drain)(void);
    int (*Resize)(dr_surface *Surface);
    void *(*Mesh)(const void *Vertices,uint32_t VertexCount,const uint32_t *Indices,uint32_t IndexCount);
    void (*FreeMesh)(void *Handle);
    int (*Gi)(const void *Data,uint32_t Width,uint32_t Height,uint32_t Slices);
    int (*Draw)(const dr_frame *Frame);
} dr_backend;
const dr_backend *DrDx12Backend(void);
const dr_backend *DrVulkanBackend(void);
#ifdef __cplusplus
}
#endif
#endif
