// Copyright (c) 2013 The Chromium Embedded Framework Authors. All rights
// reserved. Use of this source code is governed by a BSD-style license that
// can be found in the LICENSE file.

#include "webview_handler.h"

#include <algorithm>
#include <sstream>
#include <string>
#include <iostream>
#include <chrono>
#include <unordered_map>
#include <cstdint>
#include <regex>

#include "include/base/cef_callback.h"
#include "include/cef_app.h"
#include "include/cef_parser.h"
#include "include/views/cef_browser_view.h"
#include "include/views/cef_window.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"

#include <sstream>

// std::to_string fails for ints on Ubuntu 24.04:
// webview_handler.cc:86:86: error: no matching function for call to 'to_string'
// webview_handler.cc:567:24: error: no matching function for call to 'to_string'
namespace stringpatch
{
    template < typename T > std::string to_string( const T& n )
    {
        std::ostringstream stm ;
        stm << n ;
        return stm.str() ;
    }
}

#include "webview_js_handler.h"

WebviewHandler::WebviewHandler() {

}

WebviewHandler::~WebviewHandler() {
    browser_map_.clear();
    js_callbacks_.clear();
}

bool WebviewHandler::OnProcessMessageReceived(
    CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
     CefProcessId source_process, CefRefPtr<CefProcessMessage> message)
{
	std::string message_name = message->GetName();
    if (message_name == kFocusedNodeChangedMessage)
    {
        current_focused_browser_ = browser;
        bool editable = message->GetArgumentList()->GetBool(0);
        if (onFocusedNodeChangeMessage) {
            onFocusedNodeChangeMessage(browser->GetIdentifier(), editable);
        }
        if (editable && onImeCompositionRangeChangedMessage) {
            onImeCompositionRangeChangedMessage(browser->GetIdentifier(), message->GetArgumentList()->GetInt(1), message->GetArgumentList()->GetInt(2), message->GetArgumentList()->GetInt(3));
        }
    }
    else if(message_name == kJSCallCppFunctionMessage)
    {
        CefString fun_name = message->GetArgumentList()->GetString(0);
		CefString param = message->GetArgumentList()->GetString(1);
		int js_callback_id = message->GetArgumentList()->GetInt(2);

        if (fun_name.empty() || !(browser.get()) || !onJavaScriptChannelMessage) {
		    return false;
	    }

        onJavaScriptChannelMessage(
            fun_name,param,stringpatch::to_string(js_callback_id), browser->GetIdentifier(), frame->GetIdentifier().ToString(),
            frame->GetURL().ToString(), frame->IsMain());
    }
    else if(message_name == kEvaluateCallbackMessage){
        CefString callbackId = message->GetArgumentList()->GetString(0);
        CefRefPtr<CefValue> param = message->GetArgumentList()->GetValue(1);

        if(!callbackId.empty()){
            auto it = js_callbacks_.find(callbackId.ToString());
            if(it != js_callbacks_.end()){
                auto callback = std::move(it->second.callback);
                js_callbacks_.erase(it);
                callback(param);
            }
        }
    }
    return false;
}

void WebviewHandler::OnTitleChange(CefRefPtr<CefBrowser> browser,
                                  const CefString& title) {
    //todo: title change
    if(onTitleChangedEvent) {
        onTitleChangedEvent(browser->GetIdentifier(), title);
    }
}

void WebviewHandler::OnAddressChange(CefRefPtr<CefBrowser> browser,
                             CefRefPtr<CefFrame> frame,
                     const CefString& url) {
    if(onUrlChangedEvent) {
        onUrlChangedEvent(browser->GetIdentifier(), url);
    }
}

bool WebviewHandler::OnCursorChange(CefRefPtr<CefBrowser> browser,
                            CefCursorHandle cursor,
                            cef_cursor_type_t type,
                            const CefCursorInfo& custom_cursor_info){
    if(onCursorChangedEvent) {
        onCursorChangedEvent(browser->GetIdentifier(), type);
        return true;
    }
    return false;
}

bool WebviewHandler::OnTooltip(CefRefPtr<CefBrowser> browser, CefString& text) {
    if(onTooltipEvent) {
        onTooltipEvent(browser->GetIdentifier(), text);
        return true;
    }
    return false;
}

bool WebviewHandler::OnConsoleMessage(CefRefPtr<CefBrowser> browser,
                                      cef_log_severity_t level,
                                      const CefString& message,
                                      const CefString& source,
                                      int line){
    if(onConsoleMessageEvent){
        onConsoleMessageEvent(browser->GetIdentifier(), level, message, source, line);
    }
    return false;
}

void WebviewHandler::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    {
        std::lock_guard<std::mutex> lock(open_browsers_mutex_);
        ++open_browsers_;
    }
    if (!browser->IsPopup()) {
        browser_map_.emplace(browser->GetIdentifier(), browser_info());
        browser_map_[browser->GetIdentifier()].browser = browser;
    }
}

bool WebviewHandler::DoClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();    
    // Allow the close. For windowed browsers this will result in the OS close
    // event being sent.
    return false;
}

void WebviewHandler::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    // CEF aborts if a browser reference outlives CefShutdown().
    if (current_focused_browser_ && current_focused_browser_->IsSame(browser)) {
        current_focused_browser_ = nullptr;
    }
    // Still there when the page closed itself.
    browser_map_.erase(browser->GetIdentifier());
    cancelJavaScriptCallbacks(browser->GetIdentifier());
    {
        std::lock_guard<std::mutex> lock(open_browsers_mutex_);
        --open_browsers_;
    }
    open_browsers_changed_.notify_all();
}

bool WebviewHandler::OnBeforePopup(CefRefPtr<CefBrowser> browser,
                                  CefRefPtr<CefFrame> frame,
                                  int popup_id,
                                  const CefString& target_url,
                                  const CefString& target_frame_name,
                                  CefLifeSpanHandler::WindowOpenDisposition target_disposition,
                                  bool user_gesture,
                                  const CefPopupFeatures& popupFeatures,
                                  CefWindowInfo& windowInfo,
                                  CefRefPtr<CefClient>& client,
                                  CefBrowserSettings& settings,
                                  CefRefPtr<CefDictionaryValue>& extra_info,
                                  bool* no_javascript_access) {
    loadUrl(browser->GetIdentifier(), target_url);
    return true;
}

void WebviewHandler::OnTakeFocus(CefRefPtr<CefBrowser> browser, bool next)
{
    executeJavaScript(browser->GetIdentifier(), "document.activeElement.blur()");
}

bool WebviewHandler::OnSetFocus(CefRefPtr<CefBrowser> browser, FocusSource source)
{
    return false;
}

void WebviewHandler::OnGotFocus(CefRefPtr<CefBrowser> browser)
{
}

void WebviewHandler::OnLoadError(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                ErrorCode errorCode,
                                const CefString& errorText,
                                const CefString& failedUrl) {
    CEF_REQUIRE_UI_THREAD();

    // ERR_ABORTED is what any in-page navigation looks like from here (a
    // window.location assignment, a redirect, a router push): the pending
    // request is abandoned in favour of the new one. Reporting it as an error
    // leads a host into reloading the original URL, which navigates again and
    // aborts again — an endless reload loop.
    if (errorCode == ERR_ABORTED)
        return;

    // Report to the host rather than navigating to a data: URI error page.
    // Overwriting the document destroys the JS bridge and any app state, and
    // leaves the host with no way to distinguish "offline for a moment" from
    // "genuinely broken" — the host is the only side that knows whether a
    // retry is appropriate.
    if (onLoadError) {
        onLoadError(browser->GetIdentifier(), static_cast<int>(errorCode),
                    errorText.ToString(), failedUrl.ToString(),
                    frame && frame->IsMain());
    }
}

void WebviewHandler::OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser,
                                               TerminationStatus status,
                                               int error_code,
                                               const CefString& error_string) {
    CEF_REQUIRE_UI_THREAD();

    // The renderer is gone, so OnPaint will never fire again and the texture the
    // host is showing is a frozen last frame. Only the host can recover (by
    // reloading), so surface it rather than swallowing it.
    if (onRenderProcessTerminated) {
        onRenderProcessTerminated(browser->GetIdentifier(),
                                  static_cast<int>(status), error_code,
                                  error_string.ToString());
    }
}

bool WebviewHandler::OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> browser,
                                                    CefRefPtr<CefFrame> frame,
                                                    const CefString& requesting_origin,
                                                    uint32_t requested_permissions,
                                                    CefRefPtr<CefMediaAccessCallback> callback) {
    CEF_REQUIRE_UI_THREAD();

    // Deny. Nothing embedded here needs a local track, and an off-screen view
    // has no UI to prompt with — so a grant would be silent, and would follow
    // the page wherever it navigates or whatever it frames.
    //
    // |requested_permissions| is a bitmask that can carry
    // CEF_MEDIA_PERMISSION_DESKTOP_AUDIO_CAPTURE / _DESKTOP_VIDEO_CAPTURE as
    // well as the device ones, so passing it back wholesale would hand any
    // third-party origin screen capture, not just camera and microphone.
    // Anything that does need capture should be granted here per origin and
    // masked to the bits it asked for.
    callback->Cancel();
    return true;
}

// Names are spliced into the injected source, so only dotted identifiers are accepted.
// Kept in step with _validChannelNames in lib/src/webview_javascript.dart.
static bool IsValidJavaScriptChannelName(const std::string& name)
{
    static const std::regex pattern(R"(^[A-Za-z_$][A-Za-z0-9_$]*(\.[A-Za-z_$][A-Za-z0-9_$]*)*$)");
    return std::regex_match(name, pattern);
}

// Each channel gets its own try, so one failing assignment can't drop the rest. A target
// that is an accessor or read-only (say window.location) is left alone, since assigning it
// could navigate, and re-injection would then repeat that on every load. Plain values are
// replaced, which includes the element a matching id puts on window.
static std::string GetJavaScriptChannelsCode(const std::set<std::string>& channels)
{
    std::string extensionCode;
    for(auto& channel : channels)
    {
        const auto dot = channel.rfind('.');
        const std::string holder = dot == std::string::npos ? "window" : "window." + channel.substr(0, dot);
        const std::string key = dot == std::string::npos ? channel : channel.substr(dot + 1);
        extensionCode += "try{((o,k)=>{"
                         "let d;for(let p=o;p&&!(d=Object.getOwnPropertyDescriptor(p,k));p=Object.getPrototypeOf(p));"
                         "if(d&&(d.get||d.set||!d.writable)){console.log('JavaScript channel " + channel + " is already in use');return;}"
                         "o[k] = (e,r) => {external.JavaScriptChannel('" + channel + "',e,r)};"
                         "})(" + holder + ",'" + key + "')}catch(e){console.log(e);}";
    }
    return extensionCode;
}

void WebviewHandler::OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                 CefLoadHandler::TransitionType transition_type) {
    // The channel globals went away with the previous document. Injected here,
    // early in the new one, though not ahead of every script the page runs.
    if(frame->IsMain()){
        auto bit = browser_map_.find(browser->GetIdentifier());
        if(bit != browser_map_.end() && !bit->second.js_channels.empty()){
            frame->ExecuteJavaScript(GetJavaScriptChannelsCode(bit->second.js_channels), frame->GetURL(), 0);
        }
    }
    if(onLoadStart){
        onLoadStart(browser->GetIdentifier(), frame->GetURL(), frame->IsMain());
    }
    return;
}

void WebviewHandler::OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                               int httpStatusCode) {
    if(onLoadEnd){
        onLoadEnd(browser->GetIdentifier(), frame->GetURL(), frame->IsMain());
    }
    return;
}

void WebviewHandler::CloseAllBrowsers(bool force_close) {
    // Emptied first, as closing a browser can call back into this handler.
    auto browsers = std::move(browser_map_);
    browser_map_.clear();
    for (auto& it : browsers){
        it.second.browser->GetHost()->CloseBrowser(force_close);
    }
}

void WebviewHandler::clearCallbacks() {
    CEF_REQUIRE_UI_THREAD();
    onPaintCallback = nullptr;
    onAcceleratedPaintCallback = nullptr;
    onTooltipEvent = nullptr;
    onCursorChangedEvent = nullptr;
    onConsoleMessageEvent = nullptr;
    onUrlChangedEvent = nullptr;
    onTitleChangedEvent = nullptr;
    onJavaScriptChannelMessage = nullptr;
    onFocusedNodeChangeMessage = nullptr;
    onImeCompositionRangeChangedMessage = nullptr;
    onLoadStart = nullptr;
    onLoadEnd = nullptr;
    onLoadError = nullptr;
    onRenderProcessTerminated = nullptr;
}

void WebviewHandler::cancelJavaScriptCallbacks(int browserId) {
    for (auto it = js_callbacks_.begin(); it != js_callbacks_.end();) {
        if (it->second.browserId == browserId) {
            it->second.callback(nullptr);
            it = js_callbacks_.erase(it);
        } else {
            ++it;
        }
    }
}

#ifndef OS_MAC
void WebviewHandler::closeAllBrowsersAndWait() {
    CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::closeAllBrowsersForWait, this));
    std::unique_lock<std::mutex> lock(open_browsers_mutex_);
    // Without a limit: until this has run, CEF can still call into the host. A UI
    // thread that never gets to it would hang CefShutdown() too.
    open_browsers_changed_.wait(lock, [this] { return close_all_requested_; });
    open_browsers_changed_.wait_for(lock, std::chrono::seconds(3), [this] { return open_browsers_ == 0; });
}

void WebviewHandler::closeAllBrowsersForWait() {
    CEF_REQUIRE_UI_THREAD();
    clearCallbacks();
    CloseAllBrowsers(true);
    {
        std::lock_guard<std::mutex> lock(open_browsers_mutex_);
        close_all_requested_ = true;
    }
    open_browsers_changed_.notify_all();
}
#endif

void WebviewHandler::closeBrowser(int browserId)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::closeBrowser, this, browserId));
        return;
    }
    auto it = browser_map_.find(browserId);
    if(it != browser_map_.end()){
        // Erased first, as closing a browser can call back into this handler.
        auto browser = it->second.browser;
        browser_map_.erase(it);
        browser->GetHost()->CloseBrowser(true);
    }
}

void WebviewHandler::createBrowser(std::string url, std::function<void(int)> callback)
{
#ifndef OS_MAC
    if(!CefCurrentlyOn(TID_UI)) {
		CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::createBrowser, this, url, callback));
		return;
	}
#endif
    CefBrowserSettings browser_settings ;
    // Capped at 60 by CEF; ignored entirely when external begin frame drives the
    // frames (GPU path below). Kept for the software fallback path.
    browser_settings.windowless_frame_rate = 60;
    CefWindowInfo window_info;
    window_info.SetAsWindowless(0);
#ifdef WEBVIEW_CEF_GPU_TEXTURE
    // Enable GPU shared-texture rendering: CEF delivers frames via
    // OnAcceleratedPaint (a D3D11 shared texture on Windows, an IOSurface on
    // macOS) instead of the software OnPaint CPU buffer. Requires the GPU to be
    // left enabled (see WebviewApp).
    window_info.shared_texture_enabled = true;
    // Drive frame production ourselves so the rate can follow the display's
    // refresh (>60 Hz) instead of being capped at windowless_frame_rate. The
    // platform layer ticks SendExternalBeginFrame on each vblank — Windows from
    // an IDXGIOutput vblank wait, macOS from a CVDisplayLink.
    window_info.external_begin_frame_enabled = true;
#endif
    auto browser = CefBrowserHost::CreateBrowserSync(window_info, this, url, browser_settings, nullptr, nullptr);
    callback(browser ? browser->GetIdentifier() : -1);
#ifdef WEBVIEW_CEF_GPU_TEXTURE
    // The GPU shared-texture path is the only render path on this build (no
    // OnPaint fallback). If no accelerated frame arrives shortly, the GPU
    // compositor likely can't export a shared texture — warn so a black webview
    // isn't silent.
    CefPostDelayedTask(TID_UI, base::BindOnce(&WebviewHandler::warnIfNoAcceleratedFrame, this), 5000);
#endif
}

void WebviewHandler::warnIfNoAcceleratedFrame() {
#ifdef WEBVIEW_CEF_GPU_TEXTURE
    if (!received_accelerated_frame_ && !gpu_warning_logged_) {
        gpu_warning_logged_ = true;
        fprintf(stderr,
                "[webview_cef] WARNING: no GPU accelerated-paint frame after 5s. "
                "This build renders the webview only via the GPU shared-texture "
                "path; if it appears black, the GPU compositor may be unavailable "
                "(headless, VM, software GL, or a crashed GPU process).\n");
        fflush(stderr);
    }
#endif
}

void WebviewHandler::sendExternalBeginFrame() {
#ifdef WEBVIEW_CEF_GPU_TEXTURE
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::sendExternalBeginFrame, this));
        return;
    }
    for (auto& kv : browser_map_) {
        if (kv.second.browser && kv.second.browser->GetHost()) {
            kv.second.browser->GetHost()->SendExternalBeginFrame();
        }
    }
#endif
}

void WebviewHandler::sendScrollEvent(int browserId, int x, int y, int deltaX, int deltaY) {
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::sendScrollEvent, this, browserId, x, y, deltaX, deltaY));
        return;
    }

    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        CefMouseEvent ev;
        ev.x = x;
        ev.y = y;

#ifndef __APPLE__
        // The scrolling direction on Windows and Linux is different from MacOS
        deltaY = -deltaY;
        // Flutter scrolls too slowly, it looks more normal by 10x default speed.
        it->second.browser->GetHost()->SendMouseWheelEvent(ev, deltaX * 10, deltaY * 10);
#else
        it->second.browser->GetHost()->SendMouseWheelEvent(ev, deltaX, deltaY);
#endif


    }
}

void WebviewHandler::changeSize(int browserId, float a_dpi, int w, int h)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::changeSize, this, browserId, a_dpi, w, h));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        it->second.dpi = a_dpi;
        it->second.width = w;
        it->second.height = h;
        it->second.browser->GetHost()->WasResized();
    }
}

void WebviewHandler::cursorClick(int browserId, int x, int y, bool up)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::cursorClick, this, browserId, x, y, up));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        CefMouseEvent ev;
        ev.x = x;
        ev.y = y;
        ev.modifiers = EVENTFLAG_LEFT_MOUSE_BUTTON;
        if(up && it->second.is_dragging) {
            it->second.browser->GetHost()->DragTargetDrop(ev);
            it->second.browser->GetHost()->DragSourceSystemDragEnded();
            it->second.is_dragging = false;
        } else {
            it->second.browser->GetHost()->SendMouseClickEvent(ev, CefBrowserHost::MouseButtonType::MBT_LEFT, up, 1);
        }
    }
}

void WebviewHandler::sendTouchEvent(int browserId, int type, int id, float x, float y, float radiusX, float radiusY)
{
#ifndef OS_MAC
    // browser_map_ and the touch ids in it belong to the UI thread
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::sendTouchEvent, this, browserId, type, id, x, y, radiusX, radiusY));
        return;
    }
#endif
    auto it = browser_map_.find(browserId);
    if (it == browser_map_.end()) {
        return;
    }

    CefTouchEvent ev;
    switch (type) {
        case 0: ev.type = CEF_TET_PRESSED; break;
        case 1: ev.type = CEF_TET_RELEASED; break;
        case 2: ev.type = CEF_TET_MOVED; break;
        case 3: ev.type = CEF_TET_CANCELLED; break;
        default: return;
    }
    auto& touch_ids = it->second.touch_ids;
    if (ev.type == CEF_TET_PRESSED) {
        touch_ids.insert(id);
    } else if (!touch_ids.count(id)) {
        return;
    } else if (ev.type != CEF_TET_MOVED) {
        touch_ids.erase(id);
    }
    // CEF tracks concurrent contacts by id, so passing Flutter's pointer id
    // through unchanged is what makes multi-touch work.
    ev.id = id;
    ev.x = x;
    ev.y = y;
    // 0 (what embedders without contact size report) means "unknown" to Chromium.
    ev.radius_x = radiusX;
    ev.radius_y = radiusY;
    ev.rotation_angle = 0;
    // Flutter's Linux embedder doesn't report pressure for touch, and 0 would
    // read as "no contact", so report full pressure.
    ev.pressure = 1.0f;
    ev.modifiers = EVENTFLAG_NONE;
    ev.pointer_type = CEF_POINTER_TYPE_TOUCH;

    it->second.browser->GetHost()->SendTouchEvent(ev);
}

void WebviewHandler::cursorMove(int browserId, int x , int y, bool dragging)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::cursorMove, this, browserId, x, y, dragging));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        CefMouseEvent ev;
        ev.x = x;
        ev.y = y;
        if(dragging) {
            ev.modifiers = EVENTFLAG_LEFT_MOUSE_BUTTON;
        }
        if(it->second.is_dragging && dragging) {
            it->second.browser->GetHost()->DragTargetDragOver(ev, DRAG_OPERATION_EVERY);
        } else {
            it->second.browser->GetHost()->SendMouseMoveEvent(ev, false);
        }
    }
}

bool WebviewHandler::StartDragging(CefRefPtr<CefBrowser> browser,
                                  CefRefPtr<CefDragData> drag_data,
                                  DragOperationsMask allowed_ops,
                                  int x,
                                  int y){
    auto it = browser_map_.find(browser->GetIdentifier());
    if (it != browser_map_.end() && it->second.browser->IsSame(browser)) {
        CefMouseEvent ev;
        ev.x = x;
        ev.y = y;
        ev.modifiers = EVENTFLAG_LEFT_MOUSE_BUTTON;
        it->second.browser->GetHost()->DragTargetDragEnter(drag_data, ev, DRAG_OPERATION_EVERY);
        it->second.is_dragging = true;
    }
    return true;
}

void WebviewHandler::OnImeCompositionRangeChanged(CefRefPtr<CefBrowser> browser, const CefRange &selection_range, const CefRenderHandler::RectList &character_bounds)
{
    CEF_REQUIRE_UI_THREAD();
    auto it = browser_map_.find(browser->GetIdentifier());
    if(it == browser_map_.end() || !it->second.browser.get() || browser->IsPopup()) {
        return;
    }
    if (!character_bounds.empty() && onImeCompositionRangeChangedMessage) {
        if (it->second.is_ime_commit) {
            auto lastCharacter = character_bounds.back();
            it->second.prev_ime_position = lastCharacter;
            onImeCompositionRangeChangedMessage(browser->GetIdentifier(), lastCharacter.x + lastCharacter.width, lastCharacter.y + lastCharacter.height, lastCharacter.height);
            it->second.is_ime_commit = false;
        }
        else
        {
            auto firstCharacter = character_bounds.front();
            if (firstCharacter != it->second.prev_ime_position) {
                it->second.prev_ime_position = firstCharacter;
                onImeCompositionRangeChangedMessage(browser->GetIdentifier(), firstCharacter.x, firstCharacter.y + firstCharacter.height, firstCharacter.height);
            }
        }
    }
}

void WebviewHandler::sendKeyEvent(CefKeyEvent ev)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::sendKeyEvent, this, ev));
        return;
    }
    auto browser = current_focused_browser_;
    if (!browser.get()) {
        return;
    }
    browser->GetHost()->SendKeyEvent(ev);
}

void WebviewHandler::loadUrl(int browserId, std::string url)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::loadUrl, this, browserId, url));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        it->second.browser->GetMainFrame()->LoadURL(url);
    }
}

void WebviewHandler::goForward(int browserId) {
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::goForward, this, browserId));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        it->second.browser->GetMainFrame()->GetBrowser()->GoForward();
    }
}

void WebviewHandler::goBack(int browserId) {
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::goBack, this, browserId));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        it->second.browser->GetMainFrame()->GetBrowser()->GoBack();
    }
}

void WebviewHandler::reload(int browserId) {
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::reload, this, browserId));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        it->second.browser->GetMainFrame()->GetBrowser()->Reload();
    }
}

void WebviewHandler::openDevTools(int browserId) {
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::openDevTools, this, browserId));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it != browser_map_.end()) {
        CefWindowInfo windowInfo;
#ifdef OS_WIN
        windowInfo.SetAsPopup(nullptr, "DevTools");
#endif
        it->second.browser->GetHost()->ShowDevTools(windowInfo, this, CefBrowserSettings(), CefPoint());
    }
}

void WebviewHandler::imeSetComposition(int browserId, std::string text)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::imeSetComposition, this, browserId, text));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it==browser_map_.end() || !it->second.browser.get()) {
        return;
    }

    CefString cTextStr = CefString(text);

    std::vector<CefCompositionUnderline> underlines;
    CefCompositionUnderline underline;
    underline.range.from = 0;
    underline.range.to = static_cast<int>(0 + cTextStr.length());
    underline.color = ColorUNDERLINE;
    underline.background_color = ColorBKCOLOR;
    underline.thick = 0;
    underline.style = CEF_CUS_DOT;
    underlines.push_back(underline);

    // Keeps the caret at the end of the composition
    auto selection_range_end = static_cast<int>(0 + cTextStr.length());
    // Keep the caret at the end of the composition (matches cefclient).
    CefRange selection_range = CefRange(selection_range_end, selection_range_end);
    it->second.browser->GetHost()->ImeSetComposition(cTextStr, underlines, CefRange(UINT32_MAX, UINT32_MAX), selection_range);
}

void WebviewHandler::imeCommitText(int browserId, std::string text)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::imeCommitText, this, browserId, text));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it==browser_map_.end() || !it->second.browser.get()) {
        return;
    }

    CefString cTextStr = CefString(text);
    it->second.is_ime_commit = true;

    std::vector<CefCompositionUnderline> underlines;
    auto selection_range_end = static_cast<int>(0 + cTextStr.length());
    CefRange selection_range = CefRange(selection_range_end, selection_range_end);
    // Establish the composition on all platforms before committing so the commit
    // has a live composition to replace (previously skipped on Windows).
    it->second.browser->GetHost()->ImeSetComposition(cTextStr, underlines, CefRange(UINT32_MAX, UINT32_MAX), selection_range);
    it->second.browser->GetHost()->ImeCommitText(cTextStr, CefRange(UINT32_MAX, UINT32_MAX), 0);

}

void WebviewHandler::setClientFocus(int browserId, bool focus)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::setClientFocus, this, browserId, focus));
        return;
    }
    auto it = browser_map_.find(browserId);
    if (it==browser_map_.end() || !it->second.browser.get()) {
        return;
    }
    it->second.wants_focus = focus;
    if (focus) {
        // Re-arm the first-frame re-assert (handles a SetFocus that lands before
        // the browser is render/input-ready under external_begin_frame).
        it->second.focus_reasserted = false;
    }
    it->second.browser->GetHost()->SetFocus(focus);
}

void WebviewHandler::imeSetCompositionNative(const std::wstring& text, int cursor)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::imeSetCompositionNative, this, text, cursor));
        return;
    }
    auto browser = current_focused_browser_;
    if (!browser.get()) {
        return;
    }
    CefString cTextStr;
    cTextStr.FromWString(text);

    std::vector<CefCompositionUnderline> underlines;
    CefCompositionUnderline underline;
    underline.range.from = 0;
    underline.range.to = static_cast<int>(cTextStr.length());
    underline.color = ColorUNDERLINE;
    underline.background_color = ColorBKCOLOR;
    underline.thick = 0;
    underline.style = CEF_CUS_DOT;
    underlines.push_back(underline);

    const int len = static_cast<int>(cTextStr.length());
    const int caret = (cursor < 0 || cursor > len) ? len : cursor;
    CefRange selection_range(caret, caret);
    browser->GetHost()->ImeSetComposition(cTextStr, underlines,
        CefRange(UINT32_MAX, UINT32_MAX), selection_range);
}

void WebviewHandler::imeCommitTextNative(const std::wstring& text)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::imeCommitTextNative, this, text));
        return;
    }
    auto browser = current_focused_browser_;
    if (!browser.get()) {
        return;
    }
    CefString cTextStr;
    cTextStr.FromWString(text);
    browser->GetHost()->ImeCommitText(cTextStr, CefRange(UINT32_MAX, UINT32_MAX), 0);
}

void WebviewHandler::imeFinishComposition()
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::imeFinishComposition, this));
        return;
    }
    auto browser = current_focused_browser_;
    if (!browser.get()) {
        return;
    }
    browser->GetHost()->ImeFinishComposingText(false);
}

void WebviewHandler::setCookie(const std::string& domain, const std::string& key, const std::string& value){
    CefRefPtr<CefCookieManager> manager = CefCookieManager::GetGlobalManager(nullptr);
    if(manager){
        CefCookie cookie;
		CefString(&cookie.path).FromASCII("/");
		CefString(&cookie.name).FromString(key.c_str());
		CefString(&cookie.value).FromString(value.c_str());

		if (!domain.empty()) {
			CefString(&cookie.domain).FromString(domain.c_str());
		}

		cookie.httponly = true;
		cookie.secure = false;
		std::string httpDomain = "https://" + domain + "/cookiestorage";
		manager->SetCookie(httpDomain, cookie, nullptr);
    }
}

void WebviewHandler::deleteCookie(const std::string& domain, const std::string& key)
{
    CefRefPtr<CefCookieManager> manager = CefCookieManager::GetGlobalManager(nullptr);
    if (manager) {
        std::string httpDomain = "https://" + domain + "/cookiestorage";
        manager->DeleteCookies(httpDomain, key, nullptr);
    }
}

void WebviewHandler::visitAllCookies(std::function<void(std::map<std::string, std::map<std::string, std::string>>)> callback){
    CefRefPtr<CefCookieManager> manager = CefCookieManager::GetGlobalManager(nullptr);
    if (!manager)
	{
		return;
	}

    CefRefPtr<WebviewCookieVisitor> cookieVisitor = new WebviewCookieVisitor();
    cookieVisitor->setOnVisitComplete(callback);

    manager->VisitAllCookies(cookieVisitor);
}

void WebviewHandler::visitUrlCookies(const std::string& domain, const bool& isHttpOnly, std::function<void(std::map<std::string, std::map<std::string, std::string>>)> callback){
    CefRefPtr<CefCookieManager> manager = CefCookieManager::GetGlobalManager(nullptr);
    if (!manager)
	{
		return;
	}

    CefRefPtr<WebviewCookieVisitor> cookieVisitor = new WebviewCookieVisitor();
    cookieVisitor->setOnVisitComplete(callback);

    std::string httpDomain = "https://" + domain + "/cookiestorage";

    manager->VisitUrlCookies(httpDomain, isHttpOnly, cookieVisitor);
}

void WebviewHandler::setJavaScriptChannels(int browserId, const std::vector<std::string> channels)
{
#ifndef OS_MAC
    // The channel set is read again from OnLoadStart, which runs on the UI thread
    if(!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::setJavaScriptChannels, this, browserId, channels));
        return;
    }
#endif
    auto bit = browser_map_.find(browserId);
    if(bit == browser_map_.end()){
        return;
    }
    for(auto& channel : channels){
        if(IsValidJavaScriptChannelName(channel)){
            bit->second.js_channels.insert(channel);
        } else {
            std::cerr << "webview_cef: ignoring invalid JavaScript channel name '" << channel << "'" << std::endl;
        }
    }
    executeJavaScript(browserId, GetJavaScriptChannelsCode(bit->second.js_channels));
}

void WebviewHandler::sendJavaScriptChannelCallBack(const bool error, const std::string result, const std::string callbackId, const int browserId, const std::string frameId)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::sendJavaScriptChannelCallBack, this, error, result, callbackId, browserId, frameId));
        return;
    }
    auto bit = browser_map_.find(browserId);
    if(bit == browser_map_.end() || !bit->second.browser.get()){
        return;
    }
    CefRefPtr<CefProcessMessage> message = CefProcessMessage::Create(kExecuteJsCallbackMessage);
    CefRefPtr<CefListValue> args = message->GetArgumentList();
    args->SetInt(0, atoi(callbackId.c_str()));
    args->SetBool(1, error);
    args->SetString(2, result);
    // Look the frame up by the identifier the call came in with. Comparing
    // against GetMainFrame() only meant a call made from an iframe was
    // never answered — the page's await stayed pending forever, and the
    // callback it registered leaked on that frame's window.
    //
    // CefFrame::GetIdentifier() returns a string identifier in current CEF
    // (since CEF 122) on every platform, which is what frameId carries.
    CefRefPtr<CefFrame> frame = bit->second.browser->GetFrameByIdentifier(frameId);
    if (frame)
    {
        frame->SendProcessMessage(PID_RENDERER, message);
    }
}

static std::string GetCallbackId()
{
    auto time = std::chrono::time_point_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now());
	time_t timestamp = time.time_since_epoch().count();
    return std::to_string(timestamp);
} 

void WebviewHandler::executeJavaScript(int browserId, const std::string code, std::function<void(CefRefPtr<CefValue>)> callback)
{
    if (!CefCurrentlyOn(TID_UI)) {
        CefPostTask(TID_UI, base::BindOnce(&WebviewHandler::executeJavaScript, this, browserId, code, callback));
        return;
    }
    auto bit = browser_map_.find(browserId);
    CefRefPtr<CefFrame> frame = bit == browser_map_.end() ? nullptr : bit->second.browser->GetMainFrame();
    if(code.empty() || !frame){
        if(callback){
            callback(nullptr);
        }
        return;
    }
    std::string finalCode = code;
    if(callback){
        std::string callbackId = GetCallbackId();

        finalCode = "external.EvaluateCallback('";
        finalCode += callbackId;
        finalCode += "',(function(){return ";
        finalCode += code;
        finalCode += "})());";
        js_callbacks_[callbackId] = {browserId, callback};
    }
    frame->ExecuteJavaScript(finalCode, frame->GetURL(), 0);
}

void WebviewHandler::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect &rect) {
    CEF_REQUIRE_UI_THREAD();
    // CEF doesn't accept an empty rect, not even for a browser that is closing,
    // which is no longer in the map.
    rect = CefRect(0, 0, 1, 1);
    auto it = browser_map_.find(browser->GetIdentifier());
    if (it != browser_map_.end()) {
        rect.width = std::max<int>(it->second.width, 1);
        rect.height = std::max<int>(it->second.height, 1);
    }
}

bool WebviewHandler::GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& screen_info) {
    //todo: hi dpi support
    // Also called for a browser that is closing, which is no longer in the map.
    auto it = browser_map_.find(browser->GetIdentifier());
    if (it != browser_map_.end()) {
        screen_info.device_scale_factor = it->second.dpi;
    }
    return false;
}

void WebviewHandler::OnPaint(CefRefPtr<CefBrowser> browser, CefRenderHandler::PaintElementType type,
                            const CefRenderHandler::RectList &dirtyRects, const void *buffer, int w, int h) {
    if (!browser->IsPopup() && onPaintCallback != nullptr) {
        onPaintCallback(browser->GetIdentifier(), buffer, w, h);
    }
}

void WebviewHandler::OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, CefRenderHandler::PaintElementType type,
                            const CefRenderHandler::RectList &dirtyRects, const CefAcceleratedPaintInfo &info) {
#ifdef WEBVIEW_CEF_GPU_TEXTURE
    if (!browser->IsPopup() && onAcceleratedPaintCallback != nullptr) {
        received_accelerated_frame_ = true;
        int w = 0, h = 0;
        auto it = browser_map_.find(browser->GetIdentifier());
        if (it != browser_map_.end()) {
            w = it->second.width;
            h = it->second.height;
            // A produced frame means the browser is render/input-ready. With
            // external_begin_frame a SetFocus issued right after creation can be
            // dropped (the browser wasn't ready yet), which left the webview
            // unable to receive keyboard input until the window was re-focused.
            // Re-apply the requested focus once, now that frames are flowing.
            if (it->second.wants_focus && !it->second.focus_reasserted) {
                it->second.focus_reasserted = true;
                it->second.browser->GetHost()->SetFocus(true);
            }
        }
        // The shared texture is pool-owned and only valid for the duration of
        // this callback. On Windows it is a HANDLE (open with
        // ID3D11Device1::OpenSharedResource1); on macOS it is an IOSurfaceRef.
        // The platform renderer wraps/copies it before returning.
#ifdef __APPLE__
        const void* sharedTexture = reinterpret_cast<const void*>(info.shared_texture_io_surface);
#else
        const void* sharedTexture = reinterpret_cast<const void*>(info.shared_texture_handle);
#endif
        onAcceleratedPaintCallback(browser->GetIdentifier(), sharedTexture,
                                   w, h, static_cast<int>(info.format));
    }
#endif
}
