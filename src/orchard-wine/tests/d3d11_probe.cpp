// Direct3D 11 on Wine: which adapter it gets, whether a triangle comes out right, and how fast a
// shader-heavy full-screen pass runs at 1920x1080 (a GPU does hundreds a second; a processor
// drawing does a handful). Exit 0 when the triangle is right.
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "d3d11_probe_vs.h"
#include "d3d11_probe_vs_full.h"
#include "d3d11_probe_ps.h"
#include "d3d11_probe_ps_heavy.h"
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

// The verdict also goes to <program>.result.txt beside it (started from Finder, it has no console).
static void result_file(const char *text) {
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH - 12) return;
    char *dot = strrchr(path, '.');
    if (dot) strcpy(dot, ".result.txt");
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

int main() {
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory))) { printf("no DXGI\n"); return 1; }
    IDXGIAdapter1 *adapter = nullptr;
    if (FAILED(factory->EnumAdapters1(0, &adapter))) { printf("no adapter\n"); return 1; }
    DXGI_ADAPTER_DESC1 ad;
    adapter->GetDesc1(&ad);
    printf("adapter: %ls (vendor %#x, device %#x), %llu MB video memory\n", ad.Description, ad.VendorId, ad.DeviceId,
           (unsigned long long)(ad.DedicatedVideoMemory >> 20));
    D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0}, got;
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, want, 4, D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (FAILED(hr)) { printf("D3D11CreateDevice failed: %#lx\n", hr); return 1; }
    printf("feature level %x.%x\n", got >> 12, (got >> 8) & 0xf);

    const UINT W = 256, H = 256;
    D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *rt, *staging;
    dev->CreateTexture2D(&td, nullptr, &rt);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    dev->CreateTexture2D(&td, nullptr, &staging);
    ID3D11RenderTargetView *rtv;
    dev->CreateRenderTargetView(rt, nullptr, &rtv);
    ID3D11VertexShader *vs, *vs_full;
    ID3D11PixelShader *ps, *ps_heavy;
    dev->CreateVertexShader(g_vs, sizeof g_vs, nullptr, &vs);
    dev->CreateVertexShader(g_vs_full, sizeof g_vs_full, nullptr, &vs_full);
    dev->CreatePixelShader(g_ps, sizeof g_ps, nullptr, &ps);
    dev->CreatePixelShader(g_ps_heavy, sizeof g_ps_heavy, nullptr, &ps_heavy);

    float blue[4] = {0, 0, 1, 1};
    ctx->ClearRenderTargetView(rtv, blue);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->Draw(3, 0);
    ctx->CopyResource(staging, rt);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) { printf("can't read the picture back\n"); return 1; }
    long orange = 0, blue_px = 0;
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x) {
            const unsigned char *p = (const unsigned char *)m.pData + y * m.RowPitch + x * 4;
            if (p[0] > 240 && p[1] > 110 && p[1] < 145 && p[2] < 15) ++orange;
            else if (p[0] < 15 && p[1] < 15 && p[2] > 240) ++blue_px;
        }
    const unsigned char *c = (const unsigned char *)m.pData + (H / 2) * m.RowPitch + (W / 2) * 4;
    printf("triangle: centre %u,%u,%u, %ld orange and %ld blue of %u pixels\n", c[0], c[1], c[2], orange, blue_px, W * H);
    ctx->Unmap(staging, 0);
    bool ok = orange > 20000 && orange < 30000 && orange + blue_px > (long)(W * H) - 2000;   // triangle: 0.32 of the square

    // Speed: full-screen passes of the heavy shader at 1920x1080.
    td = {1920, 1080, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *big;
    ID3D11RenderTargetView *bigv;
    dev->CreateTexture2D(&td, nullptr, &big);
    dev->CreateRenderTargetView(big, nullptr, &bigv);
    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *done;
    dev->CreateQuery(&qd, &done);
    ctx->OMSetRenderTargets(1, &bigv, nullptr);
    D3D11_VIEWPORT bvp = {0, 0, 1920, 1080, 0, 1};
    ctx->RSSetViewports(1, &bvp);
    ctx->VSSetShader(vs_full, nullptr, 0);
    ctx->PSSetShader(ps_heavy, nullptr, 0);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    int passes = 0;
    QueryPerformanceCounter(&t0);
    do {
        for (int k = 0; k < 10; ++k) ctx->Draw(3, 0);
        passes += 10;
        ctx->End(done);
        while (ctx->GetData(done, nullptr, 0, 0) == S_FALSE) Sleep(0);
        QueryPerformanceCounter(&t1);
    } while (t1.QuadPart - t0.QuadPart < f.QuadPart * 2 && passes < 5000);
    double s = (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart;
    printf("heavy 1080p passes: %d in %.2f s, %.0f a second\n", passes, s, passes / s);
    printf("d3d11: %s\n", ok ? "all right" : "WRONG");
    char verdict[512];
    snprintf(verdict, sizeof verdict, "d3d11 %s: %ls, feature level %x.%x, %.0f heavy 1080p passes a second\n",
             ok ? "all right" : "WRONG", ad.Description, got >> 12, (got >> 8) & 0xf, passes / s);
    result_file(verdict);
    return ok ? 0 : 1;
}
