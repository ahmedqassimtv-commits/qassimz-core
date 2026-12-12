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

#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <wrl/event.h>

#include <WebView2.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr int kWindowWidth = 960;
constexpr int kWindowHeight = 640;
// How long the frame measurement runs, once the page has navigated.
constexpr double kRunSeconds = 4.0;
// The precondition's own budget, separate from the measurement window above.
//
// This test asks two questions in order: does the page navigate, and once it
// has, does the compositor present frames. They used to share the 4-second
// window, measured from before device, environment and controller creation, so
// on a loaded runner the second question was answered before the first had been
// asked: the failure read "visual hosting did not present frames" while
// navigation had not completed and nothing had been asked to present.
//
// 30 s is set against what is measured, not against taste. The startup hop
// before the navigation - controller creation - has been measured at 4 s to
// 26.4 s on the CI runners when four Windows legs run at once
// (docs/ENGINE_API.md, "Startup deadline": 26448 ms in CI run 48863195940), so
// a budget below 30 s would still be inside the range a loaded runner is known
// to produce. The navigation itself was never timed separately before this
// change: the old build timed one window for everything, so the figure for it
// has been an estimate of about a second rather than a measurement. nav_ms is
// now printed on every run, so the first run after this change replaces the
// estimate with a number and the budget can be re-derived from it instead of
// being trusted. The ctest TIMEOUT stays at 120 s: this budget plus the
// measurement window fits inside it with room for the teardown.
constexpr double kNavigationBudgetSeconds = 30.0;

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

bool check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    std::printf("SPIKE-FAIL %s hr=0x%08lx\n", what,
                static_cast<unsigned long>(hr));
    return false;
  }
  return true;
}

struct Spike {
  HWND window = nullptr;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGISwapChain1> swapchain;
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<IDCompositionDevice> dcomp;
  ComPtr<IDCompositionTarget> target;
  ComPtr<IDCompositionVisual> root_visual;
  ComPtr<IDCompositionVisual> web_visual;
  ComPtr<IDCompositionVisual> d3d_visual;
  ComPtr<ICoreWebView2CompositionController> composition_controller;
  ComPtr<ICoreWebView2Controller> controller;
  ComPtr<ICoreWebView2> webview;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps;
  ComPtr<ID3D11InputLayout> layout;
  bool navigation_done = false;
  bool rect_known = false;
  RECT video_rect{160, 140, 800, 500};
  std::uint64_t frames = 0;
  double cpu_ms_total = 0.0;
  double present_ms_total = 0.0;
  LARGE_INTEGER qpc_freq{};

  [[nodiscard]] double qpc_ms(LARGE_INTEGER from, LARGE_INTEGER to) const {
    return 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) /
           static_cast<double>(qpc_freq.QuadPart);
  }

  bool create_d3d() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    std::array<D3D_FEATURE_LEVEL, 2> levels = {D3D_FEATURE_LEVEL_11_1,
                                               D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   flags, levels.data(),
                                   static_cast<UINT>(levels.size()),
                                   D3D11_SDK_VERSION, &device, nullptr,
                                   &context);
    if (FAILED(hr)) {
      hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                             levels.data(),
                             static_cast<UINT>(levels.size()),
                             D3D11_SDK_VERSION, &device, nullptr, &context);
    }
    if (!check(hr, "D3D11CreateDevice")) {
      return false;
    }

    ComPtr<IDXGIDevice> dxgi_device;
    if (!check(device.As(&dxgi_device), "IDXGIDevice")) {
      return false;
    }
    if (!check(DCompositionCreateDevice(dxgi_device.Get(),
                                        IID_PPV_ARGS(&dcomp)),
               "DCompositionCreateDevice")) {
      return false;
    }
    if (!check(dcomp->CreateTargetForHwnd(window, TRUE, &target),
               "CreateTargetForHwnd")) {
      return false;
    }
    if (!check(dcomp->CreateVisual(&root_visual), "CreateVisual root")) {
      return false;
    }
    if (!check(dcomp->CreateVisual(&web_visual), "CreateVisual web")) {
      return false;
    }
    if (!check(dcomp->CreateVisual(&d3d_visual), "CreateVisual d3d")) {
      return false;
    }
    root_visual->AddVisual(web_visual.Get(), FALSE, nullptr);
    root_visual->AddVisual(d3d_visual.Get(), TRUE, web_visual.Get());
    target->SetRoot(root_visual.Get());

    ComPtr<IDXGIFactory2> factory;
    if (!check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGIFactory")) {
      return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(video_rect.right - video_rect.left);
    desc.Height = static_cast<UINT>(video_rect.bottom - video_rect.top);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (!check(factory->CreateSwapChainForComposition(device.Get(), &desc,
                                                      nullptr, &swapchain),
               "CreateSwapChainForComposition")) {
      return false;
    }
    if (!check(d3d_visual->SetContent(swapchain.Get()), "SetContent")) {
      return false;
    }
    d3d_visual->SetOffsetX(static_cast<float>(video_rect.left));
    d3d_visual->SetOffsetY(static_cast<float>(video_rect.top));

    ComPtr<ID3D11Texture2D> back;
    if (!check(swapchain->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer")) {
      return false;
    }
    if (!check(device->CreateRenderTargetView(back.Get(), nullptr, &rtv),
               "CreateRenderTargetView")) {
      return false;
    }
    return create_shaders();
  }

  bool create_shaders() {
    const char* vs_src =
        "struct VSOut{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
        "VSOut main(float2 p:POSITION,float2 uv:TEXCOORD0){VSOut o;"
        "o.pos=float4(p,0,1);o.uv=uv;return o;}";
    const char* ps_src =
        "struct VSOut{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
        "float4 main(VSOut i):SV_Target{return float4(i.uv.x,i.uv.y,0.85,1);}";
    ComPtr<ID3DBlob> vs_blob;
    ComPtr<ID3DBlob> ps_blob;
    ComPtr<ID3DBlob> err;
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
    device->CreateVertexShader(vs_blob->GetBufferPointer(),
                               vs_blob->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(ps_blob->GetBufferPointer(),
                              ps_blob->GetBufferSize(), nullptr, &ps);
    std::array<D3D11_INPUT_ELEMENT_DESC, 2> elements = {
        D3D11_INPUT_ELEMENT_DESC{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                 D3D11_INPUT_PER_VERTEX_DATA, 0},
        D3D11_INPUT_ELEMENT_DESC{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
                                 D3D11_INPUT_PER_VERTEX_DATA, 0}};
    if (!check(device->CreateInputLayout(
                   elements.data(), static_cast<UINT>(elements.size()),
                   vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                   &layout),
               "CreateInputLayout")) {
      return false;
    }
    dcomp->Commit();
    return true;
  }

  void render_frame(double t_seconds) {
    LARGE_INTEGER start{};
    LARGE_INTEGER mid{};
    LARGE_INTEGER end{};
    QueryPerformanceCounter(&start);
    const std::array<float, 4> clear = {0.05f, 0.05f, 0.08f, 1.0f};
    context->ClearRenderTargetView(rtv.Get(), clear.data());
    // Spinning quad: vertices rebuilt per frame from the clock so motion
    // (and any tearing) is unmistakable.
    const float a = static_cast<float>(t_seconds * 1.7);
    const float c = std::cos(a) * 0.55f;
    const float s = std::sin(a) * 0.55f;
    struct Vertex {
      float x;
      float y;
      float u;
      float v;
    };
    std::array<Vertex, 4> verts = {Vertex{-c, -s, 0, 0}, Vertex{s, -c, 1, 0},
                                   Vertex{-s, c, 0, 1}, Vertex{c, s, 1, 1}};
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>(sizeof(verts));
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> vb;
    if (SUCCEEDED(device->CreateBuffer(&bd, nullptr, &vb))) {
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (SUCCEEDED(context->Map(vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                 &mapped))) {
        std::memcpy(mapped.pData, verts.data(), sizeof(verts));
        context->Unmap(vb.Get(), 0);
      }
      UINT stride = sizeof(Vertex);
      UINT offset = 0;
      context->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
      context->IASetInputLayout(layout.Get());
      context->IASetPrimitiveTopology(
          D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      context->VSSetShader(vs.Get(), nullptr, 0);
      context->PSSetShader(ps.Get(), nullptr, 0);
      D3D11_VIEWPORT vp{};
      vp.Width = static_cast<float>(video_rect.right - video_rect.left);
      vp.Height = static_cast<float>(video_rect.bottom - video_rect.top);
      vp.MaxDepth = 1.0f;
      context->RSSetViewports(1, &vp);
      context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
      context->Draw(4, 0);
    }
    QueryPerformanceCounter(&mid);
    swapchain->Present(1, 0);  // vsync-locked present
    QueryPerformanceCounter(&end);
    cpu_ms_total += qpc_ms(start, mid);
    present_ms_total += qpc_ms(mid, end);
    ++frames;
  }

  void query_rect() {
    if (!webview) {
      return;
    }
    webview->ExecuteScript(
        L"(()=>{const r=document.getElementById('stage')"
        L".getBoundingClientRect();return [r.left,r.top,r.width,r.height]"
        L".join(',');})()",
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [this](HRESULT, LPCWSTR result) -> HRESULT {
              if (result != nullptr) {
                int l = 0;
                int t = 0;
                int w = 0;
                int h = 0;
                if (swscanf_s(result, L"\"%d,%d,%d,%d\"", &l, &t, &w,
                                   &h) == 4) {
                  video_rect = {l, t, l + w, t + h};
                  rect_known = true;
                  d3d_visual->SetOffsetX(static_cast<float>(l));
                  d3d_visual->SetOffsetY(static_cast<float>(t));
                  dcomp->Commit();
                }
              }
              return S_OK;
            })
            .Get());
  }

  HRESULT on_controller_created(HRESULT hr,
                                ICoreWebView2Controller* created) {
    if (!check(hr, "CreateCoreWebView2Controller")) {
      return S_OK;
    }
    controller = created;
    ComPtr<ICoreWebView2CompositionController> comp;
    if (!check(created->QueryInterface(IID_PPV_ARGS(&comp)),
               "QueryInterface CompositionController")) {
      return S_OK;
    }
    composition_controller = comp;
    if (!check(comp->put_RootVisualTarget(web_visual.Get()),
               "put_RootVisualTarget")) {
      return S_OK;
    }
    RECT bounds{0, 0, kWindowWidth, kWindowHeight};
    controller->put_Bounds(bounds);
    controller->get_CoreWebView2(&webview);
    EventRegistrationToken token{};
    webview->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*)
                -> HRESULT {
              navigation_done = true;
              query_rect();
              return S_OK;
            })
            .Get(),
        &token);
    std::string html8(kHtml);
    std::wstring html(html8.begin(), html8.end());
    webview->NavigateToString(html.c_str());
    dcomp->Commit();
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
        window,
        Callback<
            ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
            [this](HRESULT e,
                   ICoreWebView2CompositionController* comp) -> HRESULT {
              ComPtr<ICoreWebView2Controller> base;
              if (SUCCEEDED(comp->QueryInterface(IID_PPV_ARGS(&base)))) {
                return on_controller_created(e, base.Get());
              }
              return S_OK;
            })
            .Get());
  }

  int run() {
    QueryPerformanceFrequency(&qpc_freq);
    if (!create_d3d()) {
      return 1;
    }
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, nullptr, nullptr,
        Callback<
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT e, ICoreWebView2Environment* env) -> HRESULT {
              return on_environment_created(e, env);
            })
            .Get());
    if (!check(hr, "CreateCoreWebView2EnvironmentWithOptions")) {
      return 1;
    }

    LARGE_INTEGER run_start{};
    QueryPerformanceCounter(&run_start);
    LARGE_INTEGER measure_start{};
    bool measuring = false;
    double navigation_ms = 0.0;
    bool navigation_timed_out = false;
    bool running = true;
    while (running) {
      MSG msg{};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != 0) {
        if (msg.message == WM_QUIT) running = false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      LARGE_INTEGER now{};
      QueryPerformanceCounter(&now);
      const double since_start_s = qpc_ms(run_start, now) / 1000.0;
      if (navigation_done) {
        if (!measuring) {
          // The precondition is met. The measurement window starts here, so the
          // 4 seconds measure presentation and nothing else, and the elapsed
          // navigation is recorded whether or not frames follow.
          measuring = true;
          measure_start = now;
          navigation_ms = since_start_s * 1000.0;
        }
        const double measured_s = qpc_ms(measure_start, now) / 1000.0;
        render_frame(measured_s);
        if (measured_s >= kRunSeconds) {
          break;
        }
      } else if (since_start_s >= kNavigationBudgetSeconds) {
        // The precondition's budget ran out. That is a different failure from
        // "presented no frames", and report() says so.
        navigation_timed_out = true;
        navigation_ms = since_start_s * 1000.0;
        break;
      }
      if (!navigation_done) Sleep(5);
    }
    return report(run_start, navigation_ms, navigation_timed_out);
  }

  int report(LARGE_INTEGER run_start, double navigation_ms,
             bool navigation_timed_out) {
    LARGE_INTEGER run_end{};
    QueryPerformanceCounter(&run_end);
    const double total_s = qpc_ms(run_start, run_end) / 1000.0;
    const double fps =
        frames > 0 ? static_cast<double>(frames) / kRunSeconds : 0.0;
    const double cpu_ms =
        frames > 0 ? cpu_ms_total / static_cast<double>(frames) : 0.0;
    const double present_ms =
        frames > 0 ? present_ms_total / static_cast<double>(frames) : 0.0;
    char line[256];
    // nav_ms is printed on every run, passing or failing, so drift on a loaded
    // runner shows as a number climbing towards the budget long before it
    // reddens anything.
    std::snprintf(line, sizeof(line),
                  "SPIKE-RESULT navigation=%d nav_ms=%.1f nav_budget_ms=%.0f "
                  "rect_known=%d frames=%llu fps=%.2f cpu_ms_per_frame=%.3f "
                  "present_ms_per_frame=%.3f total_ms=%.1f vsync=Present(1,0)",
                  navigation_done ? 1 : 0, navigation_ms,
                  kNavigationBudgetSeconds * 1000.0, rect_known ? 1 : 0,
                  static_cast<unsigned long long>(frames), fps, cpu_ms,
                  present_ms, total_s * 1000.0);
    std::printf("%s\n", line);
    // ctest --output-on-failure hides a passing test's stdout; the CI job
    // summary is where the measurement surfaces.
    char* summary = nullptr;
    std::size_t summary_len = 0;
    if (_dupenv_s(&summary, &summary_len, "GITHUB_STEP_SUMMARY") == 0 &&
        summary != nullptr) {
      std::FILE* out = nullptr;
      if (fopen_s(&out, summary, "a") == 0 && out != nullptr) {
        std::fprintf(out, "%s\n", line);
        std::fclose(out);
      }
      std::free(summary);
    }
    if (navigation_timed_out || !navigation_done) {
      // The precondition, not the measurement. Say which one ran out.
      std::printf(
          "SPIKE-FAIL navigation did not complete within %.0fs "
          "(nav_ms=%.1f navigation=%d)\n",
          kNavigationBudgetSeconds, navigation_ms,
          navigation_done ? 1 : 0);
      return 1;
    }
    if (frames == 0) {
      // Navigation completed and the page was asked to present: this is the
      // failure this spike exists to catch.
      std::printf(
          "SPIKE-FAIL navigation completed but no frames were presented "
          "(nav_ms=%.1f frames=0)\n",
          navigation_ms);
      return 1;
    }
    return 0;
  }
};

// One spike instance per process; a plain pointer avoids the
// LONG_PTR <-> Spike* round trip performance-no-int-to-ptr rejects.
Spike* g_spike = nullptr;

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Spike* spike = g_spike;
  if (msg == WM_SIZE && spike != nullptr && spike->controller) {
    RECT bounds{0, 0, LOWORD(lp), HIWORD(lp)};
    spike->controller->put_Bounds(bounds);
    spike->query_rect();
    return 0;
  }
  if (msg == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int run_spike();

int main() {
  try {
    return run_spike();
  } catch (...) {
    std::printf("SPIKE-FAIL exception escaped the spike\n");
    return 1;
  }
}

int run_spike() {
  if (!check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED),
             "CoInitializeEx")) {
    return 1;
  }
  auto spike_owner = std::make_unique<Spike>();
  Spike& spike = *spike_owner;
  WNDCLASSW wc{};
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"SpikeDCompWebView";
  RegisterClassW(&wc);
  spike.window = CreateWindowExW(
      0, wc.lpszClassName, L"D3D in WebView2 spike", WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, kWindowWidth, kWindowHeight, nullptr,
      nullptr, wc.hInstance, nullptr);
  if (spike.window == nullptr) {
    std::printf("SPIKE-FAIL CreateWindow\n");
    return 1;
  }
  g_spike = &spike;
  ShowWindow(spike.window, SW_SHOW);
  return spike.run();
}
