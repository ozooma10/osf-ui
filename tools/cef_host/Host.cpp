#include <Windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include "include/cef_app.h"
#include "include/cef_client.h"
#include "include/cef_command_line.h"
#include "include/cef_parser.h"
#include "include/cef_sandbox_win.h"
#include "include/cef_v8.h"
#include "include/cef_version.h"
#include "Core/Ids.h"
#include "Graphics.h"
#include "FrameSchedule.h"
#include "RevealState.h"
#include "LoadState.h"
#include "FrameTimer.h"
#include "LocalAssets.h"
#include "BrowserPageMessages.h"
#include "AssetStream.h"
#include "Scripts.h"
#include "BrowserLocalUri.h"
#include "BrowserContentPolicy.h"
#include "BrowserHostTransport.h"
#include "Win32Util.h"
#include "LanguageTag.h"

namespace osfui::cefhost
{
    namespace msg = browser::msg;
    namespace Json = OSFUI::Json;
    using json = nlohmann::json;
    using win32::ToWide;
    using win32::ToUtf8;

    std::string_view ViewName(std::string_view id) { return id.substr(id.find('/') + 1); }
    bool IsTrustedDocument(const CefString& url, std::string_view id, bool prisma = false)
    {
        if (prisma) {
            return browser::IsHttpsUriForHost(url.ToWString(), browser::kViewHost);
        }
        return browser::IsTrustedViewDocumentUri(url.ToWString(), browser::kViewHost,
            ToWide(OSFUI::Ids::ModOf(id)), ToWide(ViewName(id)));
    }
    constexpr cef_mouse_button_type_t kMouseButtons[]{ MBT_LEFT, MBT_RIGHT, MBT_MIDDLE };
    constexpr UINT kMouseButtonFlags[]{ EVENTFLAG_LEFT_MOUSE_BUTTON, EVENTFLAG_RIGHT_MOUSE_BUTTON, EVENTFLAG_MIDDLE_MOUSE_BUTTON };
    constexpr const char* kCdpButtons[]{ "left", "right", "middle", "back", "forward" };
    constexpr UINT kSideButtons = (1u << 3) | (1u << 4);

    class Task final : public CefTask
    {
    public:
        explicit Task(std::function<void()> work) : work_(std::move(work)) {}
        void Execute() override { work_(); }
    private:
        std::function<void()> work_;
        IMPLEMENT_REFCOUNTING(Task);
    };

    // These two bindings exist only in the renderer process. The browser rechecks origin.
    class Binding final : public CefV8Handler
    {
    public:
        bool Execute(const CefString& name, CefRefPtr<CefV8Value>, const CefV8ValueList& arguments,
            CefRefPtr<CefV8Value>&, CefString& exception) override
        {
            if (arguments.size() != 1 || !arguments[0]->IsString()) return false;
            const auto text = arguments[0]->GetStringValue();
            if (text.length() > browser::kMaxPageMessageBytes || text.ToString().size() > browser::kMaxPageMessageBytes) {
                exception = "OSF UI page message exceeds the 64 KiB limit";
                return true;
            }
            auto context = CefV8Context::GetCurrentContext();
            auto frame = context ? context->GetFrame() : nullptr;
            if (!frame || !frame->IsMain()) return false;
            auto message = CefProcessMessage::Create(name == "__osfCefPost" ? "osfui.post" : "osfui.reveal");
            message->GetArgumentList()->SetString(0, text);
            frame->SendProcessMessage(PID_BROWSER, message);
            return true;
        }
    private:
        IMPLEMENT_REFCOUNTING(Binding);
    };

    class Host;
    class Application final : public CefApp, public CefBrowserProcessHandler, public CefRenderProcessHandler
    {
    public:
        Host* host{}; // browser process only; outlives CefShutdown
        std::string adapterLuid; // immutable after CefInitialize starts
        CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
        CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }
        void OnContextInitialized() override;
        void OnBeforeCommandLineProcessing(const CefString& processType, CefRefPtr<CefCommandLine> command) override
        {
            for (const auto& [name, value] : browser::ChromiumSwitches(browser::Backend::Cef)) {
                if (value.empty()) command->AppendSwitch(std::string(name));
                else command->AppendSwitchWithValue(std::string(name), std::string(value));
            }
            // CEF graphics only: shared-texture OSR on the game's adapter.
            command->AppendSwitchWithValue("use-angle", "d3d11");
            if (!adapterLuid.empty()) command->AppendSwitchWithValue("use-adapter-luid", adapterLuid);
        }
        void OnBeforeChildProcessLaunch(CefRefPtr<CefCommandLine> command) override
        {
            if (!adapterLuid.empty()) command->AppendSwitchWithValue("use-adapter-luid", adapterLuid);
        }
        void OnBrowserCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDictionaryValue> extra) override
        {
            auto& document = documents_[browser->GetIdentifier()];
            ++document.browsers;
            if (extra) {
                document.id = extra->GetString("view").ToString();
                document.legacy = extra->GetBool("legacy");
                document.prisma = extra->GetBool("prisma");
                document.devMode = extra->GetBool("devMode");
                document.view = true;
            }
        }
        void OnBrowserDestroyed(CefRefPtr<CefBrowser> browser) override
        {
            // A replacement renderer browser can already be using this ID.
            const auto found = documents_.find(browser->GetIdentifier());
            if (found != documents_.end() && --found->second.browsers == 0) documents_.erase(found);
        }
        void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) override
        {
            const auto found = documents_.find(browser->GetIdentifier());
            if (found == documents_.end() || !found->second.view) return;
            // Apply the network and mouse defaults to child frames as well.
            CefRefPtr<CefV8Value> frameResult;
            CefRefPtr<CefV8Exception> frameError;
            context->Eval(std::string(kFrameScript), frame->GetURL(), 0, frameResult, frameError);
            if (!frame->IsMain()) return;
            const auto& document = found->second;
            if (!IsTrustedDocument(frame->GetURL(), document.id, document.prisma)) return;
            auto handler = CefRefPtr<Binding>(new Binding);
            const auto attributes = static_cast<cef_v8_propertyattribute_t>(V8_PROPERTY_ATTRIBUTE_READONLY | V8_PROPERTY_ATTRIBUTE_DONTDELETE);
            for (const auto* name : { "__osfCefPost", "__osfCefReveal" })
                context->GetGlobal()->SetValue(name, CefV8Value::CreateFunction(name, handler), attributes);
            CefRefPtr<CefV8Value> result;
            CefRefPtr<CefV8Exception> error;
            const auto script = std::string(kBridgeScript) +
                (document.prisma ? std::string(kPrismaScript) : (document.legacy ? std::string(kLegacyScript) : "")) +
                (document.devMode ? std::string(kPerformanceScript) : "");
            if (!context->Eval(script, frame->GetURL(), 0, result, error)) {
                auto failure = CefProcessMessage::Create("osfui.bridge-error");
                failure->GetArgumentList()->SetString(0, error ? error->GetMessage() : "CEF bridge injection failed");
                frame->SendProcessMessage(PID_BROWSER, failure);
            }
        }
        bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
            CefProcessId source, CefRefPtr<CefProcessMessage> message) override
        {
            if (source != PID_BROWSER || !frame->IsMain() || message->GetName() != "osfui.receive") return false;
            const auto found = documents_.find(browser->GetIdentifier());
            if (found == documents_.end() || !found->second.view) return true;
            if (!IsTrustedDocument(frame->GetURL(), found->second.id, found->second.prisma)) return true;
            auto context = frame->GetV8Context();
            if (!context || !context->Enter()) return true;
            auto receiver = context->GetGlobal()->GetValue("__osfCefReceive");
            if (receiver && receiver->IsFunction()) receiver->ExecuteFunction(nullptr,
                { CefV8Value::CreateString(message->GetArgumentList()->GetString(0)) });
            context->Exit();
            return true;
        }
    private:
        // view: created by Navigate. Other browsers (DevTools) get no bridge or network script.
        struct Document { std::string id; bool legacy{}, prisma{}, devMode{}, view{}; unsigned browsers{}; };
        std::map<int, Document> documents_;
        IMPLEMENT_REFCOUNTING(Application);
    };

    class View final : public CefClient, public CefLifeSpanHandler, public CefRenderHandler,
        public CefLoadHandler, public CefRequestHandler, public CefResourceRequestHandler,
        public CefDisplayHandler, public CefContextMenuHandler, public CefJSDialogHandler,
        public CefDialogHandler, public CefDownloadHandler, public CefPermissionHandler
    {
    public:
        View(Host& owner, const msg::Navigate& nav, std::filesystem::path root);
        Host& owner;
        const std::string id;
        const std::filesystem::path root;
        const bool legacy;
        const bool prisma;
        const UINT logicalHeight;
        CefRefPtr<CefBrowser> browser;
        Surface surface, popup;
        CefRect popupRect;
        bool hidden{ true }, loaded{}, closing{}, popupShown{};
        RevealState reveal;
        LoadState loadState;
        std::uint64_t paintSerial{}, publishedPaintSerial{};
        FrameSchedule::Clock::time_point lastPaint{};
        int order{};
        CefMouseEvent mouse;
        UINT mouseButtons{}; // Pipe button bits, also used by Input.dispatchMouseEvent.
        std::set<UINT> keys;
        browser::PendingMessages pendingWeb;
        bool webMessagesReady{};
        browser::PageMessageGate pageGate;
        int clickCount{}, clickButton{ -1 }, clickX{}, clickY{};
        ULONGLONG clickAt{};
        UINT cursor{32512};
        double Scale() const;
        bool Trusted(const CefString& url) const;
        bool AllowedDocument(const CefString& url, bool child = false) const;
        bool CurrentMainFrame(CefRefPtr<CefFrame> frame) const;
        void SendMouse(const msg::Mouse& event);
        void ReleaseInput();
        void ClearSurfaces();
        void ResetDocument(bool clearSurfaces);
        void Reveal();
        void InvalidateForReveal();
        void Deliver(std::string payload);
        void EnableWebMessages();
        CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
        CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
        CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
        CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
        CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
        CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
        CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
        CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }
        CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
        CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
        void OnAfterCreated(CefRefPtr<CefBrowser> value) override { browser = value; }
        void OnBeforeClose(CefRefPtr<CefBrowser>) override;
        bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&,
            cef_window_open_disposition_t, bool, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&,
            CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override;
        void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override;
        bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) override;
        bool GetScreenPoint(CefRefPtr<CefBrowser>, int x, int y, int& screenX, int& screenY) override;
        void OnPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList&, const void*, int, int) override;
        void OnAcceleratedPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&, const CefAcceleratedPaintInfo& info) override;
        void OnPopupShow(CefRefPtr<CefBrowser>, bool show) override;
        void OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect) override;
        void OnLoadStart(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, TransitionType) override;
        void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status) override;
        void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text, const CefString& url) override;
        bool OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool, bool) override
        { return !AllowedDocument(request->GetURL(), frame && !frame->IsMain()); }
        CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
            CefRefPtr<CefRequest> request, bool, bool, const CefString&, bool& disableDefault) override;
        ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
            CefRefPtr<CefCallback>) override
        { return browser::IsAllowedViewResourceUri(request->GetURL().ToWString(), browser::kViewHost) ? RV_CONTINUE : RV_CANCEL; }
        void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus status, int code, const CefString& text) override;
        bool OnRenderProcessUnresponsive(CefRefPtr<CefBrowser>, CefRefPtr<CefUnresponsiveProcessCallback> callback) override
        { callback->Terminate(); return true; }
        bool OnProcessMessageReceived(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefProcessId source,
            CefRefPtr<CefProcessMessage> message) override;
        bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&) override;
        bool OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t level, const CefString& message, const CefString&, int) override;
        void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel> model) override
        { model->Clear(); }
        bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType, const CefString&, const CefString&,
            CefRefPtr<CefJSDialogCallback>, bool& suppress) override { suppress = true; return false; }
        bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString&, bool, CefRefPtr<CefJSDialogCallback> callback) override
        { callback->Continue(true, ""); return true; }
        bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode, const CefString&, const CefString&,
            const std::vector<CefString>&, const std::vector<CefString>&, const std::vector<CefString>&,
            CefRefPtr<CefFileDialogCallback> callback) override { callback->Cancel(); return true; }
        bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&) override { return false; }
        bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&,
            uint32_t, CefRefPtr<CefMediaAccessCallback> callback) override
        { callback->Cancel(); return true; }
        bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString&,
            uint32_t, CefRefPtr<CefPermissionPromptCallback> callback) override
        { callback->Continue(CEF_PERMISSION_RESULT_DENY); return true; }
        bool GetAuthCredentials(CefRefPtr<CefBrowser>, const CefString&, bool, const CefString&, int,
            const CefString&, const CefString&, CefRefPtr<CefAuthCallback>) override { return false; }
        bool OnCertificateError(CefRefPtr<CefBrowser>, cef_errorcode_t, const CefString&,
            CefRefPtr<CefSSLInfo>, CefRefPtr<CefCallback>) override { return false; }
        bool OnSelectClientCertificate(CefRefPtr<CefBrowser>, bool, const CefString&, int,
            const X509CertificateList&, CefRefPtr<CefSelectClientCertificateCallback> callback) override
        { callback->Select(nullptr); return true; }
        void OnProtocolExecution(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>,
            bool& allowOS) override { allowOS = false; }
    private:
        IMPLEMENT_REFCOUNTING(View);
    };

    class Host
    {
    public:
        static constexpr std::size_t kMaxGameMessages = 512, kGameMessagesPerDrain = 128;
        static constexpr std::chrono::milliseconds kTransportDrain{ 250 };
        Graphics graphics;
        msg::Init init;
        HANDLE game{};
        std::ofstream log;
        std::map<std::string, CefRefPtr<View>> views;
        std::vector<CefRefPtr<View>> retiring;
        std::string inputTarget;
        UINT width{ 1 }, height{ 1 }, viewportWidth{ 1 }, viewportHeight{ 1 };
        HWND gameWindow{};
        std::uint64_t epoch{}, revealSerial{};
        std::atomic_bool initialized{};
        bool stopping{}, focus{}, windowActive{}, pointerEnabled{};
        std::atomic_bool messageTaskQueued{};
        std::shared_ptr<std::atomic_bool> tasksAlive = std::make_shared<std::atomic_bool>(true);
        // Repeated state coalesces at the tail; outbound writes never run on the UI thread.
        browser::HostTransport transport{ kMaxGameMessages, {
            .onWake = [this] { QueueMessages(); },
            // The writer starts before CefInitialize. Maintenance observes an earlier disconnect on startup.
            .onWriteFailed = [this] { if (initialized.load()) QueueMessages(); },
        } };
        FrameSchedule output;
        FrameTimer frameTimer;
        ULONGLONG closeDeadline{};
        int exitCode{};

        ~Host() { tasksAlive->store(false); frameTimer.Stop(); transport.Stop(kTransportDrain); if (game) CloseHandle(game); }
        void Post(std::function<void()> work, std::int64_t delay = 0)
        {
            auto alive = tasksAlive;
            if (!alive->load()) return;
            auto task = CefRefPtr<Task>(new Task([this, alive, work = std::move(work)] {
                if (!alive->load()) return;
                try { work(); }
                catch (const GraphicsError& error) { GraphicsFailure(error); }
                catch (const std::exception& error) { Fatal("cef-host", E_FAIL, error.what()); }
            }));
            const bool posted = delay > 0 ? CefPostDelayedTask(TID_UI, task, delay) : CefPostTask(TID_UI, task);
            // No event can recover a helper whose UI task runner rejects work.
            if (!posted && alive->load()) TerminateProcess(GetCurrentProcess(), 13);
        }
        void QueueMessages()
        {
            if (!messageTaskQueued.exchange(true)) Post([this] { DrainMessages(); });
        }
        bool ScheduleFrame(bool coalesce = false)
        {
            const auto delay = output.Queue(FrameSchedule::Clock::now(), coalesce);
            if (!delay) return false;
            if (*delay > FrameSchedule::Clock::duration::zero()) {
                if (!frameTimer.Arm(*delay)) Fatal("cef-timer", HRESULT_FROM_WIN32(GetLastError()), "Cannot arm CEF frame timer");
            }
            else Post([this] { FrameReady(); });
            return true;
        }
        void FrameReady()
        {
            if (!output.Woke()) return;
            if (output.Remaining(FrameSchedule::Clock::now()) > FrameSchedule::Clock::duration::zero()) ScheduleFrame();
            else Compose();
        }
        void MarkDirty() { output.Invalidate(); ScheduleFrame(); }
        bool Send(const json& value, std::unique_ptr<browser::PipeWriter::HandleBatch> handles = {})
        {
            return SendWire(Json::Dump(value), std::move(handles));
        }
        bool SendWire(std::string wire, std::unique_ptr<browser::PipeWriter::HandleBatch> handles)
        {
            return transport.SendWire(std::move(wire), std::move(handles)) == browser::PipeWriter::Result::Queued;
        }
        void Log(std::string text)
        {
            log << text << '\n'; log.flush();
            Send(msg::ToJson(msg::Log{ .text = std::move(text) }));
        }
        void Fatal(std::string stage, HRESULT code, std::string text)
        {
            if (stopping) return;
            log << stage << ": " << text << " (" << std::hex << static_cast<UINT>(code) << ")\n"; log.flush();
            Send(msg::ToJson(msg::Fatal{ .stage = std::move(stage), .description = std::move(text), .code = static_cast<UINT>(code) }));
            exitCode = 10;
            Stop();
        }
        void GraphicsFailure(const GraphicsError& error)
        {
            Fatal("cef-graphics", error.code, error.what());
            // Do not return a borrowed CEF texture to its pool with an unproven in-flight read.
            if (error.borrowedCopyPending) { transport.Stop(kTransportDrain); TerminateProcess(GetCurrentProcess(), 11); }
        }
        View* Input()
        {
            const auto found = views.find(inputTarget);
            return found != views.end() && found->second->browser && !found->second->hidden &&
                found->second->loaded && !found->second->closing
                ? found->second.get() : nullptr;
        }
        void ReconcileFocus()
        {
            auto* target = Input();
            for (auto& [id, view] : views) {
                if (!view->browser) continue;
                const bool active = view.get() == target && focus && windowActive;
                if (!active) view->ReleaseInput();
                view->browser->GetHost()->SetFocus(active);
            }
        }
        void Stop()
        {
            if (stopping) return;
            stopping = true;
            output.Stop();
            closeDeadline = GetTickCount64() + 5000;
            for (auto& [id, view] : views) {
                view->ReleaseInput(); view->closing = true;
                if (view->browser) {
                    view->browser->GetHost()->CloseDevTools();
                    view->browser->GetHost()->CloseBrowser(true);
                }
            }
            if (!initialized) return;
            Post([this] { CheckShutdown(); });
            Post([this] { CheckShutdown(true); }, 5000);
        }
        void StartBrowser()
        {
            if (stopping) return;
            Post([this] { if (!stopping) transport.StartReader(); });
        }
        void Navigate(const msg::Navigate& nav)
        {
            if (!OSFUI::Ids::IsValidQualifiedViewId(nav.id)) { Fatal("cef-navigation", E_INVALIDARG, "Invalid view ID"); return; }
            const auto found = views.find(nav.id);
            if (found != views.end() && (found->second->legacy != nav.legacy || found->second->prisma != nav.prisma)) {
                Fatal("cef-navigation", E_ACCESSDENIED, "Cannot change this view's trust role"); return;
            }
            std::string entry = nav.entry;
            std::ranges::replace(entry, '\\', '/');
            while (!entry.empty() && entry.front() == '/') entry.erase(entry.begin());
            const auto url = nav.prisma
                ? ("https://osfui.example/" + entry)
                : ("https://osfui.example/" + nav.id + "/" + entry);
            const bool allowed = nav.prisma
                ? browser::IsHttpsUriForHost(ToWide(url), browser::kViewHost)
                : browser::IsAllowedContentDocument(ToWide(url),
                    ToWide(OSFUI::Ids::ModOf(nav.id)), ToWide(ViewName(nav.id)));
            if (!allowed) {
                Send(msg::ToJson(msg::LoadEvent{ .view = nav.id, .failed = true,
                    .description = "Navigation blocked by content policy", .code = E_ACCESSDENIED }));
                return;
            }
            auto view = found != views.end() ? found->second : CefRefPtr<View>(new View(*this, nav,
                std::filesystem::path(ToWide((nav.legacy || nav.prisma) ? init.legacyViewsPath : init.viewsPath))));
            view->pendingWeb.BeginNavigation();
            if (view->browser) {
                view->ResetDocument(true);
                if (auto frame = view->browser->GetMainFrame()) frame->LoadURL(url);
                else {
                    view->pendingWeb.Discard();
                    Send(msg::ToJson(msg::LoadEvent{ .view = nav.id, .failed = true, .url = url,
                        .description = "CEF main frame is unavailable for navigation", .code = E_UNEXPECTED }));
                }
                return;
            }
            CefWindowInfo window;
            window.SetAsWindowless(gameWindow);
            window.shared_texture_enabled = true;
            CefBrowserSettings settings;
            settings.windowless_frame_rate = 60;
            settings.background_color = CefColorSetARGB(0, 0, 0, 0);
            auto extra = CefDictionaryValue::Create();
            extra->SetString("view", nav.id); extra->SetBool("legacy", nav.legacy);
            extra->SetBool("prisma", nav.prisma);
            extra->SetBool("devMode", init.devMode);
            if (found == views.end()) views.emplace(nav.id, view);
            auto browser = CefBrowserHost::CreateBrowserSync(window, view, url, settings, extra, nullptr);
            if (!browser) { views.erase(nav.id); Fatal("cef-browser", E_FAIL, "CEF browser creation failed: " + nav.id); return; }
            // Hidden documents may load and receive bridge messages without
            // allocating/copying full-size paint surfaces until they are shown.
            browser->GetHost()->WasHidden(view->hidden);
            browser->GetHost()->SetFocus(false);
        }
        void InvalidateGeometry()
        {
            MarkDirty();
            for (auto& [id, view] : views) {
                view->ReleaseInput(); view->ClearSurfaces();
                if (!view->browser) continue;
                view->browser->GetHost()->NotifyScreenInfoChanged();
                view->browser->GetHost()->WasResized();
                if (!view->hidden) view->Reveal();
            }
        }
        void Mouse(const msg::Mouse& event)
        {
            if (!focus || !windowActive || !pointerEnabled) return;
            auto* view = Input();
            if (!view || view->hidden || !view->loaded || view->closing) return;
            view->mouse.x = static_cast<int>(std::floor(event.x / view->Scale()));
            view->mouse.y = static_cast<int>(std::floor(event.y / view->Scale()));
            view->SendMouse(event);
        }
        void Keyboard(const msg::Keyboard& key)
        {
            auto* view = Input();
            if (!view || !focus || !windowActive) return;
            CefKeyEvent event;
            event.type = key.down ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
            event.windows_key_code = static_cast<int>(key.vk);
            event.native_key_code = static_cast<int>(MapVirtualKeyW(key.vk, MAPVK_VK_TO_VSC) << 16);
            if (key.location == 2 || key.vk == VK_LEFT || key.vk == VK_RIGHT || key.vk == VK_UP || key.vk == VK_DOWN ||
                key.vk == VK_HOME || key.vk == VK_END || key.vk == VK_INSERT || key.vk == VK_DELETE || key.vk == VK_PRIOR || key.vk == VK_NEXT)
                event.native_key_code |= 1 << 24;
            event.is_system_key = key.system;
            event.modifiers = ((key.modifiers & 1) ? EVENTFLAG_ALT_DOWN : 0) |
                ((key.modifiers & 2) ? EVENTFLAG_CONTROL_DOWN : 0) |
                ((key.modifiers & 4) ? EVENTFLAG_COMMAND_DOWN : 0) |
                ((key.modifiers & 8) ? EVENTFLAG_SHIFT_DOWN : 0) |
                (key.keypad ? EVENTFLAG_IS_KEY_PAD : 0) |
                (key.location == 1 ? EVENTFLAG_IS_LEFT : key.location == 2 ? EVENTFLAG_IS_RIGHT : 0) |
                (key.repeat ? EVENTFLAG_IS_REPEAT : 0);
            if (key.down) view->keys.insert(key.vk); else view->keys.erase(key.vk);
            view->browser->GetHost()->SendKeyEvent(event);
        }
        void Text(const msg::TextInput& text)
        {
            auto* view = Input();
            if (!view || !focus || !windowActive) return;
            auto browser = view->browser->GetHost();
            const auto wide = ToWide(text.text);
            if (text.kind == "composition") {
                CefCompositionUnderline underline;
                underline.range = CefRange(0, static_cast<UINT>(wide.size()));
                const auto cursor = (std::min)(text.cursor, static_cast<UINT>(wide.size()));
                browser->ImeSetComposition(wide, { underline }, CefRange(UINT_MAX, UINT_MAX), CefRange(cursor, cursor));
            } else if (text.kind == "commit") browser->ImeCommitText(wide, CefRange(UINT_MAX, UINT_MAX), 0);
            else if (text.kind == "cancel") browser->ImeCancelComposition();
            else if (text.kind == "char") for (wchar_t ch : wide) {
                CefKeyEvent event; event.type = KEYEVENT_CHAR; event.windows_key_code = ch;
                event.character = event.unmodified_character = ch;
                browser->SendKeyEvent(event);
            }
        }
        void Handle(const json& raw)
        {
            const auto type = Json::Get(raw, "type", "");
            if (type == msg::Init::kType) return; // consumed before CefInitialize
            if (type == msg::SetSession::kType) {
                init.session = msg::FromJson<msg::SetSession>(raw).session;
                for (auto& [id, view] : views) {
                    auto marker = view->pendingWeb.BeginSession(init.session);
                    if (!view->pendingWeb.AwaitingCommit()) view->Deliver(std::move(marker));
                }
                return;
            }
            if (type == msg::Navigate::kType) { Navigate(msg::FromJson<msg::Navigate>(raw)); return; }
            if (type == msg::Resize::kType) {
                const auto value = msg::FromJson<msg::Resize>(raw);
                width = (std::max)(1u, value.width); height = (std::max)(1u, value.height);
                output.Unblock(); MarkDirty(); return;
            }
            if (type == msg::Viewport::kType) {
                const auto value = msg::FromJson<msg::Viewport>(raw);
                epoch = value.presentationEpoch;
                viewportWidth = (std::max)(1u, value.width); viewportHeight = (std::max)(1u, value.height);
                InvalidateGeometry(); return;
            }
            if (type == msg::UseSharedMemory::kType) {
                graphics.SwitchToSharedMemory();
                output.Unblock(); MarkDirty(); return;
            }
            if (type == msg::FrameAck::kType) {
                const auto value = msg::FromJson<msg::FrameAck>(raw);
                graphics.Acknowledge(value.slot, value.serial);
                output.Unblock(); ScheduleFrame(); return;
            }
            if (type == msg::GameWindow::kType) {
                gameWindow = reinterpret_cast<HWND>(msg::FromJson<msg::GameWindow>(raw).hwnd);
                for (auto& [id, view] : views) if (view->browser) view->browser->GetHost()->NotifyScreenInfoChanged();
                return;
            }
            if (type == msg::PointerInput::kType) {
                pointerEnabled = msg::FromJson<msg::PointerInput>(raw).enabled;
                if (!pointerEnabled) for (auto& [id, view] : views) view->ReleaseInput();
                return;
            }
            if (type == msg::Focus::kType) { focus = msg::FromJson<msg::Focus>(raw).focused; ReconcileFocus(); return; }
            if (type == msg::WindowActive::kType) { windowActive = msg::FromJson<msg::WindowActive>(raw).active; ReconcileFocus(); return; }
            if (type == msg::Mouse::kType) { Mouse(msg::FromJson<msg::Mouse>(raw)); return; }
            if (type == msg::Keyboard::kType) { Keyboard(msg::FromJson<msg::Keyboard>(raw)); return; }
            if (type == msg::TextInput::kType) { Text(msg::FromJson<msg::TextInput>(raw)); return; }
            const auto found = views.find(Json::Get(raw, "view", ""));
            if (found == views.end()) return;
            auto view = found->second; // close callbacks may erase the map entry
            if (type == msg::SetHidden::kType) {
                const auto value = msg::FromJson<msg::SetHidden>(raw);
                epoch = value.presentationEpoch;
                const bool wasHidden = view->hidden;
                view->hidden = value.hidden;
                if (view->hidden) {
                    view->ReleaseInput();
                    if (view->browser) view->browser->GetHost()->WasHidden(true);
                    view->ClearSurfaces(); view->lastPaint = {}; view->reveal.Reset();
                    graphics.Trim();
                }
                else if (wasHidden) {
                    if (view->browser) view->browser->GetHost()->WasHidden(false);
                    view->Reveal();
                }
                MarkDirty(); ReconcileFocus();
            } else if (type == msg::SetOrder::kType) {
                const int order = msg::FromJson<msg::SetOrder>(raw).order;
                if (view->order != order) { view->order = order; MarkDirty(); }
            }
            else if (type == msg::SetInputTarget::kType) { inputTarget = view->id; ReconcileFocus(); }
            else if (type == msg::PostWeb::kType) view->Deliver(msg::FromJson<msg::PostWeb>(raw).json);
            else if (type == msg::Back::kType) {
                const auto value = msg::FromJson<msg::Back>(raw);
                if (value.session != init.session) return;
                if (view->popupShown && view->browser) {
                    CefKeyEvent escape; escape.windows_key_code = VK_ESCAPE;
                    escape.type = KEYEVENT_RAWKEYDOWN; view->browser->GetHost()->SendKeyEvent(escape);
                    escape.type = KEYEVENT_KEYUP; view->browser->GetHost()->SendKeyEvent(escape);
                } else Send(msg::ToJson(msg::BackUnhandled{ .view = view->id, .presentationEpoch = value.presentationEpoch, .session = value.session }));
            } else if (type == msg::DestroyView::kType) {
                view->ReleaseInput(); view->closing = true; view->hidden = true;
                view->ClearSurfaces();
                retiring.push_back(view); views.erase(found);
                if (view->browser) {
                    view->browser->GetHost()->CloseDevTools();
                    view->browser->GetHost()->CloseBrowser(true);
                }
                graphics.Trim();
                MarkDirty();
            } else if (type == msg::OpenDevTools::kType && (init.devMode || view->prisma) && view->browser) {
                // Explicit developer action; never invoked by page-requested window.open.
                CefWindowInfo window; window.SetAsPopup(gameWindow, "OSF UI CEF DevTools");
                view->browser->GetHost()->ShowDevTools(window, nullptr, CefBrowserSettings{}, CefPoint{});
            }
        }
#include "HostComposition.inl"
        void CheckConnection()
        {
            if (transport.TakeQueueOverflow())
                Fatal("host-connection", E_OUTOFMEMORY, "CEF incoming pipe queue exceeded " +
                    std::to_string(kMaxGameMessages) + " messages; restarting helper");
            if (transport.Disconnected()) Stop();
        }
        void DrainMessages()
        {
            CheckConnection();
            browser::BoundedQueue<json>::Item item;
            for (std::size_t count = 0; !stopping && count < kGameMessagesPerDrain && transport.TryPop(item); ++count)
                Handle(item.value);
            // Clear before checking the tail: arrivals on either side of this
            // boundary must schedule a task, including batches larger than 128.
            messageTaskQueued.store(false);
            if (!stopping && (transport.PendingInbound() != 0 || transport.Disconnected())) QueueMessages();
            ScheduleFrame();
        }
        void CheckShutdown(bool deadlineTask = false)
        {
            std::erase_if(retiring, [](const auto& view) { return !view->browser; });
            if (stopping) {
                const bool open = std::any_of(views.begin(), views.end(), [](const auto& item) { return item.second->browser != nullptr; }) ||
                    std::any_of(retiring.begin(), retiring.end(), [](const auto& view) { return view->browser != nullptr; });
                if (!open) { tasksAlive->store(false); CefQuitMessageLoop(); return; }
                const auto now = GetTickCount64();
                if (now >= closeDeadline) {
                    log << "CEF shutdown timed out; terminating this helper without premature CefShutdown\n"; log.flush();
                    TerminateProcess(GetCurrentProcess(), 12);
                }
                if (deadlineTask) Post([this] { CheckShutdown(true); }, closeDeadline - now + 1);
            }
        }
        void Maintenance()
        {
            CheckConnection();
            if (WaitForSingleObject(game, 0) != WAIT_TIMEOUT) Stop();
            if (!stopping) {
                Send(msg::ToJson(msg::Heartbeat{}));
                Post([this] { Maintenance(); }, browser::kHeartbeatIntervalMs);
            }
        }
    };

    View::View(Host& host, const msg::Navigate& nav, std::filesystem::path assets) :
        owner(host), id(nav.id), root(std::move(assets)), legacy(nav.legacy), prisma(nav.prisma),
        logicalHeight(nav.prisma ? nav.logicalHeight : (std::max)(1u, nav.logicalHeight)) {}
    double View::Scale() const { return logicalHeight == 0 ? 1.0 : static_cast<double>(owner.viewportHeight) / logicalHeight; }
    bool View::Trusted(const CefString& url) const
    { return IsTrustedDocument(url, id, prisma); }
    bool View::AllowedDocument(const CefString& url, bool child) const
    {
        if (prisma) {
            return browser::IsHttpsUriForHost(url.ToWString(), browser::kViewHost) ||
                (child && browser::IsAllowedBlankFrameUri(url.ToWString()));
        }
        return browser::IsAllowedContentDocument(url.ToWString(),
            ToWide(OSFUI::Ids::ModOf(id)), ToWide(ViewName(id)), child);
    }
    bool View::OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&,
        cef_window_open_disposition_t, bool, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&,
        CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*)
    { return true; }
    void View::OnBeforeClose(CefRefPtr<CefBrowser>)
    {
        browser = nullptr;
        loaded = webMessagesReady = false;
        pendingWeb.Discard();
        ClearSurfaces();
        if (!closing) {
            // A document can close its own windowless browser. Keep the game's view
            // and presentation state for the retry, and compose ready siblings meanwhile.
            keys.clear(); mouseButtons = 0; clickCount = 0; clickButton = -1;
            reveal.Reset(); loadState = {};
            owner.MarkDirty();
            owner.Send(msg::ToJson(msg::LoadEvent{ .view = id, .failed = true,
                .description = "CEF browser closed unexpectedly", .code = E_UNEXPECTED }));
        }
        owner.Post([host = &owner] { host->CheckShutdown(); });
    }
    void View::GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect)
    {
        rect = CefRect(0,0,(std::max)(1,static_cast<int>(std::lround(owner.viewportWidth / Scale()))),
            (std::max)(1,static_cast<int>(std::lround(owner.viewportHeight / Scale()))));
    }
    bool View::GetScreenInfo(CefRefPtr<CefBrowser> b, CefScreenInfo& info)
    {
        info.device_scale_factor = static_cast<float>(Scale());
        CefRect rect;
        GetViewRect(b, rect); info.rect = info.available_rect = rect;
        info.depth = 32; info.depth_per_component = 8;
        return true;
    }
    bool View::GetScreenPoint(CefRefPtr<CefBrowser>, int x, int y, int& screenX, int& screenY)
    {
        POINT position{ static_cast<LONG>((static_cast<double>(owner.width) - owner.viewportWidth) / 2 + x * Scale()),
            static_cast<LONG>((static_cast<double>(owner.height) - owner.viewportHeight) / 2 + y * Scale()) };
        if (owner.gameWindow) ClientToScreen(owner.gameWindow, &position);
        screenX = position.x; screenY = position.y; return true;
    }
    void View::OnPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList&, const void*, int, int)
    { owner.Fatal("cef-paint", E_NOTIMPL, "CEF supplied software pixels; this prototype requires accelerated OSR"); }
    void View::OnAcceleratedPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList& dirtyRects, const CefAcceleratedPaintInfo& info)
    {
        if (closing || hidden || owner.stopping) return;
        try {
            const auto& rect = info.extra.visible_rect;
            const PaintRect visible{ rect.x, rect.y, rect.width, rect.height };
            const auto counter = info.extra.has_capture_counter ? std::optional<std::uint64_t>(info.extra.capture_counter) : std::nullopt;
            auto& target = type == PET_POPUP ? popup : surface;
            const auto copy = target.damage.Select(visible, dirtyRects, counter);
            owner.graphics.CopyPaint(info.shared_texture_handle, visible, copy, target);
            target.damage.Copied(visible, counter);
            if (type == PET_VIEW) { ++paintSerial; lastPaint = FrameSchedule::Clock::now(); }
            if (type == PET_VIEW) reveal.Painted();
            if (!hidden && (type == PET_VIEW || popupShown)) owner.MarkDirty();
        } catch (const GraphicsError& error) { owner.GraphicsFailure(error); }
    }
    void View::OnPopupShow(CefRefPtr<CefBrowser>, bool show)
    { popupShown = show; if (!show) popup.Clear(); if (!hidden) owner.MarkDirty(); }
    void View::OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect)
    { popupRect = rect; if (!hidden && popupShown) owner.MarkDirty(); }
    void View::SendMouse(const msg::Mouse& event)
    {
        if (!browser) return;
        auto host = browser->GetHost();
        const bool button = event.kind == "button";
        const bool move = event.kind == "move";
        if (!button && !move && event.kind != "wheel") return;
        auto buttons = mouseButtons;
        if (button) {
            if (event.button < 0 || event.button >= std::ssize(kCdpButtons)) return;
            const UINT bit = 1u << event.button;
            if ((bit & kSideButtons) && !event.down && !(buttons & bit)) return;
            buttons = event.down ? buttons | bit : buttons & ~bit;
            if (event.down) {
                const auto now = GetTickCount64();
                const bool consecutive = clickButton == event.button && now - clickAt <= GetDoubleClickTime() &&
                    std::abs(event.x - clickX) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                    std::abs(event.y - clickY) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
                clickCount = consecutive && clickCount < 3 ? clickCount + 1 : 1;
                clickAt = now; clickButton = event.button; clickX = event.x; clickY = event.y;
            }
        }
        // CEF's OSR mouse API only represents three buttons. Use Chromium's input
        // protocol for the whole chord so moves and other clicks see the held side buttons.
        if ((mouseButtons | buttons) & kSideButtons) {
            auto params = CefDictionaryValue::Create();
            params->SetInt("x", mouse.x);
            params->SetInt("y", mouse.y);
            params->SetInt("buttons", buttons);
            params->SetInt("modifiers", ((event.modifiers & MK_SHIFT) ? 8 : 0) | ((event.modifiers & MK_CONTROL) ? 2 : 0));
            if (button) {
                params->SetString("type", event.down ? "mousePressed" : "mouseReleased");
                params->SetString("button", kCdpButtons[event.button]);
                params->SetInt("clickCount", (std::max)(1, clickCount));
            } else if (move) {
                params->SetString("type", "mouseMoved");
            } else {
                params->SetString("type", "mouseWheel");
                params->SetInt("deltaX", 0);
                params->SetDouble("deltaY", -static_cast<double>(event.wheel));
            }
            if (!host->ExecuteDevToolsMethod(0, "Input.dispatchMouseEvent", params)) {
                owner.Log("Could not forward mouse input to " + id);
                return;
            }
        } else {
            mouse.modifiers = ((event.modifiers & MK_SHIFT) ? EVENTFLAG_SHIFT_DOWN : 0) |
                ((event.modifiers & MK_CONTROL) ? EVENTFLAG_CONTROL_DOWN : 0);
            for (int i = 0; i < std::ssize(kMouseButtonFlags); ++i)
                if (buttons & (1u << i)) mouse.modifiers |= kMouseButtonFlags[i];
            if (button) host->SendMouseClickEvent(mouse, kMouseButtons[event.button], !event.down, (std::max)(1, clickCount));
            else if (move) host->SendMouseMoveEvent(mouse, false);
            else host->SendMouseWheelEvent(mouse, 0, event.wheel);
        }
        mouseButtons = buttons;
    }
    void View::ReleaseInput()
    {
        if (!browser) return;
        auto host = browser->GetHost();
        for (int i = 0; i < std::ssize(kCdpButtons); ++i) if (mouseButtons & (1u << i)) {
            SendMouse({ .kind = "button", .button = i, .down = false });
        }
        mouseButtons = 0;
        for (const auto key : keys) {
            CefKeyEvent event; event.type = KEYEVENT_KEYUP; event.windows_key_code = static_cast<int>(key);
            host->SendKeyEvent(event);
        }
        keys.clear(); clickCount = 0; clickButton = -1;
        host->ImeCancelComposition(); host->SendCaptureLostEvent();
    }
    void View::ClearSurfaces() { surface.Clear(); popup.Clear(); popupShown = false; }
    // Forget the current document's input, load, bridge and reveal state. Painted
    // pixels survive a commit or failure in place; a new navigation or lost renderer drops them.
    void View::ResetDocument(bool clearSurfaces)
    {
        ReleaseInput(); loaded = webMessagesReady = false; reveal.Reset(); popupShown = false;
        if (clearSurfaces) ClearSurfaces();
        owner.MarkDirty();
    }
    void View::Reveal()
    {
        reveal.Begin(++owner.revealSerial);
        if (!loaded || hidden || !browser) return;
        auto frame = browser->GetMainFrame();
        if (!frame) return;
        frame->ExecuteJavaScript(
            "requestAnimationFrame(()=>requestAnimationFrame(()=>window.__osfCefReveal?.('" + std::to_string(reveal.Token()) + "')))",
            frame->GetURL(), 0);
    }
    void View::InvalidateForReveal()
    {
        if (!browser) return;
        browser->GetHost()->Invalidate(PET_VIEW);
        // A refresh immediately after the show paint can produce no further
        // callback. A static page has no later paint to open the reveal gate.
        // Retry once after two 60 Hz periods, without accepting pre-reveal
        // pixels or polling an idle document.
        const auto token = reveal.Token();
        owner.Post([view = CefRefPtr<View>(this), token] {
            if (view->browser && !view->closing && !view->hidden && view->loaded &&
                view->reveal.NeedsRefresh(token)) view->browser->GetHost()->Invalidate(PET_VIEW);
        }, 34);
    }
    void View::Deliver(std::string payload)
    {
        if (!webMessagesReady || !browser) {
            if (pendingWeb.Push(std::move(payload)) == browser::PendingMessages::PushResult::FirstDrop)
                owner.Log("view '" + id + "': pending web messages exceeded the 64-message/8-MiB cap; dropping oldest");
            return;
        }
        auto frame = browser->GetMainFrame();
        if (!frame) return;
        auto message = CefProcessMessage::Create("osfui.receive");
        message->GetArgumentList()->SetString(0, payload);
        frame->SendProcessMessage(PID_RENDERER, message);
    }
    void View::EnableWebMessages()
    {
        if (pendingWeb.AwaitingCommit() || std::exchange(webMessagesReady, true)) return;
        auto messages = pendingWeb.Take();
        for (auto& message : messages) Deliver(std::move(message));
    }
    bool View::CurrentMainFrame(CefRefPtr<CefFrame> frame) const
    {
        auto main = browser ? browser->GetMainFrame() : nullptr;
        return !closing && main && frame && frame->IsMain() && frame->IsValid() &&
            main->GetIdentifier() == frame->GetIdentifier();
    }
    void View::OnLoadStart(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, TransitionType)
    {
        if (!CurrentMainFrame(frame)) return;
        loadState.Start(frame->GetIdentifier().ToString());
        pendingWeb.CommitNavigation();
        ResetDocument(false);
    }
    void View::OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status)
    {
        if (!CurrentMainFrame(frame)) return;
        // HTTP error pages are still browsable documents, as is the idle blank page.
        const auto completed = loadState.End(frame->GetIdentifier().ToString(),
            status >= 200 && status < 400 && Trusted(frame->GetURL()));
        // A post-commit transport failure has already published its real error.
        // OnLoadEnd must not replace it with success or a generic HTTP result.
        if (!completed) return;
        loaded = *completed;
        owner.Send(msg::ToJson(msg::LoadEvent{ .view = id, .failed = !loaded, .url = frame->GetURL().ToString(),
            .description = loaded ? "" : "CEF document load failed", .code = status }));
        if (!loaded) { webMessagesReady = false; pendingWeb.Discard(); return; }
        EnableWebMessages();
        if (!hidden) Reveal();
        owner.ReconcileFocus();
    }
    void View::OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text, const CefString& url)
    {
        // Pre-commit failures may refer to a provisional frame; only committed
        // start/end callbacks can require the browser's current frame identity.
        if (!frame->IsMain() || code == ERR_ABORTED || closing) return;
        if (owner.init.devMode) owner.Log("CEF navigation error: " + std::to_string(code) +
            "; loading=" + std::to_string(browser && browser->IsLoading()) + "; text=" + text.ToString());
        loadState.Fail(frame->GetIdentifier().ToString());
        pendingWeb.Discard();
        ResetDocument(false);
        owner.Send(msg::ToJson(msg::LoadEvent{ .view = id, .failed = true, .url = url.ToString(),
            .description = DescribeLoadError(code, text.ToString()), .code = code }));
    }
    class LocalResource final : public CefResourceHandler
    {
    public:
        LocalResource(std::filesystem::path file, CefString mime, CefResponse::HeaderMap headers, std::string range) :
            file_(std::move(file)), mime_(std::move(mime)), headers_(std::move(headers)), range_(std::move(range)) {}
        bool Open(CefRefPtr<CefRequest> request, bool& handle, CefRefPtr<CefCallback>) override
        {
            handle = true;
            return stream_.Open(file_, request->GetMethod() == "HEAD", range_);
        }
        void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override
        {
            const auto& range = stream_.response;
            response->SetStatus(range.status);
            response->SetStatusText(range.status == 206 ? "Partial Content" : range.status == 416 ? "Range Not Satisfiable" : "OK");
            response->SetMimeType(mime_);
            headers_.emplace("Accept-Ranges", "bytes");
            headers_.emplace("Content-Length", std::to_string(range.length));
            if (range.status == 206) headers_.emplace("Content-Range", "bytes " + std::to_string(range.offset) + "-" +
                std::to_string(range.offset + range.length - 1) + "/" + std::to_string(stream_.size));
            else if (range.status == 416) headers_.emplace("Content-Range", "bytes */" + std::to_string(stream_.size));
            response->SetHeaderMap(headers_);
            // CEF derives Content-Length from this value, including for HEAD.
            // AssetStream independently suppresses HEAD body reads.
            length = range.length;
        }
        bool Read(void* data, int capacity, int& read, CefRefPtr<CefResourceReadCallback>) override
        { read = stream_.Read(data, capacity); return read > 0; }
        void Cancel() override {}
    private:
        const std::filesystem::path file_;
        const CefString mime_;
        CefResponse::HeaderMap headers_;
        const std::string range_;
        AssetStream stream_;
        IMPLEMENT_REFCOUNTING(LocalResource);
    };

    // One handler per request keeps the original Range private while the request
    // passes through CEF's loader. That loader otherwise applies a second offset
    // and forces the requested length even for HEAD, If-Range, and clipped ranges.
    class LocalRequest final : public CefResourceRequestHandler
    {
    public:
        LocalRequest(std::filesystem::path root, CefRefPtr<CefRequest> request) : root_(std::move(root)),
            range_(request->GetHeaderByName("If-Range").empty() ? request->GetHeaderByName("Range").ToString() : "") {}
        ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
            CefRefPtr<CefCallback>) override
        {
            if (!browser::IsAllowedViewResourceUri(request->GetURL().ToWString(), browser::kViewHost)) return RV_CANCEL;
            CefRequest::HeaderMap headers;
            request->GetHeaderMap(headers);
            std::erase_if(headers, [](const auto& header) { return _stricmp(header.first.ToString().c_str(), "Range") == 0; });
            request->SetHeaderMap(headers);
            return RV_CONTINUE;
        }
        CefRefPtr<CefResourceHandler> GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request) override;
    private:
        const std::filesystem::path root_;
        const std::string range_;
        IMPLEMENT_REFCOUNTING(LocalRequest);
    };

    CefRefPtr<CefResourceRequestHandler> View::GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
        CefRefPtr<CefRequest> request, bool, bool, const CefString&, bool& disableDefault)
    {
        disableDefault = !browser::IsInMemoryViewResourceUri(request->GetURL().ToWString(), browser::kViewHost);
        const auto uri = browser::ParseHttpsUri(request->GetURL().ToWString());
        if (uri && uri->host == browser::kViewHost) return new LocalRequest(root, request);
        return this;
    }

    CefRefPtr<CefResourceHandler> LocalRequest::GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request)
    {
        if (request->GetMethod() != "GET" && request->GetMethod() != "HEAD") return nullptr;
        const auto uri = browser::ParseHttpsUri(request->GetURL().ToWString());
        if (!uri || uri->host != browser::kViewHost) return nullptr;
        const auto decoded = CefURIDecode(uri->path, false, static_cast<cef_uri_unescape_rule_t>(UU_NORMAL | UU_SPACES | UU_URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS)).ToWString();
        const auto file = ResolveAsset(root_, decoded);
        if (!file) return nullptr; // default network handling is disabled
        auto extension = file->extension().wstring();
        if (!extension.empty()) extension.erase(0, 1);
        auto mime = CefGetMimeType(extension);
        if (mime.empty()) mime = "application/octet-stream";
        CefResponse::HeaderMap headers;
        headers.emplace("Cache-Control", "no-store");
        headers.emplace("X-Content-Type-Options", "nosniff");
        headers.emplace("Content-Security-Policy", "connect-src https://osfui.example data: blob:; worker-src 'none'; object-src 'none'");
        return new LocalResource(*file, mime, std::move(headers), range_);
    }
    void View::OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus status, int code, const CefString& text)
    {
        pendingWeb.Discard();
        ResetDocument(true);
        owner.Send(msg::ToJson(msg::LoadEvent{ .view = id, .failed = true,
            .description = "CEF renderer terminated (status " + std::to_string(status) + "): " + text.ToString(), .code = code }));
    }
    bool View::OnProcessMessageReceived(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefProcessId source,
        CefRefPtr<CefProcessMessage> message)
    {
        if (source != PID_RENDERER || !CurrentMainFrame(frame) || !Trusted(frame->GetURL())) return false;
        const auto payload = message->GetArgumentList()->GetString(0).ToString();
        const auto admitted = [this](browser::PageMessageGate::Admission admission) {
            if (!admission.warning.empty()) owner.Log("view '" + id + "': " + std::string(admission.warning));
            return admission.accepted;
        };
        if (!admitted(pageGate.AdmitSize(payload.size()))) return true;
        if (message->GetName() == "osfui.post") {
            if (pendingWeb.ConsumeSessionAck(payload)) return true;
            // Reveal replies stay outside the rate window: CEF has no reveal
            // timeout, so a chatty page must not starve its own reveal sentinel.
            if (!admitted(pageGate.AdmitRate(GetTickCount64()))) return true;
            // A trusted document can greet and receive its replay before OnLoadEnd.
            if (!webMessagesReady && msg::IsPageGreeting(payload)) EnableWebMessages();
            owner.SendWire(msg::EncodeWebMessage(id, payload, pendingWeb.Session(owner.init.session)), {});
        } else if (message->GetName() == "osfui.reveal") {
            if (!hidden && loaded && payload == std::to_string(reveal.Token()) && reveal.Sentinel())
                InvalidateForReveal();
        } else if (message->GetName() == "osfui.bridge-error") owner.Fatal("cef-bridge", E_FAIL, payload);
        else return false;
        return true;
    }
    bool View::OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&)
    {
        cursor = 32512; // IDC_ARROW; transport accepts system IDs, not process-local handles
        if (type == CT_IBEAM) cursor = 32513;
        else if (type == CT_HAND) cursor = 32649;
        else if (type == CT_CROSS) cursor = 32515;
        else if (type == CT_WAIT) cursor = 32514;
        else if (type == CT_NONE) cursor = 0;
        else if (type == CT_NOTALLOWED) cursor = 32648;
        else if (type == CT_EASTWESTRESIZE) cursor = 32644;
        else if (type == CT_NORTHSOUTHRESIZE) cursor = 32645;
        if (owner.inputTarget == id)
            owner.Send(msg::ToJson(msg::Cursor{ .id = cursor }));
        return true;
    }
    bool View::OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t level, const CefString& message, const CefString&, int)
    {
        if (owner.init.devMode || prisma) owner.Send(msg::ToJson(msg::Console{ .view = id,
            .json = Json::Dump(json{ { "type", level >= LOGSEVERITY_ERROR ? "error" : level >= LOGSEVERITY_WARNING ? "warning" : "log" },
                { "args", json::array({ json{ { "type", "string" }, { "value", message.ToString() } } }) } }) }));
        return true;
    }
    void Application::OnContextInitialized() {
        if (host) host->Post([value = host] { value->Maintenance(); value->StartBrowser(); });
    }

    int Run(HINSTANCE instance, void* sandbox)
    {
        CefMainArgs args(instance);
        CefRefPtr<Application> app(new Application);
        const int child = CefExecuteProcess(args, app, sandbox);
        if (child >= 0) return child;
        auto command = CefCommandLine::CreateCommandLine();
        command->InitFromString(GetCommandLineW());
        const auto pipeName = command->GetSwitchValue("pipe").ToWString();
        const auto pidText = command->GetSwitchValue("game-pid").ToWString();
        const auto logPath = command->GetSwitchValue("log").ToWString();
        const auto pid = static_cast<DWORD>(wcstoul(pidText.c_str(), nullptr, 10));
        if (pipeName.empty() || !pid || !sandbox) return 1;
        Host host;
        host.log.open(std::filesystem::path(logPath), std::ios::trunc);
        if (!host.transport.Connect(pipeName, 15000, pid)) return 2;
        host.transport.StartWriter();
        host.game = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!host.game) { host.Fatal("cef-init", HRESULT_FROM_WIN32(GetLastError()), "Cannot open game process"); return 3; }
        host.Send(msg::ToJson(msg::Hello{ .protocolVersion = browser::kBrowserHostProtocolVersion, .runtimeVersion = "CEF " CEF_VERSION, .backend = "cef" }));
        std::string initial;
        if (!host.transport.ReadInitialMessage(initial, 10000)) return 4;
        const auto parsed = Json::Parse(initial);
        if (!parsed || Json::Get(*parsed, "type", "") != msg::Init::kType) return 5;
        host.init = msg::FromJson<msg::Init>(*parsed);
        host.width = host.viewportWidth = host.init.width;
        host.height = host.viewportHeight = host.init.height;
        host.gameWindow = reinterpret_cast<HWND>(host.init.topLevelHwnd);
        const std::filesystem::path profile(ToWide(host.init.userDataDir));
        if (!profile.is_absolute() || !host.width || !host.height) return 6;
        std::error_code ec;
        std::filesystem::create_directories(profile, ec);
        if (ec) { host.Fatal("cef-profile", HRESULT_FROM_WIN32(ec.value()), "Cannot create CEF profile"); return 7; }
        try {
            const auto transport = (host.init.preferSharedMemory || win32::IsRunningUnderWine())
                ? browser::TextureRing::Transport::SharedMemory
                : browser::TextureRing::Transport::SharedGpu;
            host.graphics.Initialize({ host.init.adapterLuidLow, static_cast<LONG>(host.init.adapterLuidHigh) }, host.game,
                [&host](std::string wire, std::unique_ptr<browser::PipeWriter::HandleBatch> handles) {
                    return host.SendWire(std::move(wire), std::move(handles));
                }, transport);
        } catch (const GraphicsError& error) { host.GraphicsFailure(error); return 8; }
        CefSettings settings;
        settings.windowless_rendering_enabled = true;
        settings.background_color = CefColorSetARGB(0, 0, 0, 0);
        CefString(&settings.root_cache_path) = profile.wstring();
        CefString(&settings.cache_path) = (profile / "Default").wstring();
        CefString(&settings.log_file) = logPath + L".chromium.log";
        const auto language = browser::LanguageTag::FromGameLanguage(host.init.language);
        if (!language.empty()) CefString(&settings.locale) = language;
        app->host = &host;
        // ANGLE expects signed high-part, unsigned low-part, in decimal.
        // Pass the adapter Graphics actually selected so ANGLE's shared textures match CopyPaint().
        const auto actualLuid = host.graphics.AdapterLuid();
        app->adapterLuid = std::to_string(static_cast<std::int32_t>(actualLuid.HighPart)) + "," +
            std::to_string(actualLuid.LowPart);
        if (!CefInitialize(args, settings, app, sandbox)) return CefGetExitCode();
        host.initialized = true;
        try { host.frameTimer.Start([&host] { host.Post([&host] { host.FrameReady(); }); }); }
        catch (const std::exception& error) { host.Fatal("cef-timer", E_FAIL, error.what()); }
        host.Log("CEF " CEF_VERSION "; accelerated off-screen rendering; sandbox enabled; shared host protocol " +
            std::to_string(browser::kBrowserHostProtocolVersion) +
            (host.graphics.UsesSharedMemory() ? "; shared-memory frame ring (Wine)" : "") +
            "; event-driven messages; coalesced 60 Hz output");
        CefRunMessageLoop();
        host.tasksAlive->store(false);
        host.frameTimer.Stop();
        host.transport.Stop(Host::kTransportDrain); // bounded flush of a final Fatal/Log before CefShutdown
        host.views.clear(); host.retiring.clear();
        CefShutdown();
        app->host = nullptr;
        return host.exitCode;
    }
}

CEF_BOOTSTRAP_EXPORT int RunWinMain(HINSTANCE instance, LPTSTR, int, void* sandbox, cef_version_info_t*)
{
    return osfui::cefhost::Run(instance, sandbox);
}
