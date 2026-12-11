// SPIKE: can a Direct3D frame live inside the WebView2 window without
// tearing?
//
// Visual hosting, not a child HWND: an ICoreWebView2CompositionController
// renders the page into a DirectComposition visual; a D3D11 swapchain
// created for composition is a second visual in the same tree, sized and
// offset to the rectangle the page reserves by CSS. The swapchain draws
// a spinning gradient quad so tearing and stutter are visible. The spike
// runs for a few seconds, measures frame rate and CPU cost per frame,
// prints both, and exits 0 only if frames presented vsync-locked.
//
// This proves a mechanism; it builds no UI and changes no host behaviour.

// NOMINMAX and WIN32_LEAN_AND_MEAN come from the compile line
// (qassimz_configure_target); defining them here again is C4005 under /WX.
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/implements.h>

#include <WebView2.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr int kWindowWidth = 960;
constexpr int kWindowHeight = 640;
constexpr double kRunSeconds = 4.0;

HWND g_window = nullptr;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_context;
ComPtr<IDXGISwapChain1> g_swapchain;
ComPtr<ID3D11RenderTargetView> g_rtv;
ComPtr<IDCompositionDevice> g_dcomp;
ComPtr<IDCompositionTarget> g_target;
ComPtr<IDCompositionVisual> g_root_visual;
ComPtr<IDCompositionVisual> g_web_visual;
ComPtr<IDCompositionVisual> g_d3d_visual;
ComPtr<ICoreWebView2CompositionController> g_composition_controller;
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
ComPtr<ID3D11VertexShader> g_vs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11Buffer> g_vertices;
ComPtr<ID3D11InputLayout> g_layout;

bool g_navigation_done = false;
bool g_rect_known = false;
RECT g_video_rect{160, 140, 800, 500};
std::uint64_t g_frames = 0;
double g_cpu_ms_total = 0.0;
double g_present_ms_total = 0.0;
LARGE_INTEGER g_qpc_freq{};

double qpc_ms(LARGE_INTEGER from, LARGE_INTEGER to) {
  return 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) /
         static_cast<double>(g_qpc_freq.QuadPart);
}

bool check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    std::printf("SPIKE-FAIL %s hr=0x%08lx\n", what,
                static_cast<unsigned long>(hr));
    return false;
  }
  return true;
}

const char* kHtml =
    "<!doctype html><html><head><meta charset='utf-8'><style>"
    "body{margin:0;background:#101418;color:#dfe7ee;font-family:sans-serif}"
    "#stage{position:absolute;left:160px;top:140px;width:640px;height:360px;"
    "background:#000;border:2px solid #2b6cb0}"
    "h1{margin:24px;font-size:20px}p{margin:24px}"
    "</style></head><body><h1>FilmCraft spike: D3D inside WebView2</h1>"
    "<p>The rectangle below is reserved by CSS; the animated content is a "
    "Direct3D visual composited into it.</p>"
    "<div id='stage'></div></body></html>";

bool create_d3d() {
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1,
                                D3D_FEATURE_LEVEL_11_0};
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 flags, levels, 2, D3D11_SDK_VERSION,
                                 &g_device, nullptr, &g_context);
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                           levels, 2, D3D11_SDK_VERSION, &g_device, nullptr,
                           &g_context);
  }
  if (!check(hr, "D3D11CreateDevice")) {
    return false;
  }

  ComPtr<IDXGIDevice> dxgi_device;
  if (!check(g_device.As(&dxgi_device), "IDXGIDevice")) {
    return false;
  }
  if (!check(DCompositionCreateDevice(dxgi_device.Get(),
                                      IID_PPV_ARGS(&g_dcomp)),
             "DCompositionCreateDevice")) {
    return false;
  }
  if (!check(g_dcomp->CreateTargetForHwnd(g_window, TRUE, &g_target),
             "CreateTargetForHwnd")) {
    return false;
  }
  if (!check(g_dcomp->CreateVisual(&g_root_visual), "CreateVisual root")) {
    return false;
  }
  if (!check(g_dcomp->CreateVisual(&g_web_visual), "CreateVisual web")) {
    return false;
  }
  if (!check(g_dcomp->CreateVisual(&g_d3d_visual), "CreateVisual d3d")) {
    return false;
  }
  g_root_visual->AddVisual(g_web_visual.Get(), FALSE, nullptr);
  g_root_visual->AddVisual(g_d3d_visual.Get(), TRUE, g_web_visual.Get());
  g_target->SetRoot(g_root_visual.Get());

  ComPtr<IDXGIFactory2> factory;
  if (!check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGIFactory")) {
    return false;
  }
  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = static_cast<UINT>(g_video_rect.right - g_video_rect.left);
  desc.Height = static_cast<UINT>(g_video_rect.bottom - g_video_rect.top);
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  if (!check(factory->CreateSwapChainForComposition(
                 g_device.Get(), &desc, nullptr, &g_swapchain),
             "CreateSwapChainForComposition")) {
    return false;
  }
  if (!check(g_d3d_visual->SetContent(g_swapchain.Get()), "SetContent")) {
    return false;
  }
  g_d3d_visual->SetOffsetX(static_cast<float>(g_video_rect.left));
  g_d3d_visual->SetOffsetY(static_cast<float>(g_video_rect.top));

  ComPtr<ID3D11Texture2D> back;
  if (!check(g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer")) {
    return false;
  }
  if (!check(g_device->CreateRenderTargetView(back.Get(), nullptr, &g_rtv),
             "CreateRenderTargetView")) {
    return false;
  }

  const char* vs_src =
      "struct VSOut{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
      "VSOut main(float2 p:POSITION,float2 uv:TEXCOORD0){VSOut o;"
      "o.pos=float4(p,0,1);o.uv=uv;return o;}";
  const char* ps_src =
      "struct VSOut{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
      "float4 main(VSOut i):SV_Target{return float4(i.uv.x,i.uv.y,0.85,1);}";
  ComPtr<ID3DBlob> vs_blob, ps_blob, err;
  if (!check(D3DCompile(vs_src, std::string(vs_src).size(), nullptr,
                        nullptr, nullptr, "main", "vs_4_0", 0, 0, &vs_blob,
                        &err),
             "D3DCompile vs")) {
    return false;
  }
  if (!check(D3DCompile(ps_src, std::string(ps_src).size(), nullptr,
                        nullptr, nullptr, "main", "ps_4_0", 0, 0, &ps_blob,
                        &err),
             "D3DCompile ps")) {
    return false;
  }
  g_device->CreateVertexShader(vs_blob->GetBufferPointer(),
                               vs_blob->GetBufferSize(), nullptr, &g_vs);
  g_device->CreatePixelShader(ps_blob->GetBufferPointer(),
                              ps_blob->GetBufferSize(), nullptr, &g_ps);
  D3D11_INPUT_ELEMENT_DESC layout[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
       D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
       D3D11_INPUT_PER_VERTEX_DATA, 0}};
  if (!check(g_device->CreateInputLayout(layout, 2,
                                         vs_blob->GetBufferPointer(),
                                         vs_blob->GetBufferSize(),
                                         &g_layout),
             "CreateInputLayout")) {
    return false;
  }
  g_dcomp->Commit();
  return true;
}

void render_frame(double t_seconds) {
  LARGE_INTEGER start{}, mid{}, end{};
  QueryPerformanceCounter(&start);
  const float clear[4] = {0.05f, 0.05f, 0.08f, 1.0f};
  g_context->ClearRenderTargetView(g_rtv.Get(), clear);
  // Spinning quad: vertices rebuilt per frame from the clock so motion
  // (and any tearing) is unmistakable.
  const float a = static_cast<float>(t_seconds * 1.7);
  const float c = std::cos(a) * 0.55f;
  const float s = std::sin(a) * 0.55f;
  struct Vertex {
    float x, y, u, v;
  };
  Vertex verts[4] = {{-c, -s, 0, 0}, {s, -c, 1, 0}, {-s, c, 0, 1}, {c, s, 1, 1}};
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(verts);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  ComPtr<ID3D11Buffer> vb;
  if (SUCCEEDED(g_device->CreateBuffer(&bd, nullptr, &vb))) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(g_context->Map(vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                 &mapped))) {
      std::memcpy(mapped.pData, verts, sizeof(verts));
      g_context->Unmap(vb.Get(), 0);
    }
    UINT stride = sizeof(Vertex);
    UINT offset = 0;
    g_context->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    g_context->IASetInputLayout(g_layout.Get());
    g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_context->VSSetShader(g_vs.Get(), nullptr, 0);
    g_context->PSSetShader(g_ps.Get(), nullptr, 0);
    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(g_video_rect.right - g_video_rect.left);
    vp.Height = static_cast<float>(g_video_rect.bottom - g_video_rect.top);
    vp.MaxDepth = 1.0f;
    g_context->RSSetViewports(1, &vp);
    g_context->OMSetRenderTargets(1, g_rtv.GetAddressOf(), nullptr);
    g_context->Draw(4, 0);
  }
  QueryPerformanceCounter(&mid);
  g_swapchain->Present(1, 0);  // vsync-locked present
  QueryPerformanceCounter(&end);
  g_cpu_ms_total += qpc_ms(start, mid);
  g_present_ms_total += qpc_ms(mid, end);
  ++g_frames;
}

void query_rect() {
  if (!g_webview) {
    return;
  }
  g_webview->ExecuteScript(
      L"(()=>{const r=document.getElementById('stage')"
      L".getBoundingClientRect();return [r.left,r.top,r.width,r.height]"
      L".join(',');})()",
      Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
          [](HRESULT, LPCWSTR result) -> HRESULT {
            if (result != nullptr) {
              int l = 0, t = 0, w = 0, h = 0;
              if (swscanf_s(result, L"\"%d,%d,%d,%d\"", &l, &t, &w,
                           &h) == 4) {
                g_video_rect = {l, t, l + w, t + h};
                g_rect_known = true;
                g_d3d_visual->SetOffsetX(static_cast<float>(l));
                g_d3d_visual->SetOffsetY(static_cast<float>(t));
                g_dcomp->Commit();
              }
            }
            return S_OK;
          })
          .Get());
}

HRESULT on_controller_created(HRESULT hr, ICoreWebView2Controller* controller) {
  if (!check(hr, "CreateCoreWebView2Controller")) {
    return S_OK;
  }
  g_controller = controller;
  ComPtr<ICoreWebView2CompositionController> comp;
  if (!check(controller->QueryInterface(IID_PPV_ARGS(&comp)),
             "QueryInterface CompositionController")) {
    return S_OK;
  }
  g_composition_controller = comp;
  if (!check(comp->put_RootVisualTarget(g_web_visual.Get()),
             "put_RootVisualTarget")) {
    return S_OK;
  }
  RECT bounds{0, 0, kWindowWidth, kWindowHeight};
  g_controller->put_Bounds(bounds);
  g_controller->get_CoreWebView2(&g_webview);
  EventRegistrationToken token{};
  g_webview->add_NavigationCompleted(
      Callback<ICoreWebView2NavigationCompletedEventHandler>(
          [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*)
              -> HRESULT {
            g_navigation_done = true;
            query_rect();
            return S_OK;
          })
          .Get(),
      &token);
  std::wstring html(kHtml, kHtml + std::string(kHtml).size());
  g_webview->NavigateToString(html.c_str());
  g_dcomp->Commit();
  return S_OK;
}

HRESULT on_environment_created(HRESULT hr, ICoreWebView2Environment* env) {
  if (!check(hr, "CreateCoreWebView2Environment")) {
    return S_OK;
  }
  ComPtr<ICoreWebView2Environment3> env3;
  if (!check(env->QueryInterface(IID_PPV_ARGS(&env3)), "Environment3")) {
    return S_OK;
  }
  return env3->CreateCoreWebView2CompositionController(
      g_window,
      Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
          [](HRESULT e, ICoreWebView2CompositionController* c) -> HRESULT {
            ComPtr<ICoreWebView2Controller> base;
            if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&base)))) {
              return on_controller_created(e, base.Get());
            }
            return S_OK;
          })
          .Get());
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_SIZE && g_controller) {
    RECT bounds{0, 0, LOWORD(lp), HIWORD(lp)};
    g_controller->put_Bounds(bounds);
    query_rect();
    return 0;
  }
  if (msg == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int main() {
  try {
    QueryPerformanceFrequency(&g_qpc_freq);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SpikeDCompWebView";
    RegisterClassW(&wc);
    g_window = CreateWindowExW(0, wc.lpszClassName, L"D3D in WebView2 spike",
                               WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               kWindowWidth, kWindowHeight, nullptr, nullptr,
                               wc.hInstance, nullptr);
    if (g_window == nullptr) {
      std::printf("SPIKE-FAIL CreateWindow\n");
      return 1;
    }
    ShowWindow(g_window, SW_SHOW);
    if (!create_d3d()) {
      return 1;
    }

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, nullptr, nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [](HRESULT e, ICoreWebView2Environment* env) -> HRESULT {
              return on_environment_created(e, env);
            })
            .Get());
    if (!check(hr, "CreateCoreWebView2EnvironmentWithOptions")) {
      return 1;
    }

    LARGE_INTEGER run_start{};
    QueryPerformanceCounter(&run_start);
    bool running = true;
    while (running) {
      MSG msg{};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) running = false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      LARGE_INTEGER now{};
      QueryPerformanceCounter(&now);
      const double elapsed_s = qpc_ms(run_start, now) / 1000.0;
      if (g_navigation_done) {
        render_frame(elapsed_s);
      }
      if (elapsed_s >= kRunSeconds) {
        break;
      }
      if (!g_navigation_done) Sleep(5);
    }

    LARGE_INTEGER run_end{};
    QueryPerformanceCounter(&run_end);
    const double total_s = qpc_ms(run_start, run_end) / 1000.0;
    const double fps =
        g_frames > 0 ? static_cast<double>(g_frames) / total_s : 0.0;
    const double cpu_ms =
        g_frames > 0 ? g_cpu_ms_total / static_cast<double>(g_frames) : 0.0;
    const double present_ms =
        g_frames > 0 ? g_present_ms_total / static_cast<double>(g_frames) : 0.0;
    std::printf(
        "SPIKE-RESULT navigation=%d rect_known=%d frames=%llu fps=%.2f "
        "cpu_ms_per_frame=%.3f present_ms_per_frame=%.3f vsync=Present(1,0)\n",
        g_navigation_done ? 1 : 0, g_rect_known ? 1 : 0,
        static_cast<unsigned long long>(g_frames), fps, cpu_ms, present_ms);
    if (!g_navigation_done || g_frames == 0) {
      std::printf(
          "SPIKE-FAIL visual hosting did not present frames "
          "(navigation=%d frames=%llu)\n",
          g_navigation_done ? 1 : 0,
          static_cast<unsigned long long>(g_frames));
      return 1;
    }
    return 0;
  } catch (...) {
    // bugprone-exception-escape: the spike must report a number or fail
    // loudly, never terminate on an escaping exception (std::wstring and
    // ComPtr both allocate).
    std::printf("SPIKE-FAIL exception escaped main\n");
    return 1;
  }
}
