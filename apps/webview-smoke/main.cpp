// apps/webview-smoke/main.cpp — a real WebView2, in CI, with the same
// mapping and navigation the host does.
//
// Why this exists: the blank-window defect only ever reproduced on the
// owner's machine. The mapping call was accepted, the navigation policy
// allowed the URL, and the first navigation failed anyway, with no error
// recorded anywhere. Every diagnostic that could name it needed the failure to
// happen first, and only he could make it happen.
//
// This binary makes it happen somewhere both of us can see: it creates a
// hidden WebView2, maps a temporary folder to a test host with the same
// COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND the host uses, navigates to a page in
// that folder, and prints the outcome - IsSuccess, the WebErrorStatus number
// and name, and the runtime version. Exit code 0 only when the navigation
// succeeded. A red Windows job is the point.
//
// It deliberately does NOT use qcore-host: the question is whether a plain
// WebView2 on this machine can serve a mapped folder at all, so the smallest
// possible program is the right instrument.
#include <windows.h>

// objbase.h before WebView2.h: the SDK header's MIDL_INTERFACE comes
// from rpcndr.h, which WIN32_LEAN_AND_MEAN keeps out of windows.h.
// Without it every interface in WebView2.h fails with C2146. It also
// provides CoInitializeEx and CoTaskMemFree, used below.
#include <objbase.h>
#include <WebView2.h>
#include <wrl.h>

#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

// The mapped host for the test. Deliberately not the app's host: if this
// binary ever ships next to the app, it must not be able to collide with the
// app's own mapping.
constexpr wchar_t kTestHost[] = L"webview-smoke.qassimz.local";
constexpr wchar_t kTestUrl[] = L"https://webview-smoke.qassimz.local/index.html";
// How long the navigation gets before the run is called a timeout. A local
// mapped folder either loads at once or never.
constexpr DWORD kTimeoutMs = 30000;

struct state {
  std::filesystem::path ui_folder;
  HWND window = nullptr;
  bool environment_done = false;
  HRESULT environment_result = E_PENDING;
  bool controller_done = false;
  HRESULT controller_result = E_PENDING;
  bool mapping_done = false;
  HRESULT mapping_result = E_PENDING;
  bool navigation_done = false;
  bool navigation_ok = false;
  COREWEBVIEW2_WEB_ERROR_STATUS web_status =
      COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
  bool status_readable = false;
};

state g_state;

const char* web_status_name(COREWEBVIEW2_WEB_ERROR_STATUS status) {
  switch (status) {
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN:
      return "UNKNOWN";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_COMMON_NAME_IS_INCORRECT:
      return "CERTIFICATE_COMMON_NAME_IS_INCORRECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_EXPIRED:
      return "CERTIFICATE_EXPIRED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CLIENT_CERTIFICATE_CONTAINS_ERRORS:
      return "CLIENT_CERTIFICATE_CONTAINS_ERRORS";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_REVOKED:
      return "CERTIFICATE_REVOKED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID:
      return "CERTIFICATE_IS_INVALID";
    case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE:
      return "SERVER_UNREACHABLE";
    case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT:
      return "TIMEOUT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_ERROR_HTTP_INVALID_SERVER_RESPONSE:
      return "ERROR_HTTP_INVALID_SERVER_RESPONSE";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED:
      return "CONNECTION_ABORTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET:
      return "CONNECTION_RESET";
    case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED:
      return "DISCONNECTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT:
      return "CANNOT_CONNECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED:
      return "HOST_NAME_NOT_RESOLVED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED:
      return "OPERATION_CANCELED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_REDIRECT_FAILED:
      return "REDIRECT_FAILED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNEXPECTED_ERROR:
      return "UNEXPECTED_ERROR";
    case COREWEBVIEW2_WEB_ERROR_STATUS_VALID_AUTHENTICATION_CREDENTIALS_REQUIRED:
      return "VALID_AUTHENTICATION_CREDENTIALS_REQUIRED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_VALID_PROXY_AUTHENTICATION_REQUIRED:
      return "VALID_PROXY_AUTHENTICATION_REQUIRED";
  }
  return "UNRECOGNISED";
}

void write_page(const std::filesystem::path& folder) {
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  std::ofstream page(folder / L"index.html", std::ios::binary | std::ios::trunc);
  page << "<!DOCTYPE html><html><head><title>webview smoke</title></head>"
          "<body><p id=\"marker\">mapped folder served</p></body></html>";
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam,
                             LPARAM lparam) {
  return ::DefWindowProcW(window, message, wparam, lparam);
}

// A real top-level window, never shown. WebView2 needs one to parent the
// controller; nothing here depends on it being visible, which is what makes
// the check usable on a CI runner.
HWND create_hidden_window(HINSTANCE instance) {
  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = instance;
  window_class.lpszClassName = L"QassimzWebViewSmoke";
  ::RegisterClassExW(&window_class);
  return ::CreateWindowExW(0, window_class.lpszClassName, L"webview smoke",
                           WS_OVERLAPPEDWINDOW, 0, 0, 640, 480, nullptr,
                           nullptr, instance, nullptr);
}

HRESULT on_navigation_completed(ICoreWebView2* /*sender*/,
                                ICoreWebView2NavigationCompletedEventArgs* args) {
  BOOL success = FALSE;
  if (args != nullptr && SUCCEEDED(args->get_IsSuccess(&success))) {
    g_state.navigation_ok = success == TRUE;
  }
  if (args != nullptr &&
      SUCCEEDED(args->get_WebErrorStatus(&g_state.web_status))) {
    g_state.status_readable = true;
  }
  g_state.navigation_done = true;
  return S_OK;
}

HRESULT on_controller_created(HRESULT result,
                              ICoreWebView2Controller* controller) {
  g_state.controller_result = result;
  g_state.controller_done = true;
  if (FAILED(result) || controller == nullptr) {
    return S_OK;
  }
  RECT bounds{0, 0, 640, 480};
  controller->put_Bounds(bounds);
  ComPtr<ICoreWebView2> webview;
  if (FAILED(controller->get_CoreWebView2(webview.GetAddressOf())) ||
      webview == nullptr) {
    g_state.mapping_result = E_NOINTERFACE;
    g_state.mapping_done = true;
    g_state.navigation_done = true;
    return S_OK;
  }
  // The same access kind the host uses for the UI host: the page loads from
  // this origin, cross-origin reads from it are refused.
  ComPtr<ICoreWebView2_3> core3;
  if (FAILED(webview.As(&core3)) || core3 == nullptr) {
    g_state.mapping_result = E_NOINTERFACE;
    g_state.mapping_done = true;
    g_state.navigation_done = true;
    return S_OK;
  }
  g_state.mapping_result = core3->SetVirtualHostNameToFolderMapping(
      kTestHost, g_state.ui_folder.c_str(),
      COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
  g_state.mapping_done = true;
  if (FAILED(g_state.mapping_result)) {
    g_state.navigation_done = true;
    return S_OK;
  }
  EventRegistrationToken token{};
  if (FAILED(webview->add_NavigationCompleted(
          Callback<ICoreWebView2NavigationCompletedEventHandler>(
              on_navigation_completed)
              .Get(),
          &token))) {
    g_state.navigation_done = true;
    return S_OK;
  }
  webview->Navigate(kTestUrl);
  return S_OK;
}

HRESULT on_environment_created(HRESULT result,
                               ICoreWebView2Environment* environment) {
  g_state.environment_result = result;
  g_state.environment_done = true;
  if (FAILED(result) || environment == nullptr) {
    return S_OK;
  }
  const HRESULT created = environment->CreateCoreWebView2Controller(
      g_state.window,
      Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
          on_controller_created)
          .Get());
  if (FAILED(created)) {
    g_state.controller_result = created;
    g_state.controller_done = true;
    g_state.navigation_done = true;
  }
  return S_OK;
}

void print_runtime_version() {
  LPWSTR version = nullptr;
  if (SUCCEEDED(::GetAvailableCoreWebView2BrowserVersionString(nullptr,
                                                              &version)) &&
      version != nullptr) {
    std::wprintf(L"webview-smoke: runtime %ls\n", version);
    ::CoTaskMemFree(version);
  } else {
    std::printf("webview-smoke: runtime version unavailable\n");
  }
}

}  // namespace

int main() {
  const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com)) {
    std::printf("webview-smoke: CoInitializeEx failed 0x%08lX\n",
                static_cast<unsigned long>(com));
    return 10;
  }

  std::error_code ec;
  const std::filesystem::path root =
      std::filesystem::temp_directory_path(ec) /
      ("qassimz-webview-smoke-" + std::to_string(::GetCurrentProcessId()));
  if (ec) {
    std::printf("webview-smoke: no temp folder\n");
    return 11;
  }
  g_state.ui_folder = root / "ui";
  const std::filesystem::path user_data = root / "profile";
  write_page(g_state.ui_folder);
  std::filesystem::create_directories(user_data, ec);

  print_runtime_version();
  std::wprintf(L"webview-smoke: mapping %ls -> %ls\n", kTestHost,
               g_state.ui_folder.c_str());

  HWND window = create_hidden_window(::GetModuleHandleW(nullptr));
  if (window == nullptr) {
    std::printf("webview-smoke: CreateWindowExW failed %lu\n", ::GetLastError());
    return 12;
  }
  g_state.window = window;
  ::SetActiveWindow(window);

  const HRESULT started = ::CreateCoreWebView2EnvironmentWithOptions(
      nullptr, user_data.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          on_environment_created)
          .Get());
  if (FAILED(started)) {
    std::printf(
        "webview-smoke: CreateCoreWebView2EnvironmentWithOptions failed "
        "0x%08lX\n",
        static_cast<unsigned long>(started));
    return 13;
  }

  const DWORD began = ::GetTickCount();
  while (!g_state.navigation_done && ::GetTickCount() - began < kTimeoutMs) {
    MSG message;
    while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
      ::TranslateMessage(&message);
      ::DispatchMessageW(&message);
    }
    ::Sleep(10);
  }

  std::printf("webview-smoke: environment hr=0x%08lX\n",
              static_cast<unsigned long>(g_state.environment_result));
  if (FAILED(g_state.environment_result)) {
    std::printf(
        "webview-smoke: FAILED - the WebView2 runtime could not be "
        "created on this machine\n");
    return 20;
  }
  if (FAILED(g_state.controller_result)) {
    std::printf(
        "webview-smoke: FAILED - controller creation hr=0x%08lX\n",
        static_cast<unsigned long>(g_state.controller_result));
    return 21;
  }
  std::printf("webview-smoke: mapping hr=0x%08lX\n",
              static_cast<unsigned long>(g_state.mapping_result));
  if (FAILED(g_state.mapping_result)) {
    std::printf("webview-smoke: FAILED - the virtual host mapping was refused\n");
    return 22;
  }
  if (!g_state.navigation_done) {
    std::printf("webview-smoke: FAILED - no NavigationCompleted within %lu ms\n",
                static_cast<unsigned long>(kTimeoutMs));
    return 23;
  }
  const int status_number =
      g_state.status_readable ? static_cast<int>(g_state.web_status) : -1;
  const char* status_text = g_state.status_readable
                                ? web_status_name(g_state.web_status)
                                : "unavailable";
  std::printf("webview-smoke: success=%s web_error_status=%d (%s)\n",
              g_state.navigation_ok ? "true" : "false", status_number,
              status_text);

  ::DestroyWindow(window);
  std::filesystem::remove_all(root, ec);
  ::CoUninitialize();

  if (!g_state.navigation_ok) {
    std::printf(
        "webview-smoke: FAILED - a mapped folder did not load in a plain "
        "WebView2\n");
    return 24;
  }
  std::printf("webview-smoke: OK\n");
  return 0;
}
