#include "../src/dr_backend.h"
#include "../src/dr_mesh.h"
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static bool render(const dr_backend *api, const dr_code *programs)
{
    if (!api->Start(nullptr, 1, 0, programs)) return false;
    static_assert(sizeof(dr_vertex) == 48);
    dr_vertex vertices[3]{};
    vertices[0].P = {-.8f,-.8f,.5f};
    vertices[1].P = { .8f,-.8f,.5f};
    vertices[2].P = {0,.8f,.5f};
    for (auto &v : vertices) {
        v.Color = {1,0,0,1};
        v.N = {0,0,1};
    }
    const uint32_t indices[] = {0,1,2};
    void *mesh = api->Mesh(vertices,3,indices,3);
    const dr_m4 scene[] = {DrIdentity(),DrIdentity()};
    const dr_v4 tint{1,1,1,1}, light{0,0,1,.1f};
    dr_batch triangle{mesh,scene,nullptr,0,3,0}, screen{nullptr,scene,nullptr,0,3,0};
    dr_frame frame{};
    frame.SceneBytes = sizeof scene;
    frame.Material = &tint;
    frame.MaterialBytes = sizeof tint;
    frame.Lighting = &light;
    frame.LightingBytes = sizeof light;
    frame.Sky[2] = frame.Sky[3] = 1;
    for (auto p : {DrShadow,DrMirror,DrPrepass,DrOpaque}) frame.Pass[p] = {&triangle,1};
    for (auto p : {DrPrepare,DrFinish}) frame.Pass[p] = {&screen,1};
    bool ok = mesh != nullptr;
    for (unsigned w : {128u,193u}) {
        dr_surface surface{w,96};
        std::vector<uint8_t> pixels(w*96*4);
        frame.Capture = pixels.data();
        if (!ok || !api->Resize(&surface) || !api->Draw(&frame) || !api->Drain()) {
            ok = false;
            break;
        }
        auto center = &pixels[4*(48*w+w/2)];
        ok = pixels[0]>240 && pixels[2]<10 && center[2]>240 && center[0]<10;
    }
    api->Drain();
    if (mesh) api->FreeMesh(mesh);
    api->Stop();
    return ok;
}

int main()
{
    std::ifstream file("dr_shaders.bin",std::ios::binary);
    char header[36];
    if (!file.read(header,sizeof header) || std::string(header,4)!="DRS1") return 1;
    bool ok = true;
    for (auto api : {DrDx12Backend(),DrVulkanBackend()}) {
        dr_code programs[DrProgramCount];
        std::vector<char> blobs[DrProgramCount];
        for (int i=0; i<DrProgramCount; ++i) {
            uint32_t size;
            if (!file.read(reinterpret_cast<char*>(&size),4) || !size || size>16777216) return 1;
            blobs[i].resize(size);
            if (!file.read(blobs[i].data(),size)) return 1;
            programs[i] = {blobs[i].data(),size};
        }
        bool pass = render(api,programs);
        std::printf("%s: %s offscreen triangle and resize\n",pass?"PASS":"FAIL",
                    api==DrDx12Backend()?"D3D12":"Vulkan");
        ok &= pass;
    }
    return ok ? 0 : 1;
}
