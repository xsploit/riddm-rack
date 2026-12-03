#include "web_editor.h"

#include <objbase.h>
#include <WebView2.h>
#include <shlobj.h>
#include <wrl.h>

#include "rhythm_rack.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <utility>

namespace rhythm {
namespace {
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using WideString = std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)>;
constexpr wchar_t webHost[] = L"riddm-rack.local";
constexpr wchar_t editorPage[] = L"https://riddm-rack.local/index.html";

void quote(std::wostream& out,std::wstring_view value) {
    out << L'"';
    for (const auto c : value) {
        switch (c) {
            case L'"': out << L"\\\""; break;
            case L'\\': out << L"\\\\"; break;
            case L'\n': out << L"\\n"; break;
            case L'\r': out << L"\\r"; break;
            case L'\t': out << L"\\t"; break;
            default: if (c >= L' ') out << c; break;
        }
    }
    out << L'"';
}

void fields(std::wostream& out,std::initializer_list<std::pair<std::wstring_view,ParamID>> ids) {
    bool first = true;
    for (const auto& [key,id] : ids) {
        if (!first) out << L',';
        first = false;
        quote(out,key);
        out << L':' << id;
    }
}

bool inEditor(ParamID id) {
    return isExposed(id) && (id < midiWheel || id > midiPanic) && compressorField(id) != CompressorParam::revision;
}

std::filesystem::path assetDirectory(HMODULE module) {
    std::array<wchar_t,32768> path{};
    const auto length = GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    return std::filesystem::path(path.data()).parent_path().parent_path() / L"Resources" / L"WebEditor";
}

std::filesystem::path profileDirectory() {
    PWSTR buffer{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&buffer))) return {};
    const WideString path(buffer,CoTaskMemFree);
    return std::filesystem::path(path.get()) / L"Riddm Rack" / L"WebView2";
}

std::wstring makeConfig() {
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << std::boolalpha << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << LR"({"type":"config","modules":[)";
    for (std::size_t i=0; i<modules.size(); ++i) {
        if (i != 0) out << L',';
        const auto& effect = modules[i];
        out << LR"({"name":)";
        quote(out,effect.name);
        out << LR"(,"power":)" << effect.power << LR"(,"order":)" << effect.order
            << LR"(,"on":)" << (effect.threeWay && effect.power != screamEnabled ? .5f : 1.f)
            << LR"(,"fixed":)" << (effect.order == paramCount);
        if (effect.present != paramCount) out << LR"(,"present":)" << effect.present;
        out << LR"(,"params":[)";
        bool first = true;
        for (const auto range : effect.knobs) {
            for (ParamID id=range.first; range.first != 0 && id<=range.last; ++id) {
                if (!inEditor(id) || id == effect.power) continue;
                if (!first) out << L',';
                first = false;
                out << id;
            }
        }
        out << L"]}";
    }
    out << LR"(],"params":{)";
    const auto defaults = initialState();
    bool first = true;
    for (ParamID id=0; id<rackParamCount; ++id) {
        if (!inEditor(id)) continue;
        if (!first) out << L',';
        first = false;
        const auto steps = stepsFor(id);
        const bool destination = isDestinationControl(id);
        out << L'"' << id << LR"(":{"label":)";
        quote(out,label(id));
        out << LR"(,"steps":)" << steps << LR"(,"defaultValue":)" << defaults[id]
            << LR"(,"destination":)" << destination << LR"(,"bipolar":)" << isBipolar(id)
            << LR"(,"modulatable":)" << isModDestination(id);
        if (const auto target = destinationCode(id); target > 0) out << LR"(,"target":)" << target;
        if (!destination && steps > 0 && steps < 64 && (id < matrixStart || steps == 1)) {
            out << LR"(,"choices":[)";
            for (int choice=0; choice<=steps; ++choice) {
                if (choice > 0) out << L',';
                quote(out,format(id,static_cast<float>(choice)/steps));
            }
            out << L']';
        }
        out << L'}';
    }
    out << LR"(},"sources":[)";
    for (int source=0; source<modSourceCount; ++source) {
        if (source != 0) out << L',';
        out << LR"({"id":)" << source << LR"(,"name":)";
        quote(out,sourceName(source));
        out << L'}';
    }
    out << LR"(],"lfos":[)";
    for (int i=0; i<lfoCount; ++i) {
        if (i != 0) out << L',';
        const auto start = lfoStarts[i];
        const auto option = [i](LfoOption key) { return lfoOption(i,key); };
        out << L'{';
        fields(out,{{L"source",firstLfo+i},{L"ySource",firstLfoY+i},{L"mode",start},{L"shape",start+1},
            {L"sync",start+2},{L"rate",start+3},{L"division",start+4},{L"phase",start+5},
            {L"amount",start+6},{L"destination",start+7},{L"kind",option(LfoOption::kind)},
            {L"direction",option(LfoOption::direction)},{L"delay",option(LfoOption::delay)},
            {L"rise",option(LfoOption::rise)},{L"smooth",option(LfoOption::smooth)},
            {L"loop",option(LfoOption::loop)},{L"loopStart",option(LfoOption::loopStart)},
            {L"rateRange",option(LfoOption::rateRange)},{L"anchor",option(LfoOption::anchor)}});
        for (int axis=0; axis<2; ++axis) {
            out << (axis == 0 ? LR"(,"points":[)" : LR"(,"yPoints":[)");
            for (int p=0; p<lfoPointCount; ++p) {
                if (p != 0) out << L',';
                out << lfoPoint(i,p,axis);
            }
            out << L']';
        }
        out << L'}';
    }
    out << LR"(],"envelopes":[)";
    for (int i=0; i<envelopeCount; ++i) {
        if (i != 0) out << L',';
        const auto start = envelopeStarts[i];
        const auto option = [i](EnvOption key) { return envOption(i,key); };
        out << L'{';
        fields(out,{{L"source",firstEnvelope+i},{L"attack",start},{L"decay",start+1},{L"sustain",start+2},
            {L"release",start+3},{L"amount",start+4},{L"destination",start+5},
            {L"hold",option(EnvOption::hold)},{L"sync",option(EnvOption::sync)},
            {L"attackCurve",option(EnvOption::attackCurve)},{L"decayCurve",option(EnvOption::decayCurve)},
            {L"releaseCurve",option(EnvOption::releaseCurve)},{L"legato",option(EnvOption::legato)}});
        if (i > 0)
            out << LR"(,"levelStart":)" << envelopeLevel(i,false) << LR"(,"levelEnd":)" << envelopeLevel(i,true);
        out << L'}';
    }
    out << LR"(],"macros":[)";
    for (int i=0; i<macroCount; ++i) {
        if (i != 0) out << L',';
        out << L'{';
        fields(out,{{L"source",firstMacro+i},{L"param",macroParam(i)}});
        out << L'}';
    }
    out << LR"(],"matrix":[)";
    constexpr std::array<std::wstring_view,10> keys {L"source",L"destination",L"amount",L"bipolar",L"aux",
        L"invert",L"curve",L"auxCurve",L"output",L"bypass"};
    static_assert(keys.size() == static_cast<std::size_t>(MatrixField::count));
    for (int row=0; row<matrixRows; ++row) {
        if (row != 0) out << L',';
        out << L'{';
        for (std::size_t field=0; field<keys.size(); ++field) {
            if (field != 0) out << L',';
            quote(out,keys[field]);
            out << L':' << matrixParam(row,static_cast<MatrixField>(field));
        }
        out << L'}';
    }
    out << LR"(],"globals":{)";
    fields(out,{{L"mix",rackMix},{L"bypass",rackBypass},{L"latch",noteLatch}});
    out << LR"(},"sourceMax":)" << modSourceCount-1 << LR"(,"destinationDomain":)" << destinationDomain
        << LR"(,"orderMargin":)" << orderMargin << L'}';
    return out.str();
}
}

class WebEditorSurface::Session : public std::enable_shared_from_this<Session> {
public:
    Session(HWND parent,HMODULE module,Controller& editController,float scale)
        : parent_(parent),controller_(&editController),assets_(assetDirectory(module)),scale_(scale) {
        previous_.fill(-1.f);
    }

    ~Session() {
        stop();
        if (parkingWindow_) DestroyWindow(parkingWindow_);
        if (comInitialized_) CoUninitialize();
    }

    void stop() {
        parent_ = nullptr;
        disabled_ = true;
        configured_ = false;
        ready_ = false;
        if (web_) {
            web_->remove_WebMessageReceived(messageToken_);
            web_->remove_NavigationStarting(navigationToken_);
            web_->remove_NavigationCompleted(completionToken_);
            web_->remove_NewWindowRequested(windowToken_);
            web_->remove_ProcessFailed(failureToken_);
        }
        if (view_) view_->Close();
        web_.Reset();
        view_.Reset();
        endGesture();
    }

    bool park() {
        if (!ready_ || disabled_) return false;
        if (!parkingWindow_) {
            parkingWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,L"STATIC",L"",
                WS_POPUP,0,0,1,1,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        }
        if (!parkingWindow_) return false;
        parent_ = nullptr;
        savePresetRequested_ = false;
        endGesture();
        return SUCCEEDED(view_->put_IsVisible(FALSE)) &&
               SUCCEEDED(view_->put_ParentWindow(parkingWindow_));
    }

    bool onOwningThread() const {
        return GetWindowThreadProcessId(parkingWindow_,nullptr) == GetCurrentThreadId();
    }

    bool resume(HWND window,float scale) {
        if (!ready_ || disabled_ || FAILED(view_->put_ParentWindow(window))) return false;
        parent_ = window;
        setScale(scale);
        windowMoved();
        // Reconcile automation and finish any browser gestures interrupted by closing.
        refresh();
        if (disabled_ || FAILED(web_->PostWebMessageAsJson(LR"({"type":"resumed"})"))) return false;
        rescanRequested_ = true;
        return SUCCEEDED(view_->put_IsVisible(TRUE));
    }

    const wchar_t* error() const { return error_; }

    void start() {
        std::error_code ec;
        if (assets_.empty() || !std::filesystem::is_regular_file(assets_ / L"index.html",ec)) {
            fail();
            return;
        }
        const auto profile = profileDirectory();
        if (profile.empty() || FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) {
            fail();
            return;
        }
        comInitialized_ = true;

        LPWSTR rawVersion{};
        const auto available = GetAvailableCoreWebView2BrowserVersionString(nullptr,&rawVersion);
        const WideString version(rawVersion,CoTaskMemFree);
        if (FAILED(available) || !version) {
            fail(L"Install the Microsoft Edge WebView2 Runtime, then reopen Riddm Rack.");
            return;
        }
        const auto weak = weak_from_this();
        const auto started = CreateCoreWebView2EnvironmentWithOptions(nullptr,profile.c_str(),nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [weak](HRESULT result,ICoreWebView2Environment* environment) -> HRESULT {
                    const auto self = weak.lock();
                    if (!self || self->disabled_ || !IsWindow(self->parent_)) return S_OK;
                    if (FAILED(result) || !environment) {
                        self->fail();
                        return S_OK;
                    }
                    const auto pending = environment->CreateCoreWebView2Controller(self->parent_,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [weak](HRESULT created,ICoreWebView2Controller* view) -> HRESULT {
                                if (const auto session=weak.lock(); session && !session->disabled_) {
                                    if (SUCCEEDED(created) && view) session->attach(view);
                                    else session->fail();
                                } else if (view) view->Close();
                                return S_OK;
                            }).Get());
                    if (FAILED(pending)) self->fail();
                    return S_OK;
                }).Get());
        if (SUCCEEDED(started)) {
            // Asynchronous COM callbacks may be released after the host frees
            // its VST3 reference. Their code must remain mapped until exit.
            HMODULE pinned{};
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               editorPage,&pinned);
        } else fail();
    }

    void resize() {
        RECT bounds{};
        if (!view_ || disabled_ || !GetClientRect(parent_,&bounds) ||
            bounds.right <= 0 || bounds.bottom <= 0) return;
        double rasterization = scale_ > 0.f ? scale_ : GetDpiForWindow(parent_) / 96.;
        ComPtr<ICoreWebView2Controller3> dpiController;
        if (SUCCEEDED(view_.As(&dpiController))) {
            dpiController->put_BoundsMode(COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS);
            dpiController->get_RasterizationScale(&rasterization);
        }
        rasterization = std::max(.25,rasterization);
        const double zoom = std::clamp(std::min(
            bounds.right / (rackMinEditorWidth * rasterization),
            bounds.bottom / (rackMinEditorHeight * rasterization)),.25,1.);
        view_->SetBoundsAndZoomFactor(bounds,zoom);
    }

    void setScale(float scale) {
        scale_ = scale;
        if (!view_ || disabled_) return;
        ComPtr<ICoreWebView2Controller3> dpiController;
        if (SUCCEEDED(view_.As(&dpiController))) {
            dpiController->put_ShouldDetectMonitorScaleChanges(scale <= 0.f);
            if (scale > 0.f) dpiController->put_RasterizationScale(scale);
        }
        resize();
    }

    void windowMoved() {
        if (view_ && !disabled_) view_->NotifyParentWindowPositionChanged();
    }
    void refresh() {
        if (!parent_ || disabled_) return;
        if (!ready_ && std::chrono::steady_clock::now() >= deadline_) {
            fail();
            return;
        }
        if (!configured_ || !web_) return;
        std::wostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<float>::max_digits10);
        auto latest = previous_;
        bool changed = false;
        for (ParamID id=0; id<rackParamCount; ++id) {
            if (!inEditor(id)) continue;
            const auto normalized = controller_->getParamNormalized(id);
            const float value = std::isfinite(normalized) ? normalize(id,normalized) : 0.f;
            if (previous_[id] == value) continue;
            if (!changed) out << LR"({"type":"values","values":{)";
            else out << L',';
            changed = true;
            latest[id] = value;
            out << L'"' << id << LR"(":[)" << value << L',';
            quote(out,format(id,value));
            out << L']';
        }
        if (changed) {
            out << L"}}";
            if (SUCCEEDED(web_->PostWebMessageAsJson(out.str().c_str()))) previous_ = latest;
            else fail();
        }
        if (ready_ && !rescanRequested_ && (previousPreset_ != controller_->currentFactoryPreset() ||
                           previousPresetRevision_ != controller_->presetRevision())) sendPresets();
    }

    void tick() {
        if (!parent_ || disabled_) return;
        if (ready_ && std::exchange(rescanRequested_,false)) controller_->refreshPresets();
        if (std::exchange(savePresetRequested_,false) && ready_ && web_) {
            // Run the modal dialog after the WebView2 message callback has returned.
            const IPtr<Controller> controller(controller_);
            const bool saved = controller->savePresetAs(parent_);
            if (!parent_ || !ready_ || !web_) return;
            if (saved) sendPresets();
            web_->PostWebMessageAsJson(saved ? LR"({"type":"presetSaved","success":true})"
                                            : LR"({"type":"presetSaved","success":false})");
        }
        refresh();
    }

private:
    void sendPresets() {
        const auto current = controller_->currentFactoryPreset();
        std::wostringstream out;
        out << LR"({"type":"presets","current":)" << current
            << LR"(,"revision":)" << controller_->presetRevision() << LR"(,"items":[)";
        const auto& presets = controller_->presets();
        for (std::size_t index=0; index<presets.size(); ++index) {
            if (index) out << L',';
            out << LR"({"id":)" << index << LR"(,"name":)";
            quote(out,presets[index].name);
            out << LR"(,"group":)";
            quote(out,presets[index].group);
            out << L'}';
        }
        out << L"]}";
        if (SUCCEEDED(web_->PostWebMessageAsJson(out.str().c_str()))) {
            previousPreset_ = current;
            previousPresetRevision_ = controller_->presetRevision();
        }
    }

    void attach(ICoreWebView2Controller* view) {
        view_ = view;
        view_->put_IsVisible(FALSE);
        ComPtr<ICoreWebView2Controller2> appearance;
        if (SUCCEEDED(view_.As(&appearance))) appearance->put_DefaultBackgroundColor({255,19,23,28});
        setScale(scale_);
        if (FAILED(view_->get_CoreWebView2(&web_))) {
            fail();
            return;
        }
        ComPtr<ICoreWebView2_3> resources;
        if (FAILED(web_.As(&resources)) || FAILED(resources->SetVirtualHostNameToFolderMapping(
                webHost,assets_.c_str(),COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY))) {
            fail();
            return;
        }

        ComPtr<ICoreWebView2Settings> settings;
        if (SUCCEEDED(web_->get_Settings(&settings))) {
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_AreDefaultScriptDialogsEnabled(FALSE);
            settings->put_AreDevToolsEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            ComPtr<ICoreWebView2Settings3> keys;
            if (SUCCEEDED(settings.As(&keys))) keys->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }

        web_->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                return args->put_Handled(TRUE);
            }).Get(),&windowToken_);
        web_->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*,ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR raw{};
                const auto result = args->get_Uri(&raw);
                const WideString uri(raw,CoTaskMemFree);
                return args->put_Cancel(FAILED(result) || !uri || std::wstring_view(uri.get()) != editorPage);
            }).Get(),&navigationToken_);
        const auto weak = weak_from_this();
        web_->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [weak](ICoreWebView2*,ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                BOOL success = FALSE;
                if (FAILED(args->get_IsSuccess(&success)) || !success)
                    if (const auto self=weak.lock()) self->fail();
                return S_OK;
            }).Get(),&completionToken_);
        web_->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
            [weak](ICoreWebView2*,ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                if (SUCCEEDED(args->get_ProcessFailedKind(&kind)) &&
                    (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                     kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
                     kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE)) {
                    if (const auto self=weak.lock()) self->fail();
                }
                return S_OK;
            }).Get(),&failureToken_);
        if (FAILED(web_->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [weak](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    if (const auto self=weak.lock()) self->receive(args);
                    return S_OK;
                }).Get(),&messageToken_)) || FAILED(web_->Navigate(editorPage))) fail();
    }

    void receive(ICoreWebView2WebMessageReceivedEventArgs* args) {
        LPWSTR sourceRaw{};
        const auto result = args->get_Source(&sourceRaw);
        const WideString source(sourceRaw,CoTaskMemFree);
        if (FAILED(result) || !source || std::wstring_view(source.get()) != editorPage || disabled_ || !parent_) return;
        LPWSTR messageRaw{};
        const auto received = args->TryGetWebMessageAsString(&messageRaw);
        const WideString message(messageRaw,CoTaskMemFree);
        if (FAILED(received) || !message) return;
        const std::wstring_view data(message.get());
        if (data.size() > 128) return;
        const IPtr<Controller> controller(controller_);
        if (data == L"ready") {
            if (configured_) return;
            previous_.fill(-1.f);
            static const auto config = makeConfig();
            configured_ = SUCCEEDED(web_->PostWebMessageAsJson(config.c_str()));
            if (configured_) refresh();
            else fail();
            return;
        }
        if (data == L"painted" && configured_) {
            resize();
            ready_ = SUCCEEDED(view_->put_IsVisible(TRUE));
            if (ready_) rescanRequested_ = true;
            else fail();
            return;
        }
        if (!ready_) return;
        std::wistringstream input{std::wstring(data)};
        input.imbue(std::locale::classic());
        std::wstring method;
        input >> method;
        if (method == L"refreshPresets") {
            if (controller->refreshPresets()) sendPresets();
        } else if (method == L"savePreset") {
            endGesture();
            savePresetRequested_ = true;
        } else if (method == L"preset") {
            std::size_t index{};
            unsigned revision{};
            endGesture();
            if (!(input >> index >> revision) || revision != controller_->presetRevision()) {
                sendPresets();
                web_->PostWebMessageAsJson(LR"({"type":"presetError","message":"Preset list changed. Choose again."})");
            } else if (controller->loadFactoryPreset(index)) {
                previousPreset_ = -2;
                refresh();
            } else {
                web_->PostWebMessageAsJson(LR"({"type":"presetError","message":"The preset could not be loaded."})");
            }
        } else if (method == L"bind") {
            int sourceId{};
            ParamID destination{};
            if (input >> sourceId >> destination) {
                endGesture();
                const int row = controller->assignSource(sourceId,destination);
                refresh();
                const auto report = LR"({"type":"route","row":)" + std::to_wstring(row) + L'}';
                web_->PostWebMessageAsJson(report.c_str());
            }
        } else if (method == L"move") {
            std::size_t from{},to{};
            if (input >> from >> to) {
                endGesture();
                controller->moveModule(from,to);
                refresh();
            }
        } else if (method == L"addCompressor" || method == L"copyCompressor") {
            std::optional<std::size_t> sourceModule;
            if (method == L"copyCompressor") {
                std::size_t index{};
                if (!(input >> index)) return;
                sourceModule = index;
            }
            endGesture();
            const auto index = controller->insertCompressor(sourceModule);
            refresh();
            const auto report = LR"({"type":"insert","index":)" + std::to_wstring(index) + L'}';
            web_->PostWebMessageAsJson(report.c_str());
        } else if (method == L"removeCompressor") {
            std::size_t index{};
            if (input >> index) {
                endGesture();
                controller->removeCompressor(index);
                refresh();
            }
        } else {
            ParamID id{};
            if (!(input >> id) || !inEditor(id)) return;
            double value{};
            if (method == L"begin") {
                endGesture();
                controller->beginEdit(id);
                gesture_ = id;
            } else if (method == L"update" && gesture_ == id && input >> value && std::isfinite(value)) {
                const auto next = normalize(id,value);
                if (controller->getParamNormalized(id) != next) {
                    controller->setParamNormalized(id,next);
                    controller->performEdit(id,next);
                }
            } else if (method == L"end" && gesture_ == id) {
                endGesture();
                refresh();
            } else if (method == L"edit" && input >> value && std::isfinite(value)) {
                endGesture();
                controller->edit(id,normalize(id,value));
                refresh();
            }
        }
    }

    void endGesture() {
        const auto gesture = std::exchange(gesture_,std::nullopt);
        if (gesture) controller_->endEdit(*gesture);
    }

    void fail(const wchar_t* message = L"Riddm Rack could not open its editor. Close and reopen the plug-in window.") {
        if (disabled_) return;
        disabled_ = true;
        configured_ = false;
        ready_ = false;
        error_ = message;
        if (view_) view_->put_IsVisible(FALSE);
        if (parent_) InvalidateRect(parent_,nullptr,FALSE);
        endGesture();
    }

    HWND parent_;
    HWND parkingWindow_{};
    // Editor holds the controller while attached. The controller owns the parked session.
    Controller* controller_;
    const wchar_t* error_{};
    std::filesystem::path assets_;
    ComPtr<ICoreWebView2Controller> view_;
    ComPtr<ICoreWebView2> web_;
    EventRegistrationToken messageToken_{},navigationToken_{},completionToken_{},windowToken_{},failureToken_{};
    State previous_{};
    int previousPreset_ = -2;
    unsigned previousPresetRevision_ = 0;
    std::optional<ParamID> gesture_;
    const std::chrono::steady_clock::time_point deadline_ =
        std::chrono::steady_clock::now() + std::chrono::seconds(12);
    float scale_ = 0.f;
    bool comInitialized_ = false, configured_ = false, ready_ = false, disabled_ = false;
    bool savePresetRequested_ = false, rescanRequested_ = false;
};

WebEditorSurface::WebEditorSurface(HWND window,HMODULE module,Controller& controller,float scale)
    : session_(std::make_shared<Session>(window,module,controller,scale)) {
    session_->start();
}
WebEditorSurface::~WebEditorSurface() { session_->stop(); }
void WebEditorSurface::refresh() {
    const auto session = session_;
    session->tick();
}
void WebEditorSurface::resize() { session_->resize(); }
void WebEditorSurface::setScale(float scale) { session_->setScale(scale); }
void WebEditorSurface::windowMoved() { session_->windowMoved(); }
bool WebEditorSurface::park() { return session_->park(); }
bool WebEditorSurface::resume(HWND window,float scale) { return session_->resume(window,scale); }
bool WebEditorSurface::onOwningThread() const { return session_->onOwningThread(); }
const wchar_t* WebEditorSurface::error() const { return session_->error(); }
}
