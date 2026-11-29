// engine/qcore-host/src/host.cpp — Step 1 wiring stub.
// The host library target exists so the wiring (vcpkg webview2, CMake
// targets, manifest, WIN32 subsystem) can be verified in CI. The real
// implementation lands in Step 2 (pure-logic core) and Step 3 (WebView2
// adapter); this file is replaced then. Do not add API here.

namespace qcore::host {
// Step 1: no symbols yet — the namespace declaration keeps the translation
// unit non-empty so MSVC does not warn C4206.
}  // namespace qcore::host
