#include "../gfx.h"

#include <malloc.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../platform.h"
#include "common/embedded_shaders.h"

namespace gfx {

constexpr int DISPLAY_W = 960;
constexpr int DISPLAY_H = 544;
constexpr int DISPLAY_STRIDE = 960;
constexpr int MAX_VTX = 4096;
constexpr size_t RING_BYTES = 8u << 20;
constexpr size_t EXTRA_BLOCK = 32u << 20;
constexpr uint32_t POOL_UNIT = 256;
constexpr uint8_t MASK_ALL = SCE_GXM_COLOR_MASK_ALL;
constexpr Blend COPY{F_ONE, F_ZERO};

static_assert((SCREEN_W & 63) == 0, "screen rows must be contiguous");

struct Texture {
    int w = 0;
    int h = 0;
    int gpu_stride = 0;
    Format fmt = Format::RGBA8888;
    void* gpu = nullptr;
    void* pal = nullptr;
    size_t bytes = 0;
    bool target = false;
    bool dirty = false;
    SceGxmRenderTarget* rt = nullptr;
    SceGxmColorSurface color;
    SceGxmTexture gxm;
};

struct Vtx {
    float x, y, u, v;
    uint32_t color;
};

struct Pool {
    uint8_t* base = nullptr;
    uint32_t size = 0;
    uint32_t free_bytes = 0;
    std::map<uint32_t, uint32_t> free_blocks;
    std::unordered_map<uint32_t, uint32_t> used_blocks;
};

static std::vector<Pool*> g_pools;
static SceUID g_pool_lock = -1;

static uint8_t* map_block(SceKernelMemBlockType type, size_t size, size_t unit) {
    size = (size + unit - 1) / unit * unit;
    SceUID id = sceKernelAllocMemBlock("gpu", type, size, nullptr);
    if (id < 0) return nullptr;
    void* base = nullptr;
    sceKernelGetMemBlockBase(id, &base);
    if (sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_RW) < 0) {
        sceKernelFreeMemBlock(id);
        return nullptr;
    }
    return (uint8_t*)base;
}

static Pool* pool_add(SceKernelMemBlockType type, size_t size, size_t unit) {
    uint8_t* base = map_block(type, size, unit);
    if (!base) return nullptr;
    Pool* p = new Pool();
    p->base = base;
    p->size = (uint32_t)((size + unit - 1) / unit * unit);
    p->free_bytes = p->size;
    p->free_blocks[0] = p->size;
    g_pools.push_back(p);
    return p;
}

static void* pool_take(Pool* p, uint32_t need) {
    auto best = p->free_blocks.end();
    for (auto it = p->free_blocks.begin(); it != p->free_blocks.end(); ++it) {
        if (it->second >= need && (best == p->free_blocks.end() || it->second < best->second)) {
            best = it;
            if (it->second == need) break;
        }
    }
    if (best == p->free_blocks.end()) return nullptr;
    uint32_t at = best->first, len = best->second;
    p->free_blocks.erase(best);
    if (len > need) p->free_blocks[at + need] = len - need;
    p->used_blocks[at] = need;
    p->free_bytes -= need;
    return p->base + at;
}

static void pool_give(Pool* p, uint32_t at) {
    auto u = p->used_blocks.find(at);
    if (u == p->used_blocks.end()) return;
    uint32_t len = u->second;
    p->used_blocks.erase(u);
    p->free_bytes += len;
    auto next = p->free_blocks.lower_bound(at);
    if (next != p->free_blocks.end() && next->first == at + len) {
        len += next->second;
        next = p->free_blocks.erase(next);
    }
    if (next != p->free_blocks.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == at) {
            prev->second += len;
            return;
        }
    }
    p->free_blocks[at] = len;
}

static void* gpu_take(size_t bytes) {
    uint32_t need = (uint32_t)((bytes + POOL_UNIT - 1) / POOL_UNIT * POOL_UNIT);
    if (need == 0) need = POOL_UNIT;
    sceKernelWaitSema(g_pool_lock, 1, nullptr);
    void* out = nullptr;
    for (Pool* p : g_pools) {
        if ((out = pool_take(p, need))) break;
    }
    if (!out) {
        Pool* p = pool_add(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, std::max<size_t>(EXTRA_BLOCK, need), 4096);
        if (p) out = pool_take(p, need);
    }
    sceKernelSignalSema(g_pool_lock, 1);
    return out;
}

static void gpu_free(void* ptr) {
    if (!ptr) return;
    sceKernelWaitSema(g_pool_lock, 1, nullptr);
    for (Pool* p : g_pools) {
        if ((uint8_t*)ptr >= p->base && (uint8_t*)ptr < p->base + p->size) {
            pool_give(p, (uint32_t)((uint8_t*)ptr - p->base));
            break;
        }
    }
    sceKernelSignalSema(g_pool_lock, 1);
}

void* alloc(size_t bytes) { return memalign(64, bytes ? bytes : 16); }

void release(void* p) { std::free(p); }

static void* uncached_block(size_t size) {
    size = (size + 4095) & ~(size_t)4095;
    SceUID id = sceKernelAllocMemBlock("gxm", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    if (id < 0) return nullptr;
    void* base = nullptr;
    sceKernelGetMemBlockBase(id, &base);
    return base;
}

static void* mapped_block(size_t size, SceGxmMemoryAttribFlags attr) {
    void* base = uncached_block(size);
    if (base && sceGxmMapMemory(base, (size + 4095) & ~(size_t)4095, attr) < 0) return nullptr;
    return base;
}

static void* usse_block(size_t size, bool vertex, unsigned int* offset) {
    void* base = uncached_block(size);
    if (!base) return nullptr;
    size = (size + 4095) & ~(size_t)4095;
    int r = vertex ? sceGxmMapVertexUsseMemory(base, size, offset) : sceGxmMapFragmentUsseMemory(base, size, offset);
    return r < 0 ? nullptr : base;
}

enum Program { PROG_COLOR, PROG_TEXTURE, PROG_PRESENT, PROG_COUNT };

static const char* const FRAGMENT_NAMES[PROG_COUNT] = {"color_f", "texture_f", "present_f"};

struct FragmentShader {
    SceGxmShaderPatcherId id;
    const SceGxmProgram* program = nullptr;
    const SceGxmProgramParameter* texture = nullptr;
    const SceGxmProgramParameter* size = nullptr;
    const SceGxmProgramParameter* scale = nullptr;
};

static SceGxmContext* g_ctx = nullptr;
static SceGxmShaderPatcher* g_patcher = nullptr;
static SceGxmShaderPatcherId g_vertex_id;
static const SceGxmProgram* g_vertex_program = nullptr;
static const SceGxmProgramParameter* g_transform = nullptr;
static SceGxmVertexProgram* g_vertex = nullptr;
static FragmentShader g_frag[PROG_COUNT];
static std::unordered_map<uint32_t, SceGxmFragmentProgram*> g_frag_cache;
static std::map<uint32_t, SceGxmRenderTarget*> g_render_targets;
static uint16_t* g_quad_indices = nullptr;
static uint16_t* g_seq_indices = nullptr;
static uint8_t* g_ring = nullptr;
static size_t g_ring_used = 0;

struct DisplayBuffer {
    void* mem = nullptr;
    SceGxmColorSurface color;
    SceGxmSyncObject* sync = nullptr;
};

struct DisplayData {
    void* address;
};

static Texture g_screen;
static SceGxmRenderTarget* g_display_rt = nullptr;
static DisplayBuffer g_display[2];
static int g_front = 0;
static int g_back = 1;

static Vtx g_batch[MAX_VTX];
static int g_count = 0;
static bool g_quads = true;
static Texture* g_tex = nullptr;
static Blend g_blend = NORMAL;
static bool g_smooth = false;

static Texture* g_cur = &g_screen;
static bool g_in_scene = false;
static uint8_t g_mask = MASK_ALL;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static std::vector<Texture*> g_garbage;
static std::vector<Texture*> g_dirty;

static void display_callback(const void* data) {
    const DisplayData* d = (const DisplayData*)data;
    SceDisplayFrameBuf fb{};
    fb.size = sizeof(fb);
    fb.base = d->address;
    fb.pitch = DISPLAY_STRIDE;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = DISPLAY_W;
    fb.height = DISPLAY_H;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}

static void* patcher_host_alloc(void*, unsigned int size) { return std::malloc(size); }
static void patcher_host_free(void*, void* mem) { std::free(mem); }

static bool register_program(const char* name, SceGxmShaderPatcherId* id, const SceGxmProgram** program) {
    const EmbeddedShader* s = embedded_shader(name);
    if (!s || sceGxmProgramCheck((const SceGxmProgram*)s->data) < 0) {
        plat::log("gfx: shader %s missing or invalid", name);
        return false;
    }
    if (sceGxmShaderPatcherRegisterProgram(g_patcher, (const SceGxmProgram*)s->data, id) < 0) return false;
    *program = (const SceGxmProgram*)s->data;
    return true;
}

static bool setup_programs() {
    if (!register_program("sprite_v", &g_vertex_id, &g_vertex_program)) return false;
    const SceGxmProgramParameter* pos = sceGxmProgramFindParameterByName(g_vertex_program, "aPosition");
    const SceGxmProgramParameter* uv = sceGxmProgramFindParameterByName(g_vertex_program, "aTexcoord");
    const SceGxmProgramParameter* col = sceGxmProgramFindParameterByName(g_vertex_program, "aColor");
    g_transform = sceGxmProgramFindParameterByName(g_vertex_program, "uTransform");
    if (!pos || !uv || !col || !g_transform) return false;
    SceGxmVertexAttribute attrs[3];
    attrs[0].streamIndex = 0;
    attrs[0].offset = 0;
    attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[0].componentCount = 2;
    attrs[0].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(pos);
    attrs[1].streamIndex = 0;
    attrs[1].offset = 8;
    attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[1].componentCount = 2;
    attrs[1].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(uv);
    attrs[2].streamIndex = 0;
    attrs[2].offset = 16;
    attrs[2].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
    attrs[2].componentCount = 4;
    attrs[2].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(col);
    SceGxmVertexStream stream;
    stream.stride = sizeof(Vtx);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    if (sceGxmShaderPatcherCreateVertexProgram(g_patcher, g_vertex_id, attrs, 3, &stream, 1, &g_vertex) < 0) return false;
    for (int p = 0; p < PROG_COUNT; p++) {
        FragmentShader& f = g_frag[p];
        if (!register_program(FRAGMENT_NAMES[p], &f.id, &f.program)) return false;
        f.texture = sceGxmProgramFindParameterByName(f.program, "uTexture");
        f.size = sceGxmProgramFindParameterByName(f.program, "uSize");
        f.scale = sceGxmProgramFindParameterByName(f.program, "uScale");
    }
    return true;
}

static SceGxmBlendFactor blend_factor(uint8_t f) {
    switch (f) {
        case F_ZERO: return SCE_GXM_BLEND_FACTOR_ZERO;
        case F_ONE: return SCE_GXM_BLEND_FACTOR_ONE;
        case F_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_SRC_COLOR;
        case F_INV_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case F_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case F_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
        case F_INV_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case F_DST_COLOR: return SCE_GXM_BLEND_FACTOR_DST_COLOR;
        case F_INV_DST_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case F_SRC_ALPHA_SAT: return SCE_GXM_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    }
    return SCE_GXM_BLEND_FACTOR_ONE;
}

static SceGxmBlendInfo blend_info(Blend b, uint8_t mask) {
    SceGxmBlendInfo i{};
    i.colorMask = (SceGxmColorMask)mask;
    i.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    i.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    i.colorSrc = blend_factor(b.src);
    i.colorDst = blend_factor(b.dst);
    i.alphaSrc = blend_factor(b.src);
    i.alphaDst = blend_factor(b.dst);
    return i;
}

static SceGxmFragmentProgram* fragment(Program p, Blend b, uint8_t mask) {
    uint32_t key = (uint32_t)p | ((uint32_t)b.src << 4) | ((uint32_t)b.dst << 8) | ((uint32_t)mask << 12);
    auto it = g_frag_cache.find(key);
    if (it != g_frag_cache.end()) return it->second;
    SceGxmBlendInfo info = blend_info(b, mask);
    SceGxmFragmentProgram* fp = nullptr;
    if (sceGxmShaderPatcherCreateFragmentProgram(g_patcher, g_frag[p].id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &info,
                                                 g_vertex_program, &fp) < 0) {
        plat::log("gfx: fragment program %u failed", (unsigned)key);
        fp = nullptr;
    }
    g_frag_cache[key] = fp;
    return fp;
}

static void scene_state(int w, int h) {
    sceGxmSetViewport(g_ctx, w * 0.5f, w * 0.5f, h * 0.5f, -h * 0.5f, 0.5f, 0.5f);
    sceGxmSetCullMode(g_ctx, SCE_GXM_CULL_NONE);
    sceGxmSetTwoSidedEnable(g_ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetFrontDepthFunc(g_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetVertexProgram(g_ctx, g_vertex);
}

static void begin_scene() {
    sceGxmBeginScene(g_ctx, 0, g_cur->rt, nullptr, nullptr, nullptr, &g_cur->color, nullptr);
    g_in_scene = true;
    scene_state(g_cur->w, g_cur->h);
}

static void flush();

static void end_scene() {
    if (!g_in_scene) return;
    flush();
    sceGxmEndScene(g_ctx, nullptr, nullptr);
    g_in_scene = false;
}

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        if (g_tex == t) g_tex = nullptr;
        gpu_free(t->gpu);
        gpu_free(t->pal);
        delete t;
    }
    g_garbage.clear();
}

static void touch(Texture* t) {
    if (t->dirty) return;
    t->dirty = true;
    g_dirty.push_back(t);
}

static void wait_gpu() {
    end_scene();
    sceGxmFinish(g_ctx);
    for (Texture* t : g_dirty) t->dirty = false;
    g_dirty.clear();
    collect_garbage();
}

static void* gpu_alloc(size_t bytes) {
    void* p = gpu_take(bytes);
    if (p || g_garbage.empty() || !g_ctx) return p;
    wait_gpu();
    return gpu_take(bytes);
}

static void* ring_alloc(size_t bytes, size_t align) {
    size_t at = (g_ring_used + align - 1) / align * align;
    if (at + bytes > RING_BYTES) {
        bool was = g_in_scene;
        if (was) {
            sceGxmEndScene(g_ctx, nullptr, nullptr);
            g_in_scene = false;
        }
        sceGxmFinish(g_ctx);
        g_ring_used = 0;
        at = 0;
        if (was) begin_scene();
    }
    g_ring_used = at + bytes;
    return g_ring + at;
}

static int bpp_of(Format f) {
    switch (f) {
        case Format::RGBA8888: return 4;
        case Format::T8: return 1;
        default: return 2;
    }
}

static SceGxmTextureFormat gxm_format(Format f) {
    switch (f) {
        case Format::RGBA8888: return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
        case Format::RGBA4444: return SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ABGR;
        case Format::RGB565: return SCE_GXM_TEXTURE_FORMAT_U5U6U5_BGR;
        case Format::RGBA5551: return SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR;
        case Format::T8: return SCE_GXM_TEXTURE_FORMAT_P8_ABGR;
        case Format::T16: break;
    }
    return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
}

static bool pow2(int n) { return n >= 8 && (n & (n - 1)) == 0; }

static void init_gxm_texture(Texture* t) {
    SceGxmTextureFormat f = gxm_format(t->fmt);
    if (pow2(t->w) && pow2(t->h) && t->gpu_stride == t->w) sceGxmTextureInitLinear(&t->gxm, t->gpu, f, (unsigned)t->w, (unsigned)t->h, 0);
    else sceGxmTextureInitLinearStrided(&t->gxm, t->gpu, f, (unsigned)t->w, (unsigned)t->h, (unsigned)(t->gpu_stride * bpp_of(t->fmt)));
    if (t->pal) sceGxmTextureSetPalette(&t->gxm, t->pal);
}

static Texture* new_texture(int w, int h, int gpu_stride, Format fmt, bool palette) {
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    t->gpu_stride = gpu_stride;
    t->fmt = fmt;
    size_t gpu_bytes = (size_t)gpu_stride * bpp_of(fmt) * h;
    t->gpu = gpu_alloc(gpu_bytes);
    if (palette) t->pal = gpu_alloc(1024);
    if (!t->gpu || (palette && !t->pal)) {
        plat::log("gfx: out of texture memory for %dx%d", w, h);
        gpu_free(t->gpu);
        gpu_free(t->pal);
        delete t;
        return nullptr;
    }
    t->bytes = gpu_bytes + (palette ? 1024 : 0);
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    Texture* t = new_texture(w, h, stride, fmt, palette != nullptr);
    if (t) {
        size_t bw = (size_t)stride * bpp_of(fmt);
        std::memcpy(t->gpu, pixels, bw * std::min(h, rows));
        if (palette) std::memcpy(t->pal, palette, 1024);
        init_gxm_texture(t);
    }
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    int tw = std::max(1, w), th = std::max(1, h);
    Texture* t = new_texture(tw, th, (tw + 3) & ~3, Format::RGBA8888, false);
    if (!t) return nullptr;
    uint32_t* dst = (uint32_t*)t->gpu;
    std::memset(dst, 0, t->bytes);
    for (int y = 0; y < h; y++) std::memcpy(dst + (size_t)y * t->gpu_stride, px + (size_t)y * w, (size_t)w * 4);
    init_gxm_texture(t);
    return t;
}

static SceGxmRenderTarget* render_target(int w, int h) {
    uint32_t key = ((uint32_t)w << 16) | (uint32_t)h;
    auto it = g_render_targets.find(key);
    if (it != g_render_targets.end()) return it->second;
    SceGxmRenderTargetParams p{};
    p.flags = 0;
    p.width = (uint16_t)w;
    p.height = (uint16_t)h;
    p.scenesPerFrame = 8;
    p.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    p.multisampleLocations = 0;
    p.driverMemBlock = -1;
    SceGxmRenderTarget* rt = nullptr;
    if (sceGxmCreateRenderTarget(&p, &rt) < 0) return nullptr;
    g_render_targets[key] = rt;
    return rt;
}

static bool setup_target(Texture* t, int w, int h, uint32_t fill) {
    t->w = w;
    t->h = h;
    t->gpu_stride = (w + 63) & ~63;
    t->fmt = Format::RGBA8888;
    t->target = true;
    t->bytes = (size_t)t->gpu_stride * h * 4;
    t->rt = render_target(w, h);
    t->gpu = gpu_alloc(t->bytes);
    if (!t->rt || !t->gpu) {
        plat::log("gfx: out of target memory for %dx%d", w, h);
        gpu_free(t->gpu);
        t->gpu = nullptr;
        return false;
    }
    uint32_t* px = (uint32_t*)t->gpu;
    std::fill(px, px + t->bytes / 4, fill);
    sceGxmColorSurfaceInit(&t->color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                           SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, (unsigned)w, (unsigned)h, (unsigned)t->gpu_stride, t->gpu);
    sceGxmTextureInitLinearStrided(&t->gxm, t->gpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, (unsigned)w, (unsigned)h, (unsigned)(t->gpu_stride * 4));
    return true;
}

Texture* target_create(int w, int h) {
    Texture* t = new Texture();
    if (!setup_target(t, std::max(1, w), std::max(1, h), 0)) {
        delete t;
        return nullptr;
    }
    return t;
}

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_cur == t) set_target(nullptr);
    if (g_tex == t) flush();
    g_garbage.push_back(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

void init() {
    g_pool_lock = sceKernelCreateSema("gpupool", 0, 1, 1, nullptr);
    for (size_t mb = 112; mb >= 32; mb -= 16) {
        if (pool_add(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, mb << 20, 256 * 1024)) break;
    }
    SceGxmInitializeParams ip{};
    ip.flags = 0;
    ip.displayQueueMaxPendingCount = 2;
    ip.displayQueueCallback = display_callback;
    ip.displayQueueCallbackDataSize = sizeof(DisplayData);
    ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    if (sceGxmInitialize(&ip) < 0) {
        plat::log("gfx: sceGxmInitialize failed");
        return;
    }
    SceGxmContextParams cp{};
    cp.hostMem = std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    cp.vdmRingBufferMem = mapped_block(SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cp.vertexRingBufferMem = mapped_block(SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.vertexRingBufferMemSize = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cp.fragmentRingBufferMem = mapped_block(SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.fragmentRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    unsigned int usse_offset = 0;
    cp.fragmentUsseRingBufferMem = usse_block(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, false, &usse_offset);
    cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cp.fragmentUsseRingBufferOffset = usse_offset;
    SceGxmContext* ctx = nullptr;
    if (sceGxmCreateContext(&cp, &ctx) < 0) {
        plat::log("gfx: sceGxmCreateContext failed");
        return;
    }
    const size_t patcher_bytes = 64 * 1024, usse_bytes = 64 * 1024;
    SceGxmShaderPatcherParams pp{};
    pp.hostAllocCallback = patcher_host_alloc;
    pp.hostFreeCallback = patcher_host_free;
    pp.bufferMem = mapped_block(patcher_bytes, SCE_GXM_MEMORY_ATTRIB_READ);
    pp.bufferMemSize = patcher_bytes;
    pp.vertexUsseMem = usse_block(usse_bytes, true, &pp.vertexUsseOffset);
    pp.vertexUsseMemSize = usse_bytes;
    pp.fragmentUsseMem = usse_block(usse_bytes, false, &pp.fragmentUsseOffset);
    pp.fragmentUsseMemSize = usse_bytes;
    if (sceGxmShaderPatcherCreate(&pp, &g_patcher) < 0 || !setup_programs()) {
        plat::log("gfx: shader setup failed");
        return;
    }
    g_ring = (uint8_t*)mapped_block(RING_BYTES, SCE_GXM_MEMORY_ATTRIB_READ);
    g_quad_indices = (uint16_t*)mapped_block(MAX_VTX / 4 * 6 * 2, SCE_GXM_MEMORY_ATTRIB_READ);
    g_seq_indices = (uint16_t*)mapped_block(MAX_VTX * 2, SCE_GXM_MEMORY_ATTRIB_READ);
    for (int q = 0; q < MAX_VTX / 4; q++) {
        uint16_t b = (uint16_t)(q * 4);
        uint16_t* d = g_quad_indices + q * 6;
        d[0] = b;
        d[1] = (uint16_t)(b + 1);
        d[2] = (uint16_t)(b + 2);
        d[3] = (uint16_t)(b + 1);
        d[4] = (uint16_t)(b + 3);
        d[5] = (uint16_t)(b + 2);
    }
    for (int i = 0; i < MAX_VTX; i++) g_seq_indices[i] = (uint16_t)i;
    if (!setup_target(&g_screen, SCREEN_W, SCREEN_H, 0xFF000000u)) return;
    g_display_rt = render_target(DISPLAY_W, DISPLAY_H);
    for (auto& d : g_display) {
        size_t bytes = (size_t)DISPLAY_STRIDE * DISPLAY_H * 4;
        d.mem = gpu_alloc(bytes);
        if (d.mem) {
            uint32_t* px = (uint32_t*)d.mem;
            std::fill(px, px + bytes / 4, 0xFF000000u);
        }
        sceGxmColorSurfaceInit(&d.color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, DISPLAY_W, DISPLAY_H, DISPLAY_STRIDE, d.mem);
        sceGxmSyncObjectCreate(&d.sync);
    }
    DisplayData first{g_display[g_front].mem};
    display_callback(&first);
    g_cur = &g_screen;
    g_ctx = ctx;
    reset_scissor();
}

static void draw_now(Program prog, Texture* tex, Blend blend, bool smooth, uint8_t mask, const Vtx* v, int n, bool quads, const float* uniforms) {
    if (n <= 0) return;
    SceGxmFragmentProgram* fp = fragment(prog, blend, mask);
    if (!fp) return;
    sceGxmSetVertexProgram(g_ctx, g_vertex);
    sceGxmSetFragmentProgram(g_ctx, fp);
    float w = g_in_scene ? (float)g_cur->w : (float)DISPLAY_W, h = g_in_scene ? (float)g_cur->h : (float)DISPLAY_H;
    void* vub = nullptr;
    sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &vub);
    const float xf[4] = {2.0f / w, -2.0f / h, -1.0f, 1.0f};
    sceGxmSetUniformDataF(vub, g_transform, 0, 4, xf);
    const FragmentShader& fs = g_frag[prog];
    if (uniforms && (fs.size || fs.scale)) {
        void* fub = nullptr;
        sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &fub);
        if (fs.size) sceGxmSetUniformDataF(fub, fs.size, 0, 4, uniforms);
        if (fs.scale) sceGxmSetUniformDataF(fub, fs.scale, 0, 1, uniforms + 4);
    }
    if (tex && fs.texture) {
        SceGxmTexture t = tex->gxm;
        SceGxmTextureFilter f = smooth ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
        sceGxmTextureSetMagFilter(&t, f);
        if (sceGxmTextureGetType(&t) != SCE_GXM_TEXTURE_LINEAR_STRIDED) sceGxmTextureSetMinFilter(&t, f);
        sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmSetFragmentTexture(g_ctx, sceGxmProgramParameterGetResourceIndex(fs.texture), &t);
    }
    void* mem = ring_alloc((size_t)n * sizeof(Vtx), 16);
    std::memcpy(mem, v, (size_t)n * sizeof(Vtx));
    sceGxmSetVertexStream(g_ctx, 0, mem);
    if (quads) sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_quad_indices, (unsigned)(n / 4 * 6));
    else sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_seq_indices, (unsigned)n);
}

static void flush() {
    if (!g_count) return;
    int n = g_count;
    g_count = 0;
    if (!g_in_scene) return;
    draw_now(g_tex ? PROG_TEXTURE : PROG_COLOR, g_tex, g_blend, g_smooth, g_mask, g_batch, n, g_quads, nullptr);
    touch(g_cur);
}

static void open_scene() {
    if (!g_in_scene) begin_scene();
}

static void prepare(Texture* tex, Blend blend, bool smooth, bool quads, int verts) {
    if (g_count && (g_tex != tex || g_blend != blend || g_smooth != smooth || g_quads != quads || g_count + verts > MAX_VTX)) flush();
    open_scene();
    g_tex = tex;
    g_blend = blend;
    g_smooth = smooth;
    g_quads = quads;
}

static bool scissor_full() { return g_sx0 <= 0 && g_sy0 <= 0 && g_sx1 >= g_cur->w && g_sy1 >= g_cur->h; }

static bool scissor_empty() { return g_sx1 <= g_sx0 || g_sy1 <= g_sy0; }

static bool clip_rect(float& x0, float& y0, float& x1, float& y1, float& u0, float& v0, float& u1, float& v1) {
    if (scissor_empty()) return false;
    if (scissor_full()) return x1 > x0 && y1 > y0;
    float cx0 = std::max(x0, (float)g_sx0), cy0 = std::max(y0, (float)g_sy0);
    float cx1 = std::min(x1, (float)g_sx1), cy1 = std::min(y1, (float)g_sy1);
    if (cx1 <= cx0 || cy1 <= cy0) return false;
    float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (y1 - y0);
    float nu0 = u0 + (cx0 - x0) * du, nu1 = u0 + (cx1 - x0) * du;
    float nv0 = v0 + (cy0 - y0) * dv, nv1 = v0 + (cy1 - y0) * dv;
    x0 = cx0;
    y0 = cy0;
    x1 = cx1;
    y1 = cy1;
    u0 = nu0;
    u1 = nu1;
    v0 = nv0;
    v1 = nv1;
    return true;
}

static void push_rect(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t color) {
    Vtx* v = &g_batch[g_count];
    v[0] = {x0, y0, u0, v0, color};
    v[1] = {x1, y0, u1, v0, color};
    v[2] = {x0, y1, u0, v1, color};
    v[3] = {x1, y1, u1, v1, color};
    g_count += 4;
}

static Vtx lerp_vtx(const Vtx& a, const Vtx& b, float t) {
    Vtx o;
    o.x = a.x + (b.x - a.x) * t;
    o.y = a.y + (b.y - a.y) * t;
    o.u = a.u + (b.u - a.u) * t;
    o.v = a.v + (b.v - a.v) * t;
    uint32_t c = 0;
    for (int s = 0; s < 32; s += 8) {
        float ca = (float)((a.color >> s) & 255), cb = (float)((b.color >> s) & 255);
        int k = (int)std::lround(ca + (cb - ca) * t);
        c |= (uint32_t)std::clamp(k, 0, 255) << s;
    }
    o.color = c;
    return o;
}

static int clip_edge(const Vtx* in, int n, Vtx* out, int axis, float limit, bool keep_greater) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const Vtx& a = in[i];
        const Vtx& b = in[(i + 1) % n];
        float da = (axis == 0 ? a.x : a.y) - limit, db = (axis == 0 ? b.x : b.y) - limit;
        if (!keep_greater) {
            da = -da;
            db = -db;
        }
        bool ia = da >= 0, ib = db >= 0;
        if (ia) out[m++] = a;
        if (ia != ib) out[m++] = lerp_vtx(a, b, da / (da - db));
    }
    return m;
}

static void push_triangle(const Vtx& a, const Vtx& b, const Vtx& c) {
    if (scissor_full()) {
        if (g_count + 3 > MAX_VTX) flush();
        g_batch[g_count++] = a;
        g_batch[g_count++] = b;
        g_batch[g_count++] = c;
        return;
    }
    if (scissor_empty()) return;
    Vtx p0[9] = {a, b, c}, p1[9];
    int n = clip_edge(p0, 3, p1, 0, (float)g_sx0, true);
    n = clip_edge(p1, n, p0, 0, (float)g_sx1, false);
    n = clip_edge(p0, n, p1, 1, (float)g_sy0, true);
    n = clip_edge(p1, n, p0, 1, (float)g_sy1, false);
    for (int i = 1; i + 1 < n; i++) {
        if (g_count + 3 > MAX_VTX) flush();
        g_batch[g_count++] = p0[0];
        g_batch[g_count++] = p0[i];
        g_batch[g_count++] = p0[i + 1];
    }
}

static inline float nu(const Texture* t, float u) { return t ? u / (float)t->w : 0.0f; }
static inline float nv(const Texture* t, float v) { return t ? v / (float)t->h : 0.0f; }

static void present_frame() {
    if (g_ring_used + 4096 > RING_BYTES) {
        sceGxmFinish(g_ctx);
        g_ring_used = 0;
    }
    DisplayBuffer& d = g_display[g_back];
    sceGxmBeginScene(g_ctx, 0, g_display_rt, nullptr, nullptr, d.sync, &d.color, nullptr);
    scene_state(DISPLAY_W, DISPLAY_H);
    float scale = (float)DISPLAY_H / SCREEN_H;
    float w = SCREEN_W * scale, x0 = (DISPLAY_W - w) * 0.5f;
    Vtx bg[4] = {{0, 0, 0, 0, 0xFF000000u}, {DISPLAY_W, 0, 0, 0, 0xFF000000u}, {0, DISPLAY_H, 0, 0, 0xFF000000u}, {DISPLAY_W, DISPLAY_H, 0, 0, 0xFF000000u}};
    draw_now(PROG_COLOR, nullptr, COPY, false, MASK_ALL, bg, 4, true, nullptr);
    Vtx q[4] = {{x0, 0, 0, 0, 0xFFFFFFFFu}, {x0 + w, 0, 1, 0, 0xFFFFFFFFu}, {x0, DISPLAY_H, 0, 1, 0xFFFFFFFFu}, {x0 + w, DISPLAY_H, 1, 1, 0xFFFFFFFFu}};
    const float u[5] = {(float)SCREEN_W, (float)SCREEN_H, 1.0f / SCREEN_W, 1.0f / SCREEN_H, scale};
    draw_now(PROG_PRESENT, &g_screen, COPY, true, MASK_ALL, q, 4, true, u);
    sceGxmEndScene(g_ctx, nullptr, nullptr);
    sceGxmPadHeartbeat(&d.color, d.sync);
    DisplayData data{d.mem};
    sceGxmDisplayQueueAddEntry(g_display[g_front].sync, d.sync, &data);
    g_front = g_back;
    g_back ^= 1;
}

void shutdown() {
    if (!g_ctx) return;
    end_scene();
    sceGxmDisplayQueueFinish();
    wait_gpu();
}

void begin_frame() {
    if (!g_ctx) return;
    wait_gpu();
    g_ring_used = 0;
    g_count = 0;
    g_tex = nullptr;
    g_cur = &g_screen;
    reset_scissor();
    clear(0xFF000000u);
}

void end_frame() {
    if (!g_ctx) return;
    end_scene();
    present_frame();
}

static void settle(Texture* t) {
    if (g_cur == t) flush();
    if (t->dirty) wait_gpu();
}

const uint32_t* framebuffer() {
    if (!g_ctx) return nullptr;
    settle(&g_screen);
    return (const uint32_t*)g_screen.gpu;
}

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    Texture* t = target ? target : &g_screen;
    if (!g_ctx || !t->gpu || t->fmt != Format::RGBA8888) return false;
    settle(t);
    const uint32_t* px = (const uint32_t*)t->gpu;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) ? px[(size_t)sy * t->gpu_stride + sx] : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    Texture* to = t ? t : &g_screen;
    if (to != g_cur) {
        end_scene();
        g_cur = to;
    }
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    if (!g_ctx || scissor_empty()) return;
    flush();
    open_scene();
    float x0 = (float)g_sx0, y0 = (float)g_sy0, x1 = (float)g_sx1, y1 = (float)g_sy1;
    Vtx q[4] = {{x0, y0, 0, 0, color}, {x1, y0, 0, 0, color}, {x0, y1, 0, 0, color}, {x1, y1, 0, 0, color}};
    draw_now(PROG_COLOR, nullptr, COPY, false, MASK_ALL, q, 4, true, nullptr);
    touch(g_cur);
}

void set_scissor(int x, int y, int w, int h) {
    flush();
    g_sx0 = std::clamp(x, 0, g_cur->w);
    g_sy0 = std::clamp(y, 0, g_cur->h);
    g_sx1 = std::clamp(x + w, g_sx0, g_cur->w);
    g_sy1 = std::clamp(y + h, g_sy0, g_cur->h);
}

void reset_scissor() {
    flush();
    g_sx0 = 0;
    g_sy0 = 0;
    g_sx1 = g_cur->w;
    g_sy1 = g_cur->h;
}

void set_mask(bool r, bool g, bool b, bool a) {
    uint8_t m = (r ? SCE_GXM_COLOR_MASK_R : 0) | (g ? SCE_GXM_COLOR_MASK_G : 0) | (b ? SCE_GXM_COLOR_MASK_B : 0) | (a ? SCE_GXM_COLOR_MASK_A : 0);
    if (m == g_mask) return;
    flush();
    g_mask = m;
}

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (!g_ctx || (tex && tex == g_cur)) return;
    if (x1 < x0) {
        std::swap(x0, x1);
        std::swap(u0, u1);
    }
    if (y1 < y0) {
        std::swap(y0, y1);
        std::swap(v0, v1);
    }
    if (!clip_rect(x0, y0, x1, y1, u0, v0, u1, v1)) return;
    prepare(tex, blend, smooth, true, 4);
    push_rect(x0, y0, x1, y1, nu(tex, u0), nv(tex, v0), nu(tex, u1), nv(tex, v1), color);
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (!g_ctx || (tex && tex == g_cur)) return;
    count -= count % 3;
    for (int i = 0; i < count; i += 3) {
        prepare(tex, blend, smooth, false, 3);
        Vtx a = {v[i].x, v[i].y, nu(tex, v[i].u), nv(tex, v[i].v), v[i].color};
        Vtx b = {v[i + 1].x, v[i + 1].y, nu(tex, v[i + 1].u), nv(tex, v[i + 1].v), v[i + 1].color};
        Vtx c = {v[i + 2].x, v[i + 2].y, nu(tex, v[i + 2].u), nv(tex, v[i + 2].v), v[i + 2].color};
        push_triangle(a, b, c);
    }
}

}
