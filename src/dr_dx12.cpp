// Native D3D12 backend. A single direct queue owns rendering and copies.
// Only the allocator, CPU uploads and timestamp results need per-frame slots.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "dr_backend.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <climits>
#include <cstdio>
#include <cstring>
#include <new>

namespace {
using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;
using List = ID3D12GraphicsCommandList;
using State = D3D12_RESOURCE_STATES;
using Handle = D3D12_CPU_DESCRIPTOR_HANDLE;

constexpr UINT Frames = 3, ShadowSize = 4096, HudW = 1280, HudH = 720;
constexpr UINT VertexStride = 48, InstanceStride = 32;
constexpr DXGI_FORMAT Hdr = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT Bgra = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr State Pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr State Target = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr State DepthWrite = D3D12_RESOURCE_STATE_DEPTH_WRITE;
constexpr State CopyDest = D3D12_RESOURCE_STATE_COPY_DEST;
constexpr State Present = D3D12_RESOURCE_STATE_PRESENT;

enum Rtv { Mirror, DepthValue, Velocity, Reactive, Lit, Prepared, Back };
enum Dsv { ShadowZ, MirrorZ, MainZ, MainRead };
enum Table { ShadowTable, MirrorTable, WorldTable, PrepareTable, FinishTable, Tables };
constexpr UINT TextureCount = 6;

struct FrameSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<List> list;
    Resource upload, timestamps;
    UINT64 done = 0;
    size_t capacity = 0;
    uint8_t *mapped = nullptr;
    double *gpuMs = nullptr;
};

struct Geometry {
    Resource buffer;
    D3D12_VERTEX_BUFFER_VIEW vb{};
    D3D12_INDEX_BUFFER_VIEW ib{};
};

struct Heap {
    ComPtr<ID3D12DescriptorHeap> heap;
    UINT stride = 0;
    Handle cpu(UINT index) const
    {
        auto h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t(index) * stride;
        return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(Table table) const
    {
        auto h = heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(table) * TextureCount * stride;
        return h;
    }
};

struct Targets {
    Resource back[Frames], mirror, mirrorZ, z, depth, velocity, reactive;
    Resource hdr, prepared, capture;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 captureBytes = 0;
    UINT w = 0, h = 0, rw = 0, rh = 0;
};

struct Renderer {
    HWND window = nullptr;
    UINT vsync = 0, chainFlags = 0;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> chain;
    ComPtr<ID3D12Fence> fence;
    UINT64 serial = 0, frequency = 0;
    ComPtr<ID3D12QueryHeap> queries;
    FrameSlot slots[Frames];
    UINT next = 0;
    Heap rtv, dsv, srv;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipelines[DrPassCount][2];
    Resource shadow, hud, gi;
    Targets t;
    bool ready = false;
} g;

bool check(HRESULT hr, const char *call, int line)
{
    if (SUCCEEDED(hr)) return true;
    std::fprintf(stderr, "DX12 line %d: %s failed (0x%08lX)\n", line, call, (unsigned long)hr);
    if (g.device && (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET))
        std::fprintf(stderr, "DX12 removal reason 0x%08lX\n", (unsigned long)g.device->GetDeviceRemovedReason());
    return false;
}
#define DX(call) do { if (!check((call), #call, __LINE__)) return false; } while (0)

bool heap(Heap &out, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count)
{
    D3D12_DESCRIPTOR_HEAP_DESC d{};
    d.Type = type;
    d.NumDescriptors = count;
    if (type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
        d.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    DX(g.device->CreateDescriptorHeap(&d, IID_PPV_ARGS(&out.heap)));
    out.stride = g.device->GetDescriptorHandleIncrementSize(type);
    return true;
}

bool resource(Resource &out, D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC &desc,
              State initial, const D3D12_CLEAR_VALUE *clear = nullptr)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    props.CreationNodeMask = props.VisibleNodeMask = 1;
    DX(g.device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, initial,
                                          clear, IID_PPV_ARGS(&out)));
    return true;
}

bool buffer(Resource &out, UINT64 bytes, D3D12_HEAP_TYPE type, State initial)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return resource(out, type, d, initial);
}

bool texture(Resource &out, UINT w, UINT h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
             State state, UINT slices = 1)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = static_cast<UINT16>(slices);
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 1;
    return resource(out, D3D12_HEAP_TYPE_DEFAULT, d, state,
                    flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL ? &clear : nullptr);
}

bool depthTarget(Resource &out, Dsv id, UINT w, UINT h)
{
    if (!texture(out, w, h, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                 id == MirrorZ ? DepthWrite : Pixel)) return false;
    D3D12_DEPTH_STENCIL_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_D32_FLOAT;
    d.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    g.device->CreateDepthStencilView(out.Get(), &d, g.dsv.cpu(id));
    if (id == MainZ) {
        d.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
        g.device->CreateDepthStencilView(out.Get(), &d, g.dsv.cpu(MainRead));
    }
    return true;
}

bool colorTarget(Resource &out, Rtv id, UINT w, UINT h, DXGI_FORMAT format, State initial)
{
    if (!texture(out, w, h, format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, initial)) return false;
    g.device->CreateRenderTargetView(out.Get(), nullptr, g.rtv.cpu(id));
    return true;
}

// Prebuild immutable tables. Null SRVs keep writable images out of the
// current bindings even when the same pixel shader runs in several passes.
void descriptors()
{
    const Targets &t = g.t;
    for (UINT table = 0; table < Tables; ++table) {
        ID3D12Resource *images[TextureCount] = {
            table == ShadowTable ? nullptr : g.shadow.Get(), g.hud.Get(),
            table >= WorldTable ? t.mirror.Get() : nullptr,
            table == PrepareTable ? t.hdr.Get() :
                table == FinishTable ? t.prepared.Get() : nullptr,
            table >= PrepareTable ? t.z.Get() : nullptr, g.gi.Get()
        };
        const DXGI_FORMAT formats[TextureCount] = {
            DXGI_FORMAT_R32_FLOAT, Bgra, Hdr, Hdr, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM
        };
        for (UINT i = 0; i < TextureCount; ++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Format = formats[i];
            if (i == 5) {
                d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                d.Texture2DArray.MipLevels = 1;
                d.Texture2DArray.ArraySize = g.gi ? g.gi->GetDesc().DepthOrArraySize : 1;
            } else {
                d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                d.Texture2D.MipLevels = 1;
            }
            g.device->CreateShaderResourceView(images[i], &d, g.srv.cpu(table * TextureCount + i));
        }
    }
}

void transition(List *list, const Resource &image, State before, State after)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = { image.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
    list->ResourceBarrier(1, &b);
}

bool rootSignature()
{
    D3D12_DESCRIPTOR_RANGE textures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, TextureCount, 0, 0, 0};
    D3D12_ROOT_PARAMETER p[4]{};
    for (UINT i = 0; i < 3; ++i) {
        p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[i].Descriptor.ShaderRegister = i;
    }
    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[3].DescriptorTable = {1, &textures};
    p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (UINT i = 0; i < 2; ++i) {
        auto &s = samplers[i];
        s.ShaderRegister = i;
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        s.Filter = i ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.MaxAnisotropy = 1;
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        s.MaxLOD = D3D12_FLOAT32_MAX;
    }
    D3D12_ROOT_SIGNATURE_DESC d{4, p, 2, samplers, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob, errors;
    const HRESULT hr = D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
    if (errors) std::fprintf(stderr, "DX12: %s\n", static_cast<const char *>(errors->GetBufferPointer()));
    DX(hr);
    DX(g.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g.root)));
    return true;
}

bool pipeline(const dr_code *code, UINT pass, bool props)
{
    static const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"PLACEMENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        {"PLACEMENT", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}
    };
    static const dr_program pixels[DrPassCount] = {
        DrProgramCount, DrWorldPS, DrDepthPS, DrWorldPS, DrWorldPS, DrParticlePS,
        DrPreparePS, DrFinishPS, DrHudPS
    };
    const bool screen = pass >= DrPrepare;
    const auto vs = screen ? DrHudVS : pass == DrShadow ? (props ? DrPropLightVS : DrShadowVS)
                                                        : (props ? DrPropVS : DrWorldVS);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g.root.Get();
    d.VS = {code[vs].Data, code[vs].Bytes};
    if (!screen) d.InputLayout = {layout, props ? 6u : 4u};
    if (pass != DrShadow) {
        const auto &ps = code[pixels[pass]];
        d.PS = {ps.Data, ps.Bytes};
        d.NumRenderTargets = 1;
        d.RTVFormats[0] = pass >= DrFinish ? Bgra : Hdr;
        if (pass == DrPrepass) {
            d.NumRenderTargets = 3;
            d.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
            d.RTVFormats[1] = DXGI_FORMAT_R16G16_FLOAT;
            d.RTVFormats[2] = DXGI_FORMAT_R8_UNORM;
        }
    }
    d.SampleMask = UINT_MAX;
    d.SampleDesc.Count = 1;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    auto &z = d.DepthStencilState;
    z.DepthEnable = !screen;
    z.DepthWriteMask = pass <= DrPrepass ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    z.DepthFunc = pass <= DrPrepass ? D3D12_COMPARISON_FUNC_LESS : D3D12_COMPARISON_FUNC_LESS_EQUAL;
    z.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    z.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    z.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                   D3D12_COMPARISON_FUNC_ALWAYS};
    z.BackFace = z.FrontFace;
    if (!screen) d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    auto &b = d.BlendState.RenderTarget[0];
    b.BlendEnable = pass == DrGlass || pass == DrParticles || pass == DrOverlay;
    b.SrcBlend = pass == DrOverlay ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;
    b.SrcBlendAlpha = D3D12_BLEND_ONE;
    b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.LogicOp = D3D12_LOGIC_OP_NOOP;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    const HRESULT hr = g.device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&g.pipelines[pass][props]));
    if (FAILED(hr)) std::fprintf(stderr, "DX12: pipeline pass %u, instanced %d\n", pass, int(props));
    DX(hr);
    return true;
}

bool waitFor(UINT64 value)
{
    if (!value) return true;
    if (g.fence->GetCompletedValue() < value)
        DX(g.fence->SetEventOnCompletion(value, nullptr)); // null event blocks this thread
    if (g.fence->GetCompletedValue() == UINT64_MAX) {
        check(g.device->GetDeviceRemovedReason(), "fence completion", __LINE__);
        return false;
    }
    return true;
}

bool retire(FrameSlot &slot)
{
    if (!waitFor(slot.done)) return false;
    slot.done = 0;
    if (slot.gpuMs) {
        D3D12_RANGE read{0, 2 * sizeof(UINT64)}, none{};
        void *ptr = nullptr;
        DX(slot.timestamps->Map(0, &read, &ptr));
        const auto *ticks = static_cast<const UINT64 *>(ptr);
        *slot.gpuMs = double(ticks[1] - ticks[0]) * 1000.0 / double(g.frequency);
        slot.timestamps->Unmap(0, &none);
        slot.gpuMs = nullptr;
    }
    return true;
}

int drain()
{
    bool ok = true;
    for (auto &slot : g.slots) {
        if (!retire(slot)) {
            slot.gpuMs = nullptr; // never keep a caller's pointer past Drain
            ok = false;
        }
    }
    return ok;
}

bool begin(FrameSlot &slot)
{
    if (!retire(slot)) return false;
    DX(slot.allocator->Reset());
    DX(slot.list->Reset(slot.allocator.Get(), nullptr));
    return true;
}

bool execute(FrameSlot &slot)
{
    DX(slot.list->Close());
    ID3D12CommandList *commands[] = {slot.list.Get()};
    g.queue->ExecuteCommandLists(1, commands);
    return true;
}

bool signal(FrameSlot &slot)
{
    DX(g.queue->Signal(g.fence.Get(), g.serial + 1));
    slot.done = ++g.serial;
    return true;
}

void stop()
{
    drain();
    for (auto &slot : g.slots)
        if (slot.mapped) slot.upload->Unmap(0, nullptr);
    g = Renderer{};
}

bool chooseDevice()
{
    DX(CreateDXGIFactory2(0, IID_PPV_ARGS(&g.factory)));
    ComPtr<IDXGIFactory6> modern;
    g.factory.As(&modern);
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT hr = modern ?
            modern->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) :
            g.factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        DX(hr);
        DXGI_ADAPTER_DESC1 desc{};
        DX(adapter->GetDesc1(&desc));
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        ComPtr<ID3D12Device> candidate;
        if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&candidate)))) continue;
        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_0};
        if (FAILED(candidate->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) ||
            sm.HighestShaderModel < D3D_SHADER_MODEL_6_0) continue;
        g.device = candidate;
        std::printf("DX12 %shardware %ls, %llu MiB\n", g.window ? "" : "Offscreen ",
                    desc.Description, static_cast<unsigned long long>(desc.DedicatedVideoMemory >> 20));
        return true;
    }
    std::fprintf(stderr, "DX12: no hardware adapter with Shader Model 6.0\n");
    return false;
}

bool initialize(const dr_code *code)
{
    if (!chooseDevice()) return false;
    if (g.window && !g.vsync) {
        ComPtr<IDXGIFactory5> f;
        BOOL tearing = FALSE;
        if (SUCCEEDED(g.factory.As(&f)) &&
            SUCCEEDED(f->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing)) &&
            tearing) g.chainFlags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    D3D12_COMMAND_QUEUE_DESC q{};
    q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    DX(g.device->CreateCommandQueue(&q, IID_PPV_ARGS(&g.queue)));
    DX(g.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)));
    DX(g.queue->GetTimestampFrequency(&g.frequency));
    if (!g.frequency) return false;
    D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * Frames, 0};
    DX(g.device->CreateQueryHeap(&queries, IID_PPV_ARGS(&g.queries)));
    for (auto &slot : g.slots) {
        DX(g.device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&slot.allocator)));
        DX(g.device->CreateCommandList(0, q.Type, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.list)));
        DX(slot.list->Close());
        if (!buffer(slot.timestamps, 2 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK, CopyDest)) return false;
    }
    if (!heap(g.rtv, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, Back + Frames) ||
        !heap(g.dsv, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, MainRead + 1) ||
        !heap(g.srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, TextureCount * Tables) ||
        !depthTarget(g.shadow, ShadowZ, ShadowSize, ShadowSize) ||
        !texture(g.hud, HudW, HudH, Bgra, D3D12_RESOURCE_FLAG_NONE, Pixel) ||
        !rootSignature()) return false;
    for (UINT i = 0; i < DrPassCount; ++i) {
        if (!pipeline(code, i, false)) return false;
        if (i <= DrGlass && !pipeline(code, i, true)) return false;
    }
    return true;
}

int start(void *window, int offscreen, int vsync, const dr_code *code)
{
    if (g.device || !code || (!offscreen && !window)) return 0;
    g.window = offscreen ? nullptr : static_cast<HWND>(window);
    g.vsync = vsync ? 1u : 0u;
    if (initialize(code)) return 1;
    stop();
    return 0;
}

bool backBuffers(UINT w, UINT h)
{
    if (!g.window)
        return colorTarget(g.t.back[0], Back, w, h, Bgra, Present);
    if (!g.chain) {
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = w;
        d.Height = h;
        d.Format = Bgra;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = Frames;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.Flags = g.chainFlags;
        ComPtr<IDXGISwapChain1> chain;
        DX(g.factory->CreateSwapChainForHwnd(g.queue.Get(), g.window, &d, nullptr, nullptr, &chain));
        DX(chain.As(&g.chain));
        DX(g.factory->MakeWindowAssociation(g.window, DXGI_MWA_NO_ALT_ENTER));
    } else {
        DX(g.chain->ResizeBuffers(Frames, w, h, Bgra, g.chainFlags));
    }
    for (UINT i = 0; i < Frames; ++i) {
        DX(g.chain->GetBuffer(i, IID_PPV_ARGS(&g.t.back[i])));
        g.device->CreateRenderTargetView(g.t.back[i].Get(), nullptr, g.rtv.cpu(Back + i));
    }
    return true;
}

int resize(dr_surface *s)
{
    if (!s || !s->Width || !s->Height || !g.device || !drain()) return 0;
    g.ready = false;
    g.t = Targets{};
    Targets &t = g.t;
    t.w = s->Width;
    t.h = s->Height;
    if (!backBuffers(t.w, t.h)) return 0;
    s->RenderWidth = t.w;
    s->RenderHeight = t.h;
    t.rw = s->RenderWidth;
    t.rh = s->RenderHeight;
    const UINT mw = (t.rw + 1) / 2, mh = (t.rh + 1) / 2;
    const State inputs = Target;
    if (!colorTarget(t.mirror, Mirror, mw, mh, Hdr, Pixel) ||
        !depthTarget(t.mirrorZ, MirrorZ, mw, mh) ||
        !depthTarget(t.z, MainZ, t.rw, t.rh) ||
        !colorTarget(t.depth, DepthValue, t.rw, t.rh, DXGI_FORMAT_R32_FLOAT, inputs) ||
        !colorTarget(t.velocity, Velocity, t.rw, t.rh, DXGI_FORMAT_R16G16_FLOAT, inputs) ||
        !colorTarget(t.reactive, Reactive, t.rw, t.rh, DXGI_FORMAT_R8_UNORM, inputs) ||
        !colorTarget(t.hdr, Lit, t.rw, t.rh, Hdr, Pixel) ||
        !colorTarget(t.prepared, Prepared, t.rw, t.rh, Hdr, Pixel)) return 0;
    descriptors();
    const auto desc = t.back[0]->GetDesc();
    g.device->GetCopyableFootprints(&desc, 0, 1, 0, &t.footprint, nullptr, nullptr, &t.captureBytes);
    g.ready = true;
    return 1;
}

// Mesh uploads use a temporary staging buffer. Retire the copy
// before returning so these potentially large staging allocations stay bounded.
bool staging(Resource &upload, size_t bytes, void **mapped)
{
    if (!buffer(upload, bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ)) return false;
    D3D12_RANGE none{};
    DX(upload->Map(0, &none, mapped));
    return true;
}

bool uploadGeometry(Geometry &geo, const void *vertices, UINT vb, const uint32_t *indices, UINT ib)
{
    const size_t bytes = size_t(vb) + ib;
    Resource upload;
    void *ptr = nullptr;
    if (!buffer(geo.buffer, bytes, D3D12_HEAP_TYPE_DEFAULT, CopyDest) ||
        !staging(upload, bytes, &ptr)) return false;
    std::memcpy(ptr, vertices, vb);
    std::memcpy(static_cast<uint8_t *>(ptr) + vb, indices, ib);
    upload->Unmap(0, nullptr);
    auto &slot = g.slots[0];
    if (!begin(slot)) return false;
    slot.list->CopyBufferRegion(geo.buffer.Get(), 0, upload.Get(), 0, bytes);
    transition(slot.list.Get(), geo.buffer, CopyDest,
               D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
    if (!execute(slot) || !signal(slot) || !retire(slot)) return false;
    const auto address = geo.buffer->GetGPUVirtualAddress();
    geo.vb = {address, vb, VertexStride};
    geo.ib = {address + vb, ib, DXGI_FORMAT_R32_UINT};
    return true;
}

void *mesh(const void *vertices, uint32_t vertexCount, const uint32_t *indices, uint32_t indexCount)
{
    if (!vertices || !indices || !vertexCount || !indexCount ||
        vertexCount > UINT_MAX / VertexStride || indexCount > UINT_MAX / 4) return nullptr;
    auto *geo = new (std::nothrow) Geometry{};
    if (geo && !uploadGeometry(*geo, vertices, vertexCount * VertexStride, indices, indexCount * 4)) {
        delete geo;
        return nullptr;
    }
    return geo;
}

void freeMesh(void *handle)
{
    if (!handle) return;
    waitFor(g.serial);
    delete static_cast<Geometry *>(handle);
}

size_t aligned(size_t n, size_t alignment)
{
    return (n + alignment - 1) & ~(alignment - 1);
}

void copySlice(List *list, const Resource &image, UINT slice, const Resource &upload,
               D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout)
{
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = image.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = slice;
    src.pResource = upload.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = layout;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
}

int gi(const void *data, uint32_t w, uint32_t h, uint32_t slices)
{
    if (!data || !w || !h || !slices || slices > D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION) return 0;
    Resource image, upload;
    if (!texture(image, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                 CopyDest, slices)) return 0;
    auto desc = image->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    g.device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, nullptr);
    const UINT pitch = layout.Footprint.RowPitch;
    const size_t stride = aligned(size_t(pitch) * h, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    void *ptr = nullptr;
    if (!staging(upload, stride * slices, &ptr)) return 0;
    const uint8_t *src = static_cast<const uint8_t *>(data);
    for (UINT i = 0; i < slices; ++i) {
        auto *dst = static_cast<uint8_t *>(ptr) + stride * i;
        for (UINT y = 0; y < h; ++y) {
            std::memcpy(dst + size_t(y) * pitch, src, w * 4);
            src += w * 4;
        }
    }
    upload->Unmap(0, nullptr);
    auto &slot = g.slots[0];
    if (!begin(slot)) return 0;
    for (UINT i = 0; i < slices; ++i) {
        layout.Offset = stride * i;
        copySlice(slot.list.Get(), image, i, upload, layout);
    }
    transition(slot.list.Get(), image, CopyDest, Pixel);
    if (!execute(slot) || !signal(slot) || !retire(slot)) return 0;
    // The copy fence also covers all prior draws referencing the old array.
    g.gi = image;
    if (g.ready) descriptors();
    return 1;
}

constexpr size_t HudBytes = HudW * HudH * 4;
constexpr size_t Alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;

UINT streamBytes(const dr_batch &batch)
{
    if (batch.Instances) return batch.Instances * InstanceStride;
    return batch.Stream && !batch.Mesh ? batch.Count * VertexStride : 0;
}

bool reserve(FrameSlot &slot, const dr_frame &f)
{
    size_t bytes = f.Hud ? HudBytes : 0;
    bytes += aligned(f.MaterialBytes, Alignment) + aligned(f.LightingBytes, Alignment);
    for (const auto &pass : f.Pass) {
        bytes += aligned(f.SceneBytes, Alignment) * pass.Count;
        for (UINT i = 0; i < pass.Count; ++i)
            bytes += aligned(streamBytes(pass.Draws[i]), Alignment);
    }
    if (slot.capacity >= bytes) return true;
    const size_t capacity = aligned(bytes, 1024 * 1024);
    Resource upload;
    void *ptr = nullptr;
    if (!staging(upload, capacity, &ptr)) return false;
    if (slot.mapped) slot.upload->Unmap(0, nullptr);
    slot.upload = upload;
    slot.mapped = static_cast<uint8_t *>(ptr);
    slot.capacity = capacity;
    return true;
}

struct Recording {
    FrameSlot &slot;
    List *list;
    const dr_frame &frame;
    D3D12_GPU_VIRTUAL_ADDRESS base;
    size_t offset = 0;
    D3D12_GPU_VIRTUAL_ADDRESS material = 0, lighting = 0;

    D3D12_GPU_VIRTUAL_ADDRESS push(const void *data, UINT bytes)
    {
        const auto address = base + offset;
        std::memcpy(slot.mapped + offset, data, bytes);
        offset += aligned(bytes, Alignment);
        return address;
    }

    void bindings()
    {
        ID3D12DescriptorHeap *heaps[] = {g.srv.heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(g.root.Get());
        list->SetGraphicsRootConstantBufferView(1, material);
        list->SetGraphicsRootConstantBufferView(2, lighting);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void setup()
    {
        if (frame.Hud) {
            // HUD comes first so its footprint always starts at offset zero.
            push(frame.Hud, HudBytes);
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
            layout.Footprint = {Bgra, HudW, HudH, 1, HudW * 4};
            transition(list, g.hud, Pixel, CopyDest);
            copySlice(list, g.hud, 0, slot.upload, layout);
            transition(list, g.hud, CopyDest, Pixel);
        }
        material = push(frame.Material, frame.MaterialBytes);
        lighting = push(frame.Lighting, frame.LightingBytes);
        bindings();
    }

    void pass(dr_pass id, Table table)
    {
        const auto &batches = frame.Pass[id];
        list->SetGraphicsRootDescriptorTable(3, g.srv.gpu(table));
        ID3D12PipelineState *current = nullptr;
        const Geometry *last = nullptr;
        const void *scene = nullptr;
        for (UINT i = 0; i < batches.Count; ++i) {
            const dr_batch &b = batches.Draws[i];
            auto *pso = g.pipelines[id][b.Instances != 0].Get();
            if (current != pso) {
                list->SetPipelineState(pso);
                current = pso;
            }
            if (scene != b.Scene) {
                list->SetGraphicsRootConstantBufferView(0, push(b.Scene, frame.SceneBytes));
                scene = b.Scene;
            }
            if (id >= DrPrepare) {
                list->DrawInstanced(3, 1, 0, 0);
                continue;
            }
            const auto *geo = static_cast<const Geometry *>(b.Mesh);
            if (geo && geo != last) {
                list->IASetVertexBuffers(0, 1, &geo->vb);
                list->IASetIndexBuffer(&geo->ib);
            }
            last = geo;
            if (b.Stream) {
                const UINT bytes = streamBytes(b);
                D3D12_VERTEX_BUFFER_VIEW stream{push(b.Stream, bytes), bytes,
                                                b.Instances ? InstanceStride : VertexStride};
                list->IASetVertexBuffers(b.Instances ? 1 : 0, 1, &stream);
            }
            if (geo) list->DrawIndexedInstanced(b.Count, b.Instances ? b.Instances : 1, b.First, 0, 0);
            else list->DrawInstanced(b.Count, 1, 0, 0);
        }
    }

    void viewport(UINT w, UINT h, UINT x = 0, UINT y = 0)
    {
        D3D12_VIEWPORT vp{float(x), float(y), float(w), float(h), 0, 1};
        D3D12_RECT rect{LONG(x), LONG(y), LONG(x + w), LONG(y + h)};
        list->RSSetViewports(1, &vp);
        list->RSSetScissorRects(1, &rect);
    }

    void depthPass(Dsv id, UINT count, Rtv first)
    {
        Handle depth = g.dsv.cpu(id);
        Handle color = g.rtv.cpu(first);
        list->OMSetRenderTargets(count, count ? &color : nullptr, TRUE, &depth);
        if (id != MainRead) list->ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    }

    void renderWorld()
    {
        const Targets &t = g.t;
        viewport(ShadowSize, ShadowSize);
        transition(list, g.shadow, Pixel, DepthWrite);
        depthPass(ShadowZ, 0, Mirror);
        pass(DrShadow, ShadowTable);
        transition(list, g.shadow, DepthWrite, Pixel);

        viewport((t.rw + 1) / 2, (t.rh + 1) / 2);
        transition(list, t.mirror, Pixel, Target);
        depthPass(MirrorZ, 1, Mirror);
        list->ClearRenderTargetView(g.rtv.cpu(Mirror), frame.Sky, 0, nullptr);
        pass(DrMirror, MirrorTable);
        transition(list, t.mirror, Target, Pixel);

        viewport(t.rw, t.rh);
        transition(list, t.z, Pixel, DepthWrite);
        depthPass(MainZ, 3, DepthValue);
        const float one[4] = {1, 1, 1, 1}, zero[4]{};
        list->ClearRenderTargetView(g.rtv.cpu(DepthValue), one, 0, nullptr);
        list->ClearRenderTargetView(g.rtv.cpu(Velocity), zero, 0, nullptr);
        list->ClearRenderTargetView(g.rtv.cpu(Reactive), zero, 0, nullptr);
        pass(DrPrepass, WorldTable);

        transition(list, t.z, DepthWrite, D3D12_RESOURCE_STATE_DEPTH_READ);
        transition(list, t.hdr, Pixel, Target);
        depthPass(MainRead, 1, Lit);
        list->ClearRenderTargetView(g.rtv.cpu(Lit), frame.Sky, 0, nullptr);
        pass(DrOpaque, WorldTable);
        pass(DrGlass, WorldTable);
        pass(DrParticles, WorldTable);
        transition(list, t.z, D3D12_RESOURCE_STATE_DEPTH_READ, Pixel);
        transition(list, t.hdr, Target, Pixel);
    }

    bool postProcess(UINT index)
    {
        const Targets &t = g.t;
        transition(list, t.prepared, Pixel, Target);
        Handle color = g.rtv.cpu(Prepared);
        list->OMSetRenderTargets(1, &color, TRUE, nullptr);
        pass(DrPrepare, PrepareTable);
        transition(list, t.prepared, Target, Pixel);

        transition(list, t.back[index], Present, Target);
        color = g.rtv.cpu(Back + index);
        list->OMSetRenderTargets(1, &color, TRUE, nullptr);
        viewport(t.w, t.h);
        pass(DrFinish, FinishTable);
        if (frame.Pass[DrOverlay].Count) {
            viewport(frame.Ui[2], frame.Ui[3], frame.Ui[0], frame.Ui[1]);
            pass(DrOverlay, FinishTable);
        }
        return true;
    }
};

void finishBuffer(List *list, const Resource &back, bool capture)
{
    if (!capture) {
        transition(list, back, Target, Present);
        return;
    }
    transition(list, back, Target, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = g.t.capture.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = g.t.footprint;
    src.pResource = back.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    transition(list, back, D3D12_RESOURCE_STATE_COPY_SOURCE, Present);
}

bool readCapture(uint8_t *dst)
{
    const Targets &t = g.t;
    D3D12_RANGE read{0, static_cast<SIZE_T>(t.captureBytes)}, none{};
    void *ptr = nullptr;
    DX(t.capture->Map(0, &read, &ptr));
    auto *src = static_cast<const uint8_t *>(ptr) + t.footprint.Offset;
    for (UINT y = 0; y < t.h; ++y) {
        std::memcpy(dst, src + size_t(y) * t.footprint.Footprint.RowPitch, t.w * 4);
        dst += t.w * 4;
    }
    t.capture->Unmap(0, &none);
    return true;
}

int draw(const dr_frame *frame)
{
    if (!g.ready || !frame) return 0;
    const UINT index = g.chain ? g.chain->GetCurrentBackBufferIndex() : 0;
    const UINT query = 2 * g.next;
    FrameSlot &slot = g.slots[g.next];
    if (frame->Capture && !g.t.capture &&
        !buffer(g.t.capture, g.t.captureBytes, D3D12_HEAP_TYPE_READBACK, CopyDest)) return 0;
    if (!begin(slot)) return 0;
    List *list = slot.list.Get();
    if (!reserve(slot, *frame)) {
        list->Close();
        return 0;
    }
    if (frame->GpuMs) list->EndQuery(g.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    Recording r{slot, list, *frame, slot.upload->GetGPUVirtualAddress()};
    r.setup();
    r.renderWorld();
    if (!r.postProcess(index)) {
        list->Close();
        g.ready = false;
        return 0;
    }
    if (frame->GpuMs) {
        list->EndQuery(g.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
        list->ResolveQueryData(g.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query, 2,
                               slot.timestamps.Get(), 0);
    }
    finishBuffer(list, g.t.back[index], frame->Capture != nullptr);
    if (!execute(slot)) {
        g.ready = false;
        return 0;
    }
    HRESULT hr = S_OK;
    if (g.chain) hr = g.chain->Present(g.vsync, g.chainFlags ? DXGI_PRESENT_ALLOW_TEARING : 0);
    // Fence even if presentation failed. Draw data may still be in use.
    if (!signal(slot)) {
        g.ready = false;
        return 0;
    }
    slot.gpuMs = frame->GpuMs;
    g.next = (g.next + 1) % Frames;
    if (!check(hr, "Present", __LINE__)) return 0;
    if (frame->Capture) return retire(slot) && readCapture(frame->Capture);
    return 1;
}
} // namespace

extern "C" const dr_backend *DrDx12Backend(void)
{
    static const dr_backend backend = {
        start, stop, drain, resize, mesh, freeMesh, gi, draw
    };
    return &backend;
}
