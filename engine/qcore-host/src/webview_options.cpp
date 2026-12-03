// HOST-03: webview option validation (portable — no WebView2
// headers), checked by the adapter's create() before any
// WebView2 call and unit-tested headlessly.
#include "qcore/host/webview.hpp"

#include "qcore/error.hpp"

namespace qcore::host {

qcore::result<void> validate_webview_options(
    const webview_options& options) {
  if (options.user_data_folder.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "user_data_folder must not be empty: set "
        "webview_options.user_data_folder to the app's isolated "
        "WebView2 profile folder",
        "host.webview"));
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::host
