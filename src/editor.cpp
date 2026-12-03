#include "rhythm_rack.h"
#include "web_editor.h"

#include "public.sdk/source/common/pluginview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>

namespace rhythm {

class Editor final : public CPluginView, public IPlugViewContentScaleSupport {
public:
    explicit Editor(Controller& controller) : CPluginView(&bounds_), controller_(&controller) {}
    ~Editor() override { detach(); }

    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return type && std::strcmp(type,kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached(void* parent,FIDString type) override {
        if (!parent || registered_ || isPlatformTypeSupported(type) != kResultTrue)
            return kResultFalse;
        if (!registerWindow()) return kResultFalse;
        registered_ = true;
        window_ = CreateWindowExW(0,className_,L"",WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
            0,0,rect.getWidth(),rect.getHeight(),static_cast<HWND>(parent),nullptr,module_,this);
        if (!window_) {
            detach();
            return kResultFalse;
        }
        auto& cached = controller_->parkedEditor_;
        if (cached && cached->onOwningThread()) {
            web_ = std::move(cached);
            if (!web_->resume(window_,scale_)) web_.reset();
        }
        if (!web_) web_ = std::make_unique<WebEditorSurface>(window_,module_,*controller_,scale_);
        SetTimer(window_,1,50,nullptr);
        return CPluginView::attached(parent,type);
    }
    tresult PLUGIN_API removed() override {
        detach();
        return CPluginView::removed();
    }
    tresult PLUGIN_API canResize() override { return kResultTrue; }
    tresult PLUGIN_API checkSizeConstraint(ViewRect* requested) override {
        if (!requested) return kInvalidArgument;
        const auto scale = scale_ > 0.f ? scale_ : 1.f;
        const auto scaled = [scale](int n) { return static_cast<int>(std::lround(n * scale)); };
        const auto w = std::clamp(requested->getWidth(),scaled(rackMinEditorWidth),scaled(1920));
        const auto h = std::clamp(requested->getHeight(),scaled(rackMinEditorHeight),scaled(1240));
        requested->right = requested->left + w;
        requested->bottom = requested->top + h;
        return kResultTrue;
    }
    tresult PLUGIN_API onSize(ViewRect* requested) override {
        if (!requested || requested->getWidth() <= 0 || requested->getHeight() <= 0)
            return kInvalidArgument;
        const auto result = CPluginView::onSize(requested);
        if (window_) {
            SetWindowPos(window_,nullptr,0,0,rect.getWidth(),rect.getHeight(),
                SWP_NOACTIVATE | SWP_NOZORDER);
        }
        return result;
    }
    tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) override {
        if (!std::isfinite(factor) || factor < .5f || factor > 4.f) return kInvalidArgument;
        if (scale_ == factor) return kResultTrue;
        const auto oldScale = scale_;
        const auto scaleChange = factor / (oldScale > 0.f ? oldScale : 1.f);
        scale_ = factor;
        ViewRect target = rect;
        target.right = target.left + static_cast<int>(std::lround(rect.getWidth() * scaleChange));
        target.bottom = target.top + static_cast<int>(std::lround(rect.getHeight() * scaleChange));
        if (!window_) {
            setRect(target);
        } else if ((target.getWidth() != rect.getWidth() || target.getHeight() != rect.getHeight()) &&
                   (!plugFrame || plugFrame->resizeView(this,&target) != kResultTrue)) {
            scale_ = oldScale;
            return kResultFalse;
        }
        if (web_) web_->setScale(scale_);
        return kResultTrue;
    }
    DEFINE_INTERFACES
        DEF_INTERFACE (IPlugViewContentScaleSupport)
    END_DEFINE_INTERFACES (CPluginView)
    REFCOUNT_METHODS (CPluginView)

private:
    void paint(HWND window,HDC dc) const {
        RECT client{};
        if (!GetClientRect(window,&client)) return;
        SetDCBrushColor(dc,RGB(19,23,28));
        FillRect(dc,&client,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const auto* error = web_ ? web_->error() : nullptr;
        if (!error) return;
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,RGB(202,216,226));
        InflateRect(&client,-24,0);
        DrawTextW(dc,error,-1,&client,DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    static bool registerWindow() {
        const std::scoped_lock lock(classLock_);
        if (views_ == 0) {
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&bounds_),&module_))
                return false;
            WNDCLASSW windowClass {};
            windowClass.lpfnWndProc = &windowProc;
            windowClass.hInstance = module_;
            windowClass.hCursor = LoadCursorW(nullptr,IDC_ARROW);
            windowClass.lpszClassName = className_;
            if (!RegisterClassW(&windowClass)) return false;
        }
        ++views_;
        return true;
    }

    void detach() {
        if (const auto window = std::exchange(window_,nullptr)) {
            KillTimer(window,1);
            parkWebEditor();
            DestroyWindow(window);
        }
        if (registered_) {
            const std::scoped_lock lock(classLock_);
            if (--views_ == 0) UnregisterClassW(className_,module_);
            registered_ = false;
        }
    }

    void parkWebEditor() {
        auto web = std::move(web_);
        auto& cached = controller_->parkedEditor_;
        if (web && !cached && web->park()) cached = std::move(web);
    }

    static LRESULT CALLBACK windowProc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(lp);
            auto* self = static_cast<Editor*>(create->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if (message == WM_NCDESTROY && self) SetWindowLongPtrW(window,GWLP_USERDATA,0);
        return self ? self->event(window,message,wp,lp) : DefWindowProcW(window,message,wp,lp);
    }

    LRESULT event(HWND window,UINT message,WPARAM wp,LPARAM lp) {
        switch (message) {
            case WM_PAINT: {
                PAINTSTRUCT ps;
                const auto dc = BeginPaint(window,&ps);
                paint(window,dc);
                EndPaint(window,&ps);
                return 0;
            }
            case WM_PRINTCLIENT: paint(window,reinterpret_cast<HDC>(wp)); return 0;
            case WM_ERASEBKGND: return 1;
            case WM_SIZE:
            case WM_DPICHANGED_AFTERPARENT:
                if (web_) web_->resize();
                break;
            case WM_MOVE:
                if (web_) web_->windowMoved();
                break;
            case WM_DESTROY:
                // Hosts can destroy their parent HWND before calling removed().
                if (window_ == window) {
                    window_ = nullptr;
                    KillTimer(window,1);
                    parkWebEditor();
                }
                break;
            case WM_TIMER:
                if (web_ && IsWindowVisible(window)) web_->refresh();
                return 0;
            default: break;
        }
        return DefWindowProcW(window,message,wp,lp);
    }

    inline static const ViewRect bounds_{0,0,1240,740};
    inline static const wchar_t className_[] = L"SubsectRhythmRackEditor";
    inline static std::mutex classLock_;
    inline static HINSTANCE module_{};
    inline static unsigned views_{};
    IPtr<Controller> controller_;
    std::unique_ptr<WebEditorSurface> web_;
    HWND window_{};
    float scale_ = 0.f;
    bool registered_{};
};

IPlugView* newEditor(Controller& controller) { return new Editor(controller); }
}
