// Direct3D 9 on Wine: the adapter, and a fixed-function triangle read back from the render target.
// Exit 0 when the triangle is right.
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "user32.lib")

struct Vertex { float x, y, z, rhw; DWORD color; };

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
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) { printf("no Direct3D 9\n"); return 1; }
    D3DADAPTER_IDENTIFIER9 id;
    d3d->GetAdapterIdentifier(0, 0, &id);
    printf("adapter: %s (vendor %#lx, device %#lx), driver %s\n", id.Description, id.VendorId, id.DeviceId, id.Driver);
    WNDCLASSA wc = {};
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "probe";
    RegisterClassA(&wc);
    HWND w = CreateWindowA("probe", "d3d9 probe", WS_OVERLAPPEDWINDOW, 0, 0, 256, 256, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = 256;
    pp.BackBufferHeight = 256;
    pp.hDeviceWindow = w;
    IDirect3DDevice9 *dev = nullptr;
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr)) { printf("CreateDevice failed: %#lx\n", hr); return 1; }
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 255), 1, 0);
    dev->BeginScene();
    Vertex v[3] = {{25.6f, 230.4f, 0, 1, 0xffff8000}, {128, 25.6f, 0, 1, 0xffff8000}, {230.4f, 230.4f, 0, 1, 0xffff8000}};
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v, sizeof v[0]);
    dev->EndScene();
    IDirect3DSurface9 *rt, *sys;
    dev->GetRenderTarget(0, &rt);
    dev->CreateOffscreenPlainSurface(256, 256, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    if (FAILED(dev->GetRenderTargetData(rt, sys))) { printf("can't read the picture back\n"); return 1; }
    D3DLOCKED_RECT r;
    sys->LockRect(&r, nullptr, D3DLOCK_READONLY);
    long orange = 0, blue = 0;
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const unsigned char *p = (const unsigned char *)r.pBits + y * r.Pitch + x * 4;   // B, G, R, X
            if (p[2] > 240 && p[1] > 110 && p[1] < 145 && p[0] < 15) ++orange;
            else if (p[2] < 15 && p[1] < 15 && p[0] > 240) ++blue;
        }
    sys->UnlockRect();
    bool ok = orange > 20000 && orange < 30000 && orange + blue > 65536 - 2000;
    printf("triangle: %ld orange and %ld blue of 65536 pixels\nd3d9: %s\n", orange, blue, ok ? "all right" : "WRONG");
    char verdict[512];
    snprintf(verdict, sizeof verdict, "d3d9 %s: %s\n", ok ? "all right" : "WRONG", id.Description);
    result_file(verdict);
    return ok ? 0 : 1;
}
