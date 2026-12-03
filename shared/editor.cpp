#include "plugin.h"
#include "rack_macros.h"
#include "ReferenceBank.h"
#include "waves.h"

#include "pluginterfaces/gui/iplugview.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <objidl.h>
#include <gdiplus.h>

#include <array>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <numbers>
#include <vector>

namespace relay {
namespace {
using namespace Steinberg;
constexpr int width = 1160;
constexpr int height = 730;
constexpr auto className = L"GrainRelay.Editor.6B007361";
constexpr COLORREF background = RGB(16, 19, 25);
constexpr COLORREF toolbar = RGB(23, 28, 37);
constexpr COLORREF panelColor = RGB(27, 33, 44);
constexpr COLORREF fieldColor = RGB(15, 20, 27);
constexpr COLORREF borders = RGB(56, 68, 85);
constexpr COLORREF text = RGB(233, 240, 247);
constexpr COLORREF muted = RGB(162, 174, 190);
constexpr COLORREF ice = RGB(250, 193, 126);
constexpr COLORREF amber = RGB(192, 169, 246);
constexpr COLORREF mint = RGB(98, 223, 197);
constexpr COLORREF raised = RGB(37, 47, 62);
constexpr RECT presetButton {865,16,1074,52};
constexpr RECT presetPrevious {1080,16,1109,52};
constexpr RECT presetNext {1115,16,1144,52};
constexpr RECT tabs {308,16,639,52};
constexpr int envelopeTabWidth = 88;
constexpr RECT envelopeTabs {29,497,29+3*envelopeTabWidth,523};
constexpr RECT envelopeDisplay {29,532,299,622};
constexpr int rackTop = 124;
constexpr RECT addInsert {180,81,276,107};
constexpr std::array ottBandColors {mint,ice,amber};
constexpr std::array ottBandNames {L"LOW",L"MID",L"HIGH"};
constexpr int ottBandY(int band) { return 302 + 125 * band; }

enum class Kind { Slider, Choice, Dial, Switch };
struct Control {
    Param id;
    RECT bounds;
    Kind kind;
    COLORREF accent;
    const wchar_t* caption;
};
struct KnobStrip {
    int width;
    int height;
    const wchar_t* file;
};
constexpr int knobFrames = 63;
constexpr std::array knobStrips {
    KnobStrip{110,150,L"XWaveKnob01.png"}, KnobStrip{100,135,L"XWaveKnob02.png"},
    KnobStrip{175,230,L"XWaveKnob03.png"}, KnobStrip{90,125,L"XWaveKnob04.png"}
};
struct Panel {
    RECT bounds;
    const wchar_t* title;
    COLORREF accent;
};
struct Effect {
    const wchar_t* name;
    Param power;
    Param order;
};
constexpr std::array effects {
    Effect{L"Scream",screamEnabled,orderScream}, Effect{L"Chorus / Flanger 1",chorusEnabled,orderChorus},
    Effect{L"Phaser",phaserEnabled,orderPhaser}, Effect{L"Digital Delay",delayEnabled,orderDelay},
    Effect{L"Channel EQ",eqEnabled,orderEq}, Effect{L"Stereo Imager",imagerEnabled,orderImager},
    Effect{L"Maximizer",limiterEnabled,orderLimit}, Effect{L"MClass EQ 1",mEq1On,mEq1Order},
    Effect{L"MClass EQ 2",mEq2On,mEq2Order}, Effect{L"MClass EQ 3",mEq3On,mEq3Order},
    Effect{L"MClass EQ 4",mEq4On,mEq4Order}, Effect{L"MClass EQ 5",mEq5On,mEq5Order},
    Effect{L"RV-7 Reverb",rv7On,rv7Order}, Effect{L"UN-16 Unison",unisonOn,unisonOrder},
    Effect{L"RV7000 Plate",rvPlateMode,rvPlateOrder}, Effect{L"MClass Compressor",mCompMode,mCompOrder},
    Effect{L"Chorus / Flanger 2",chorus2Enabled,chorus2Order}, Effect{L"BV512",bvEnabled,bvOrder},
    Effect{L"Stereo swap",stereoSwapOn,stereoSwapOrder},
    Effect{L"D-11 Foldback",d11Enabled,d11Order},
    Effect{L"Sweeper",sweeperDryOn,sweeperDryOrder},
    Effect{L"COMP-01",comp01Mode,comp01Order},
    Effect{L"RV7000 Room",roomMode,roomOrder},
    Effect{L"RV7000 Convolution",convolutionMode,convolutionOrder},
    Effect{L"Quartet Chorus",quartetMode,quartetOrder},
    Effect{L"Synchronous Delay",synchronousDelayEnabled,synchronousDelayOrder},
    Effect{L"The Echo",echoMode,echoOrder},
    Effect{L"Audiomatic",audiomaticPower,audiomaticOrder},
    Effect{L"Synchronous Filter and Reverb",synchronousFilterVerbEnabled,synchronousFilterVerbOrder},
    Effect{L"OTT",ottEnabled,paramCount}
};
constexpr int rackRow = std::min(24,(702 - rackTop) / static_cast<int>(effects.size()));
static_assert([] {
    constexpr auto order = orderedInserts(initialParameters());
    return effects.size() == order.size()+1 && effects.back().order == paramCount &&
        std::ranges::all_of(order,[](Param id) { return std::ranges::count(effects,id,&Effect::order) == 1; });
}());

Gdiplus::Color color(COLORREF value, BYTE alpha = 255) {
    return {alpha,GetRValue(value),GetGValue(value),GetBValue(value)};
}

void block(HDC dc, RECT bounds, COLORREF color) {
    const HBRUSH b = CreateSolidBrush(color);
    FillRect(dc, &bounds, b);
    DeleteObject(b);
}
void edge(HDC dc, RECT bounds, COLORREF color) {
    const HPEN pen = CreatePen(PS_SOLID,0,color);
    const auto previousPen = SelectObject(dc,pen);
    const auto previousBrush = SelectObject(dc,GetStockObject(NULL_BRUSH));
    Rectangle(dc,bounds.left,bounds.top,bounds.right,bounds.bottom);
    SelectObject(dc,previousBrush);
    SelectObject(dc,previousPen);
    DeleteObject(pen);
}
void print(HDC dc, const std::wstring& string, RECT bounds, HFONT font, COLORREF color, UINT align = DT_LEFT) {
    const auto original = SelectObject(dc,font);
    SetTextColor(dc,color);
    DrawTextW(dc,string.c_str(),static_cast<int>(string.size()),&bounds,align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc,original);
}
HFONT font(int size, int weight, const wchar_t* name = L"Segoe UI") {
    return CreateFontW(-size,0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,name);
}

void addPresetMenu(HMENU menu, const std::filesystem::path& folder,
                   std::vector<std::filesystem::path>& paths, int depth = 0) {
    if (depth == 6) return;
    std::vector<std::filesystem::path> entries;
    std::error_code error;
    for (auto it = std::filesystem::directory_iterator(folder,error);
         !error && it != std::filesystem::directory_iterator(); it.increment(error))
        entries.push_back(it->path());
    std::sort(entries.begin(),entries.end());
    for (const auto& entry : entries) {
        std::error_code statusError;
        const auto status = std::filesystem::symlink_status(entry,statusError);
        if (statusError) continue;
        if (std::filesystem::is_directory(status)) {
            if (!menu) {
                addPresetMenu(nullptr,entry,paths,depth + 1);
                continue;
            }
            const auto sub = CreatePopupMenu();
            if (!sub) continue;
            addPresetMenu(sub,entry,paths,depth + 1);
            if (!GetMenuItemCount(sub) || !AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(sub),entry.filename().c_str()))
                DestroyMenu(sub);
        } else if (std::filesystem::is_regular_file(status) && entry.extension() == L".vstpreset") {
            if (!menu || AppendMenuW(menu,MF_STRING,100 + paths.size(),entry.stem().c_str()))
                paths.push_back(entry);
        }
    }
}

std::wstring label(Param id) {
    if (id >= bvBand01 && id <= bvBand32) return L"Band " + std::to_wstring(id-bvBand01+1);
    switch (id) {
        case attackA: case attackB: case attackF: return L"Attack";
        case decayA: case decayB: case decayF: return L"Decay";
        case sustainA: case sustainB: case sustainF: return L"Sustain";
        case releaseA: case releaseB: case releaseF: return L"Release";
        case refEnvAmount: return L"Filter Env";
        case wheelDepth: return L"Wheel";
        case scopeA: case scopeB: return L"Scope";
        case shapeA: case shapeB: return L"Curve";
        case rateA: case rateB: return L"Rate";
        case depthA: case depthB: return L"Depth";
        case syncA: case syncB: return L"Sync";
        case oneShotA: case oneShotB: return L"One Shot";
        case screamDamageOn: case screamCut: case screamBody: return L"Enabled";
        case screamType: return L"Type";
        case screamP1: return L"P1";
        case screamP2: return L"P2";
        case screamMaster: return L"Master";
        case screamLow: return L"Low";
        case screamMid: return L"Mid";
        case screamHigh: return L"High";
        case screamBodyType: return L"Model";
        case screamRes: return L"Resonance";
        case screamScale: return L"Scale";
        case screamAuto: return L"Auto";
        case chorusMode: case chorus2Mode: return L"Send Mode";
        case chorusSync: case chorus2Sync: case phaserSync: case delaySync: return L"Tempo Sync";
        case chorusRate: case chorus2Rate: case phaserRate: return L"Rate";
        case chorusFeedback: case chorus2Feedback: case phaserFeedback: case delayFeedback:
        case synchronousDelayFeedback: return L"Feedback";
        case chorusDepth: case chorus2Depth: case phaserAmount: return L"Modulation";
        case chorus2Delay: return L"Delay";
        case phaserFreq: return L"Center";
        case phaserWidth: return L"Width";
        case phaserSplit: return L"Split";
        case chorusDelay: case delayTime: return L"Time";
        case delaySteps: return L"Steps";
        case delayTriplet: return L"Triplet";
        case delayPan: return L"Pan";
        case synchronousDelayDivision: return L"Division";
        case synchronousDelayAmount: case synchronousFilterVerbAmount: return L"Amount";
        case synchronousDelayMaster: return L"Master";
        case rvPlateMix: case delayMix: case rv7Mix: case unisonMix: case ottMix:
        case synchronousFilterVerbMix: return L"Mix";
        case rv7Size: return L"Size";
        case rv7Damping: return L"Damping";
        case rvPlateDecay: case rv7Decay: case synchronousFilterVerbDecay: return L"Decay";
        case rv7Algorithm: return L"Algorithm";
        case rvPlatePredelay: return L"Pre-delay";
        case rvPlateDamp: return L"HF Damping";
        case rvPlateLowDamp: return L"LF Damping";
        case rvPlateHighEq: return L"Treble";
        case rvPlateEq: case rvPlateGate: return L"Enabled";
        case rvPlateGateThreshold: case mCompThreshold: case ottThreshold: return L"Threshold";
        case rvPlateGateHighPass: return L"High Pass";
        case rvPlateGateDecay: return L"Decay Mod";
        case rvPlateGateAttack: case mCompAttack: case limiterAttack: return L"Attack";
        case rvPlateGateHold: return L"Hold";
        case rvPlateGateRelease: case mCompRelease: case limiterRelease: return L"Release";
        case rvPlateEqLowGain: return L"Low Gain";
        case rvPlateEqLowFreq: return L"Low Frequency";
        case rvPlateEqParamGain: return L"Peak Gain";
        case rvPlateEqParamFreq: return L"Peak Frequency";
        case rvPlateEqParamQ: return L"Peak Q";
        case mCompInput: case limiterInput: return L"Input";
        case mCompOutput: case limiterOutput: return L"Output";
        case mCompRatio: return L"Ratio";
        case mCompAdapt: return L"Adapt";
        case mCompKnee: return L"Soft Knee";
        case ottDepth: return L"Depth";
        case ottUpward: return L"Upward";
        case ottDownward: return L"Downward";
        case ottTime: return L"Time";
        case ottInput: return L"Input gain";
        case ottGain: return L"Output gain";
        case d11Amount: return L"Amount";
        case d11Foldback: return L"Foldback";
        case echoInputMode: return L"Input Mode";
        case echoTrigger: return L"Trigger";
        case echoRoll: return L"Roll";
        case echoTriggerCvSource: return L"Trigger CV";
        case echoRollCvSource: return L"Roll CV";
        case echoDelayCvSource: return L"Delay CV";
        case echoDelayCvAmount: return L"Delay CV Trim";
        default: break;
    }
    const auto name = specs[id].label;
    return std::wstring(name.begin(),name.end());
}

class Editor final : public CPluginView {
public:
    explicit Editor(Controller& controller) : CPluginView(&defaultRect_), controller_(&controller) {
        Gdiplus::GdiplusStartupInput options {};
        Gdiplus::GdiplusStartup(&graphicsToken_,&options,nullptr);
        buildControls();
    }
    ~Editor() override {
        detachWindow();
        knobArtwork_ = {};
        for (auto handle : {title_,section_,normal_,small_,numeric_})
            if (handle) DeleteObject(handle);
        if (graphicsToken_) Gdiplus::GdiplusShutdown(graphicsToken_);
    }
    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return type && std::strcmp(type,kPlatformTypeHWND)==0 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (isPlatformTypeSupported(type) != kResultTrue || !parent || registered_) return kResultFalse;
        if (!registerClass()) return kResultFalse;
        registered_ = true;
        loadKnobArtwork();
        window_ = CreateWindowExW(0,className,L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            0,0,rect.getWidth(),rect.getHeight(),static_cast<HWND>(parent),nullptr,module_,this);
        if (!window_) {
            detachWindow();
            return kResultFalse;
        }
        refresh();
        SetTimer(window_,1,80,nullptr);
        return CPluginView::attached(parent,type);
    }
    tresult PLUGIN_API removed() override {
        detachWindow();
        return CPluginView::removed();
    }
    tresult PLUGIN_API onSize(ViewRect* requested) override {
        if (!requested) return kInvalidArgument;
        const auto result = CPluginView::onSize(requested);
        if (window_) MoveWindow(window_,0,0,requested->getWidth(),requested->getHeight(),TRUE);
        return result;
    }
    tresult PLUGIN_API canResize() override { return kResultTrue; }
    tresult PLUGIN_API checkSizeConstraint(ViewRect* requested) override {
        if (!requested) return kInvalidArgument;
        const int w = std::clamp(requested->getWidth(), 920, 1750);
        requested->right = requested->left+w;
        requested->bottom = requested->top+(w*height+width/2)/width;
        return kResultTrue;
    }
    tresult PLUGIN_API onWheel(float distance) override {
        if (!window_) return kResultFalse;
        POINT pos;
        GetCursorPos(&pos);
        ScreenToClient(window_, &pos);
        return wheel(pos.x,pos.y,distance) ? kResultTrue : kResultFalse;
    }
private:
    inline static const ViewRect defaultRect_ {0,0,width,height};
    inline static std::mutex registerMutex_;
    inline static unsigned views_ = 0;
    inline static HINSTANCE module_ = nullptr;
    IPtr<Controller> controller_;
    HWND window_ = nullptr;
    std::vector<Control> controls_;
    std::vector<Panel> panels_;
    int dragged_ = -1;
    Steinberg::int64 dragEditRevision_ = 0;
    int hover_ = -1;
    int startX_ = 0;
    int startY_ = 0;
    float startValue_ = 0;
    bool moved_ = false;
    bool fineDrag_ = false;
    bool registered_ = false;
    bool layoutReference_ = false;
    bool layoutMacro_ = false;
    bool layoutRackMacros_ = false;
    int layoutBvBands_ = 0;
    bool layoutVocoder_ = false;
    bool layoutBvFft_ = false;
    int layoutConvolutionVariant_ = 0;
    enum class Page { Synth, Modulation, FX };
    Page page_ = Page::Synth;
    int envelopeLane_ = 0;
    std::size_t effect_ = 0;
    ULONG_PTR graphicsToken_ = 0;
    std::array<std::unique_ptr<Gdiplus::Bitmap>,knobStrips.size()> knobArtwork_;
    HFONT title_ = font(28,FW_SEMIBOLD,L"Bahnschrift");
    HFONT section_ = font(16,FW_SEMIBOLD,L"Bahnschrift");
    HFONT normal_ = font(14,FW_NORMAL);
    HFONT small_ = font(12,FW_NORMAL);
    HFONT numeric_ = font(12,FW_SEMIBOLD);
    Parameters snapshot_ = initialParameters();
    std::wstring activePresetKey_;
    ThreeBandDynamics::Meters ottMeters_ {};

    static std::filesystem::path resourceDirectory() {
        std::array<wchar_t,32768> modulePath {};
        const auto length = GetModuleFileNameW(module_,modulePath.data(),static_cast<DWORD>(modulePath.size()));
        if (!length || length == modulePath.size()) return {};
        return std::filesystem::path(modulePath.data()).parent_path().parent_path() / L"Resources";
    }
    static std::wstring presetKey(const std::filesystem::path& path) {
        const auto normalized = path.lexically_normal();
        const auto resources = resourceDirectory();
        if (!resources.empty()) {
            const auto relative = normalized.lexically_relative(resources / L"Presets");
            if (!relative.empty() && *relative.begin() != L"..")
                return canonicalPresetKey(L"F:" + relative.native());
        }
        return L"P:" + normalized.native();
    }
    void loadKnobArtwork() {
        const auto resources = resourceDirectory();
        if (resources.empty() || !graphicsToken_) return;
        for (std::size_t i=0; i<knobStrips.size(); ++i) {
            const auto& strip = knobStrips[i];
            const auto file = resources / L"Malstrom Controls" / strip.file;
            auto artwork = std::make_unique<Gdiplus::Bitmap>(file.c_str());
            if (artwork->GetLastStatus() == Gdiplus::Ok &&
                artwork->GetWidth() == static_cast<UINT>(strip.width) &&
                artwork->GetHeight() == static_cast<UINT>(strip.height*knobFrames))
                knobArtwork_[i] = std::move(artwork);
        }
    }
    bool reference() const { return snapshot_[soundSource] >= 0.5f && ReferenceBank::get().available(); }
    bool rateMacro() const { return reference() && snapshot_[riffMacroEnabled] >= 0.5f; }
    std::wstring editorValue(Param id, double value) const {
        if (id == echoDriveType && value == 0.)
            return snapshot_[echoTubeDrive] >= .5f ? L"Saved Tube" : L"Saved Limiter";
        if (id == ottTime || id == ottGain || id == ottLowThreshold || id == ottMidThreshold || id == ottHighThreshold) {
            Vst::String128 readout {};
            if (controller_->getParamStringByValue(id,value,readout) == kResultOk)
                return {std::begin(readout),std::find(std::begin(readout),std::end(readout),0)};
        }
        if (layoutReference_ && (id==shapeA || id==shapeB))
            return L"Curve " + std::to_wstring(1+static_cast<int>(std::round(value*specs[id].steps)));
        if (id==rateA || id==rateB || id==riffMacro || id==riffMacroMin || id==riffMacroMax) {
            const float rate = id==riffMacro
                ? std::lerp(snapshot_[riffMacroMin],snapshot_[riffMacroMax],static_cast<float>(value))
                : static_cast<float>(value);
            const int detent = modulation_reference::envelopeIndex(rate);
            if (snapshot_[id==rateA ? syncA : syncB] >= 0.5f) {
                constexpr std::array periods {L"16 beats",L"12 beats",L"8 beats",L"7 beats",
                    L"6 beats",L"5 beats",L"4 beats",L"3 beats",L"2 beats",L"1.5 beats",
                    L"1/4",L"1/8 dot",L"1/8",L"1/8 tri",L"1/16",L"1/32"};
                return periods[(15*detent)/127];
            }
            if (!detent) return L"Hold";
            wchar_t hertz[32];
            const double frequency = modulation_reference::freeIncrement(detent,48000.)*48000./64.;
            std::swprintf(hertz,std::size(hertz),L"%.2f Hz",frequency);
            return hertz;
        }
        return displayValue(id,value);
    }

    static LRESULT CALLBACK procedure(HWND w, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            const auto* info = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* self = static_cast<Editor*>(info->lpCreateParams);
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
            self->window_ = w;
        }
        auto* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        return self ? self->handle(w,message,wp,lp) : DefWindowProcW(w,message,wp,lp);
    }
    static bool registerClass() {
        const std::scoped_lock lock(registerMutex_);
        if (views_ > 0) {
            ++views_;
            return true;
        }
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&procedure),&module_))
            return false;
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = procedure;
        wc.hInstance = module_;
        wc.hCursor = LoadCursorW(nullptr,IDC_ARROW);
        wc.lpszClassName = className;
        if (!RegisterClassExW(&wc)) return false;
        views_ = 1;
        return true;
    }
    void detachWindow() {
        if (window_) {
            finishDrag(false);
            KillTimer(window_,1);
            DestroyWindow(window_);
            window_ = nullptr;
        }
        if (registered_) {
            const std::scoped_lock lock(registerMutex_);
            if (--views_ == 0)
                UnregisterClassW(className,module_);
            registered_ = false;
        }
    }
    LRESULT handle(HWND w, UINT message, WPARAM wp, LPARAM lp) {
        switch (message) {
            case WM_PAINT: paint(); return 0;
            case WM_PRINTCLIENT: paintTo(reinterpret_cast<HDC>(wp)); return 0;
            case WM_ERASEBKGND: return 1;
            case WM_TIMER:
                if (dragged_ >= 0 && dragEditRevision_ != controller_->parameterEditRevision())
                    finishDrag(false);
                if (dragged_ < 0) controller_->pollRackTargets();
                refresh();
                if (const auto failedSave = controller_->takePresetFailure())
                    MessageBoxW(window_,*failedSave ? L"The preset could not be saved." :
                        L"The preset could not be loaded.",L"Grain Relay",MB_ICONERROR);
                if (page_ == Page::FX && effects[effect_].power == ottEnabled && snapshot_[ottEnabled] >= .5f) {
                    ottMeters_ = controller_->pollOttMeters();
                    InvalidateRect(window_,nullptr,FALSE);
                }
                return 0;
            case WM_SIZE: InvalidateRect(w,nullptr,FALSE); return 0;
            case WM_LBUTTONDOWN: down(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),wp); return 0;
            case WM_MOUSEMOVE: move(GET_X_LPARAM(lp),GET_Y_LPARAM(lp)); return 0;
            case WM_LBUTTONUP: finishDrag(true); return 0;
            case WM_CANCELMODE:
            case WM_CAPTURECHANGED: finishDrag(false); return 0;
            case WM_MOUSELEAVE: hover_ = -1; InvalidateRect(w,nullptr,FALSE); return 0;
            case WM_RBUTTONUP: {
                const auto pos = logical(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
                const int control = hit(pos);
                if (control >= 0) write(controls_[control].id,specs[controls_[control].id].initial);
                return 0;
            }
            case WM_MOUSEWHEEL: {
                POINT point {GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                ScreenToClient(w,&point);
                if (wheel(point.x,point.y,GET_WHEEL_DELTA_WPARAM(wp)/float(WHEEL_DELTA))) return 0;
                break;
            }
            case WM_NCDESTROY:
                finishDrag(false);
                SetWindowLongPtrW(w,GWLP_USERDATA,0);
                window_ = nullptr;
                break;
        }
        return DefWindowProcW(w,message,wp,lp);
    }
    void add(Param id, int x, int y, int w, int h=42, COLORREF accent=ice,
             const wchar_t* caption=nullptr, bool dial=false) {
        controls_.push_back({id,{x,y,x+w,y+h},specs[id].steps ? Kind::Choice : dial ? Kind::Dial : Kind::Slider,accent,caption});
    }
    void toggle(Param id, int x, int y, int w, COLORREF accent, const wchar_t* caption) {
        controls_.push_back({id,{x,y,x+w,y+25},Kind::Switch,accent,caption});
    }
    void panel(RECT bounds, const wchar_t* title, COLORREF accent=ice) {
        panels_.push_back({bounds,title,accent});
    }
    static constexpr int oscillatorX(int side) { return 176+319*side; }
    Param waveChoice(int side) const {
        return layoutReference_ ? (side ? refWaveB : refWaveA) : (side ? waveB : waveA);
    }
    static RECT waveStep(int side, bool forward) {
        const int x = oscillatorX(side)+200+34*forward;
        return {x,128,x+30,154};
    }
    void buildSynth() {
        constexpr std::array oscillator {
            std::array{refOnA,indexA,motionA,shiftA,octaveA,coarseA,fineA,levelA,patternA},
            std::array{refOnB,indexB,motionB,shiftB,octaveB,coarseB,fineB,levelB,patternB}
        };
        const bool factory = layoutReference_;
        panel({16,76,164,225},L"SUB",mint);
        add(subLevel,27,115,63,87,mint,L"Level",true);
        add(subOctave,86,129,69,42,mint,L"Octave");
        panel({16,237,164,448},L"VOICING",mint);
        add(gain,25,280,65,82,mint,L"Volume",true);
        add(glide,91,280,65,82,mint,L"Glide",true);
        add(voices,29,382,54,44,mint,L"Voices");
        if (factory) toggle(refLegato,92,400,59,mint,L"Legato");
        for (int side=0; side<2; ++side) {
            const int x = oscillatorX(side);
            const COLORREF accent = side ? amber : ice;
            const auto& ids = oscillator[side];
            panel({x,76,x+307,448},side ? L"OSCILLATOR B" : L"OSCILLATOR A",accent);
            if (factory) toggle(ids[0],x+252,82,42,accent,L"On");
            add(waveChoice(side),x+13,110,181,45,accent,L"Graintable");
            add(ids[4],x+13,159,81,37,accent,L"Octave");
            if (factory) {
                add(ids[5],x+104,159,87,37,accent,L"Semitone");
                add(ids[6],x+201,159,93,37,accent,L"Fine");
            } else {
                add(ids[8],x+104,159,190,37,accent,L"Loop");
            }
            add(ids[1],x+15,334,277,37,accent,L"Index");
            add(ids[2],x+15,374,89,69,ice,L"Motion",true);
            add(ids[3],x+109,374,89,69,amber,L"Shift",true);
            add(ids[7],x+203,374,89,69,accent,L"Level",true);
        }
        constexpr std::array filter {
            std::array{fModeA,cutoffA,resA,envA,trackA},
            std::array{fModeB,cutoffB,resB,envB,trackB}
        };
        for (int side=0; side<2; ++side) {
            const int x = 814;
            const int y = 76+151*side;
            const auto accent = side ? amber : ice;
            const auto& ids = filter[side];
            panel({x,y,1144,y+141},side ? L"FILTER B" : L"FILTER A",accent);
            add(ids[0],x+15,y+42,137,39,accent,L"Mode");
            if (factory) toggle(ids[3],x+17,y+83,58,accent,L"Env");
            else add(ids[3],x+15,y+79,137,30,accent,L"Envelope");
            add(ids[4],x+15,y+107,137,29,accent,L"Key track");
            add(ids[1],x+162,y+81,72,58,accent,L"Cutoff",true);
            add(ids[2],x+240,y+81,77,58,accent,L"Resonance",true);
        }
        panel({814,378,1144,714},L"SHAPER & ROUTING",mint);
        add(shaper,829,421,110,43,mint,L"Shaper");
        add(drive,950,421,82,37,amber,L"Drive");
        add(spread,1043,421,86,37,mint,L"Spread");
        if (factory) {
            toggle(routeAFilter,829,481,145,ice,L"A to Filter B");
            toggle(routeAShaper,985,481,144,ice,L"A to Shaper");
            toggle(routeBFilter,829,515,145,amber,L"B to Filter B");
            toggle(routeIntoShaper,985,515,144,amber,L"Filter B to Shaper");
        } else {
            add(route,829,480,145,43,ice,L"Filter routing");
            add(shaperPosition,985,480,144,43,amber,L"Shaper position");
        }
        panel({16,460,313,714},L"ENVELOPE",mint);
        constexpr auto captions = std::array{L"Attack",L"Decay",L"Sustain",L"Release"};
        const auto envAccent = envelopeLane_==0 ? ice : envelopeLane_==1 ? amber : mint;
        for (int knob=0; knob<4; ++knob)
            add(static_cast<Param>(attackA+4*envelopeLane_+knob),29+68*knob,632,64,74,
                envAccent,captions[knob],true);
        for (int side=0; side<2; ++side) {
            const int x = 325+244*side;
            const auto accent = side ? amber : ice;
            panel({x,460,x+232,714},side ? L"MODULATOR B" : L"MODULATOR A",accent);
            if (factory) toggle(side ? modOnB : modOnA,x+178,466,42,accent,L"On");
            add(side ? shapeB : shapeA,x+13,497,206,39,accent,L"Curve");
            const bool useMacro = side && layoutMacro_;
            add(useMacro ? riffMacro : side ? rateB : rateA,x+13,629,74,77,ice,
                useMacro ? L"Macro rate" : L"Rate",true);
            toggle(side ? syncB : syncA,x+96,648,51,accent,L"Sync");
            toggle(side ? oneShotB : oneShotA,x+155,648,64,accent,L"1-shot");
        }
    }
    void buildModulation() {
        constexpr std::array modulators {
            std::array{shapeA,rateA,depthA,targetA,scopeA,syncA,oneShotA,modOnA},
            std::array{shapeB,rateB,depthB,targetB,scopeB,syncB,oneShotB,modOnB}
        };
        const bool factory = layoutReference_;
        for (int side=0; side<2; ++side) {
            const int x = 24+562*side;
            const auto accent = side ? amber : ice;
            const auto& mod = modulators[side];
            panel({x,76,x+550,403},side ? L"Modulator B" : L"Modulator A",accent);
            add(mod[0],x+171,88,245,43,accent,L"Curve");
            if (factory) add(mod[7],x+430,88,101,43,accent,L"Modulator");
            const bool useMacro = side && layoutMacro_;
            add(useMacro ? riffMacro : mod[1],x+16,253,96,113,accent,useMacro ? L"Macro Rate" : L"Rate",true);
            add(mod[4],x+133,256,114,43,accent,L"Oscillators");
            add(mod[5],x+133,317,114,43,accent,L"Tempo Sync");
            add(mod[6],x+267,317,114,43,accent,L"One Shot");
            if (factory) {
                add(side ? modLevel : modPitch,x+267,256,114,43,accent,side ? L"Level" : L"Pitch");
                add(side ? modCutoff : modIndex,x+401,256,130,43,accent,side ? L"Filter Cutoff" : L"Index");
                add(side ? modMotion : modShift,x+401,317,130,43,accent,side ? L"Motion" : L"Shift");
                if (side) add(modCross,x+401,365,130,35,accent,L"Mod A Amount");
            } else {
                add(mod[3],x+267,256,114,43,accent,L"Target");
                add(mod[2],x+419,253,102,113,accent,L"Depth",true);
            }
        }
        panel({24,417,574,586},L"Velocity");
        panel({586,417,1136,586},L"Mod wheel");
        if (factory) {
            add(velocityScope,42,458,155,43,ice,L"Oscillators");
            add(velocityAttack,214,458,155,43,ice,L"Attack");
            add(velocityShift,386,458,169,43,ice,L"Shift");
            add(velocityEnv,42,515,155,43,ice,L"Filter Envelope");
            add(velocityMod,214,515,155,43,ice,L"Modulators");
            add(refVelocityA,386,515,78,43,ice,L"Level A");
            add(refVelocityB,476,515,79,43,amber,L"Level B");
            add(wheelScope,604,458,155,43,ice,L"Oscillators");
            add(wheelIndex,776,458,155,43,ice,L"Index");
            add(wheelShift,948,458,169,43,ice,L"Shift");
            add(wheelFilter,604,515,155,43,ice,L"Filter");
            add(wheelMod,776,515,155,43,ice,L"Modulators");
            if (layoutRackMacros_) add(modWheel,948,515,169,43,amber,L"Wheel position");
            panel({24,600,574,706},L"Filter envelope");
            add(refEnvAmount,42,648,244,43,ice,L"Amount");
            add(envInvert,309,648,246,43,ice,L"Invert");
            panel({586,600,813,706},L"Pitch bend");
            add(refBendRange,604,648,191,43,ice,L"Range");
        } else {
            add(velocity,42,458,513,43,ice,L"Amount");
            add(wheelDepth,604,458,513,43,ice,L"Amount");
        }
    }
    void fxGroup(const wchar_t* name, int y, std::initializer_list<Param> ids, int groupHeight = 143) {
        panel({323,y,1116,y+groupHeight},name);
        const int cell = 755 / static_cast<int>(ids.size());
        int column = 0;
        for (const auto id : ids)
            add(id,342+cell*column++,y+42,cell-12,groupHeight-51,ice,nullptr,true);
    }
    void buildFx() {
        const auto& effect = effects[effect_];
        panel({303,76,1136,706},effect.name);
        add(effect.power,974,87,142,43,mint,L"Insert State");
        switch (effect.power) {
            case screamEnabled:
                fxGroup(L"Damage",143,{screamDamageOn,screamType,screamDamage,screamP1,screamP2,screamMaster});
                fxGroup(L"Cut",301,{screamCut,screamLow,screamMid,screamHigh});
                fxGroup(L"Body",459,{screamBody,screamBodyType,screamRes,screamScale,screamAuto});
                break;
            case chorusEnabled:
                fxGroup(L"Delay modulation",143,{chorusMode,chorusSync,chorusRate,chorusDelay,chorusDepth,chorusFeedback});
                break;
            case chorus2Enabled:
                fxGroup(L"Delay modulation",143,{chorus2Mode,chorus2Sync,chorus2Rate,chorus2Delay,chorus2Depth,chorus2Feedback});
                break;
            case quartetMode:
                fxGroup(L"Delay modulation",143,{quartetDelay,quartetDepth,quartetRate,quartetFeedback});
                fxGroup(L"Routing",301,{quartetStereo,quartetWidth,quartetMix});
                break;
            case echoMode:
                fxGroup(L"Timing, mix and stereo",143,{echoTime,echoSync,echoKeepPitch,echoRightTime,echoWet,
                    echoPingPong,echoPingPongPan},101);
                fxGroup(L"Input and CV",251,{echoInputMode,echoTrigger,echoRoll,echoTriggerCvSource,
                    echoRollCvSource,echoDelayCvSource,echoDelayCvAmount},101);
                fxGroup(L"Delay modulation",359,{echoEnvelope,echoWobble,echoLfoRate,echoLfoAmount},101);
                fxGroup(L"Filter and diffusion",467,{echoFilter,echoFrequency,echoResonance,echoDiffuse,
                    echoDiffuseSpread,echoDiffuseAmount},101);
                fxGroup(L"Feedback, drive and CV",575,{echoFeedback,echoRightFeedback,echoDrive,echoDriveType,echoDucking,
                    echoFilterCvSource,echoFilterCvAmount},101);
                break;
            case audiomaticPower:
                fxGroup(L"Colour",143,{audiomaticMode,audiomaticTransform});
                fxGroup(L"Signal",301,{audiomaticInput,audiomaticOutput,audiomaticMix});
                break;
            case stereoSwapOn:
                break;
            case sweeperDryOn:
                fxGroup(L"Sweep",143,{sweeperFlanger,sweeperFreq,sweeperSpread,sweeperFeedback,sweeperWet,sweeperDryVolume});
                fxGroup(L"Routing",301,{sweeperFreqCvSource,sweeperFreqCv,sweeperPolarity,sweeperMuteDry,sweeperStereo});
                fxGroup(L"Phaser modulation",459,{sweeperPhaserStages,sweeperBandwidth,sweeperLfoWave,
                    sweeperLfoRate,sweeperLfoDepth,sweeperEnvelopeRate,sweeperEnvelopeDepth});
                break;
            case d11Enabled:
                fxGroup(L"Distortion",143,{d11Amount,d11Foldback});
                break;
            case bvEnabled:
                add(bvVocoder,805,87,150,43,mint,L"Mode");
                if (layoutVocoder_) {
                    if (layoutBvFft_)
                        fxGroup(L"Left carrier · Right modulator",143,
                            {bvFft,bvShift,bvEmphasis,bvAttack,bvDecay,bvFreeze,bvMix,bvCenter});
                    else
                        fxGroup(L"Left carrier · Right modulator",143,
                            {bvBands,bvFft,bvShift,bvEmphasis,bvAttack,bvDecay,bvFreeze,bvMix,bvCenter});
                } else if (layoutBvFft_) fxGroup(L"Filter bank",143,{bvFft,bvShift});
                else fxGroup(L"Filter bank",143,{bvBands,bvFft,bvShift});
                panel({323,302,1116,688},L"Band levels",amber);
                for (int band = 0; band < (layoutBvFft_ ? 32 : 4 << layoutBvBands_); ++band) {
                    const int x = 342+94*(band%8);
                    const int y = 350+82*(band/8);
                    add(static_cast<Param>(bvBand01+band),x,y,83,72,amber,nullptr,true);
                }
                break;
            case phaserEnabled:
                add(phaserMonoInput,805,87,150,43,mint,L"Input");
                fxGroup(L"Phase",143,{phaserFreq,phaserWidth,phaserSplit,phaserFeedback});
                fxGroup(L"Modulation",301,{phaserSync,phaserRate,phaserAmount});
                break;
            case delayEnabled:
                fxGroup(L"Time",143,{delaySync,delaySteps,delayTriplet,delayTime});
                fxGroup(L"Signal",301,{delayFeedback,delayPan,delayMix});
                break;
            case synchronousDelayEnabled:
                fxGroup(L"Synced stereo delay",143,{synchronousDelayDivision,synchronousDelayAmount,
                        synchronousDelayFeedback,synchronousDelayMaster});
                break;
            case synchronousFilterVerbEnabled:
                fxGroup(L"Filter and reverb",143,{synchronousFilterVerbMix,synchronousFilterVerbAmount,
                        synchronousFilterVerbDecay});
                break;
            case eqEnabled:
                fxGroup(L"High pass",143,{eqHighpass,eqHighpassFreq});
                fxGroup(L"High shelf",301,{eqHighShelf,eqHighShelfFreq,eqHighShelfGain});
                break;
            case imagerEnabled:
                fxGroup(L"Stereo bands",143,{imagerLow,imagerHigh,imagerFrequency,imagerMonitor});
                break;
            case limiterEnabled:
                fxGroup(L"Levels",143,{limiterInput,limiterOutput,limiterSoftClip,limiterSoftAmount});
                fxGroup(L"Detector",301,{limiterDetector,limiterAttack,limiterRelease});
                break;
            case rv7On:
                fxGroup(L"Reverb",143,{rv7Algorithm,rv7Size,rv7Damping,rv7Decay,rv7Mix});
                break;
            case unisonOn:
                fxGroup(L"Voice spread",143,{unisonVoices,unisonDetune,unisonMix});
                break;
            case rvPlateMode:
                fxGroup(L"Plate",143,{rvPlateMix,rvPlateDecay,rvPlatePredelay,rvPlateDamp,rvPlateLowDamp,rvPlateHighEq});
                fxGroup(L"Gate",301,{rvPlateGate,rvPlateGateThreshold,rvPlateGateAttack,rvPlateGateDecay,
                    rvPlateGateHighPass,rvPlateGateHold,rvPlateGateRelease});
                fxGroup(L"Equalizer",459,{rvPlateEq,rvPlateEqLowGain,rvPlateEqLowFreq,rvPlateEqParamGain,
                    rvPlateEqParamFreq,rvPlateEqParamQ});
                break;
            case convolutionMode:
                fxGroup(L"Theatre Rear",143,{convolutionVariant,convolutionMix});
                if (layoutConvolutionVariant_ == 1)
                    fxGroup(L"MM07 response",301,{convolutionDecay,convolutionHighEq});
                break;
            case roomMode:
                fxGroup(L"Reverb",143,{roomMix,roomDecay,roomDamp,roomHighEq});
                fxGroup(L"Room",301,{roomShape,roomSize,roomDiffusion,roomPredelay,roomModAmount});
                fxGroup(L"Early reflections",459,{roomErToLate,roomErLevel});
                break;
            case mCompMode:
                fxGroup(L"Compression",143,{mCompInput,mCompThreshold,mCompRatio,mCompKnee,mCompOutput});
                fxGroup(L"Timing",301,{mCompAttack,mCompRelease,mCompAdapt});
                break;
            case comp01Mode:
                fxGroup(L"Compression",143,{comp01Ratio,comp01Threshold,comp01Attack,comp01Release});
                break;
            case ottEnabled:
                add(ottCrossover,749,87,206,43,mint,L"Crossover");
                fxGroup(L"Global dynamics",143,{ottInput,ottDepth,ottThreshold,ottUpward,ottDownward,ottTime,ottGain,ottMix});
                for (int band = 0; band < static_cast<int>(ottBands.size()); ++band) {
                    const auto& ids = ottBands[band];
                    const auto accent = ottBandColors[band];
                    const int y = ottBandY(band);
                    panel({323,y,1116,y+113},ottBandNames[band],accent);
                    add(ids.threshold,760,y+39,99,69,accent,L"Threshold trim",true);
                    add(ids.gain,867,y+39,99,69,accent,L"Band gain",true);
                    toggle(ids.up,978,y+43,118,accent,L"Upward");
                    toggle(ids.down,978,y+77,118,accent,L"Downward");
                }
                break;
            default: {
                const auto eq = effect.power;
                add(static_cast<Param>(eq+1),809,87,140,43,ice,L"Low Cut");
                constexpr std::array titles {L"Low shelf",L"Parametric 1",L"Parametric 2",L"High shelf"};
                for (int band=0; band<4; ++band) {
                    const auto id = static_cast<Param>(eq+2+band*4);
                    const int y = 143+131*band;
                    panel({323,y,1116,y+116},titles[band]);
                    add(id,342,y+46,153,43,ice,L"Band");
                    add(static_cast<Param>(id+1),531,y+46,153,43,ice,L"Frequency");
                    add(static_cast<Param>(id+2),721,y+46,153,43,ice,L"Gain");
                    add(static_cast<Param>(id+3),910,y+46,178,43,ice,L"Q");
                }
                break;
            }
        }
    }
    void buildControls() {
        controls_.clear();
        panels_.clear();
        layoutReference_ = reference();
        layoutMacro_ = rateMacro();
        layoutRackMacros_ = hasRackMacros(snapshot_);
        layoutBvBands_ = choice(snapshot_,bvBands);
        layoutVocoder_ = snapshot_[bvVocoder] >= .5f;
        layoutBvFft_ = snapshot_[bvFft] >= .5f;
        layoutConvolutionVariant_ = choice(snapshot_,convolutionVariant);
        add(soundSource,702,7,149,47,ice,L"Source");
        switch (page_) {
            case Page::Synth: buildSynth(); break;
            case Page::Modulation:
                buildModulation();
                if (layoutRackMacros_) {
                    panel({825,600,1136,706},L"Rack macros",amber);
                    constexpr std::array labels {L"Rotary 1",L"Rotary 2",L"Rotary 3",L"Rotary 4"};
                    for (int i = 0; i < 4; ++i) {
                        const auto x = 839 + i * 73;
                        const auto id = static_cast<Param>(rackRotary1 + i);
                        controls_.push_back({id,{x,638,x+64,669},Kind::Slider,amber,labels[i]});
                    }
                    toggle(rackSwitch1,839,673,137,amber,L"Switch 1");
                    toggle(rackSwitch2,985,673,137,amber,L"Switch 2");
                } else if (layoutReference_) {
                    panel({825,600,1136,706},L"Mod B rate macro");
                    add(riffMacroEnabled,843,648,75,43,amber,L"Enabled");
                    add(riffMacroMin,931,648,85,43,amber,L"Min");
                    add(riffMacroMax,1030,648,87,43,amber,L"Max");
                }
                break;
            case Page::FX: buildFx(); break;
        }
    }
    POINT logical(int x, int y) const {
        RECT c {};
        GetClientRect(window_,&c);
        return {MulDiv(x,width,std::max(1L,c.right)), MulDiv(y,height,std::max(1L,c.bottom))};
    }
    int hit(POINT point) const {
        for (int i=0;i<static_cast<int>(controls_.size());++i)
            if (PtInRect(&controls_[i].bounds,point)) return i;
        return -1;
    }
    auto rackOrder() const {
        std::array<std::size_t,effects.size()> slots {};
        const auto order = orderedInserts(snapshot_);
        for (std::size_t row=0; row<order.size(); ++row)
            slots[row] = static_cast<std::size_t>(std::ranges::find(effects,order[row],&Effect::order)-effects.begin());
        slots.back() = effects.size()-1;
        return slots;
    }
    void write(Param id, float value) {
        if (!controller_->canEditParameters()) return;
        controller_->beginEdit(id);
        controller_->edit(id,value);
        controller_->endEdit(id);
        refresh();
    }
    void selectEffect(std::size_t index) {
        effect_ = index;
        hover_ = -1;
        buildControls();
        InvalidateRect(window_,nullptr,FALSE);
    }
    static int effectOnStep(Param power) {
        return power == screamEnabled ? static_cast<int>(ScreamPower::on) : 1;
    }
    void toggleEffect(Param power) {
        const int steps = specs[power].steps;
        const int enabled = effectOnStep(power);
        write(power,choice(snapshot_,power) == enabled ? 0.f : static_cast<float>(enabled)/steps);
    }
    void chooseInsert() {
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        int available = 0;
        for (std::size_t i = 0; i < effects.size(); ++i) {
            if (choice(snapshot_,effects[i].power) != effectOnStep(effects[i].power)) {
                AppendMenuW(menu,MF_STRING,1+i,effects[i].name);
                ++available;
            }
        }
        if (!available) AppendMenuW(menu,MF_GRAYED,0,L"All effects are on");
        RECT client {};
        GetClientRect(window_,&client);
        POINT origin {addInsert.left*client.right/width,addInsert.bottom*client.bottom/height};
        ClientToScreen(window_,&origin);
        const auto choice = TrackPopupMenu(menu,TPM_RETURNCMD | TPM_NONOTIFY,origin.x,origin.y,0,window_,nullptr);
        DestroyMenu(menu);
        if (choice > 0 && choice <= effects.size()) {
            const auto index = static_cast<std::size_t>(choice-1);
            const auto power = effects[index].power;
            write(power,static_cast<float>(effectOnStep(power))/specs[power].steps);
            selectEffect(index);
        }
    }
    void down(int x, int y, WPARAM flags) {
        const auto point = logical(x,y);
        if (PtInRect(&presetButton,point)) {
            finishDrag(false);
            browsePresets();
            return;
        }
        if (PtInRect(&presetPrevious,point) || PtInRect(&presetNext,point)) {
            finishDrag(false);
            stepPreset(PtInRect(&presetNext,point));
            return;
        }
        if (PtInRect(&tabs,point)) {
            finishDrag(false);
            page_ = static_cast<Page>((point.x - tabs.left) / 111);
            hover_ = -1;
            buildControls();
            InvalidateRect(window_,nullptr,FALSE);
            return;
        }
        if (page_ == Page::Synth) {
            if (PtInRect(&envelopeTabs,point)) {
                finishDrag(false);
                envelopeLane_ = (point.x-envelopeTabs.left) / envelopeTabWidth;
                hover_ = -1;
                buildControls();
                InvalidateRect(window_,nullptr,FALSE);
                return;
            }
            for (int side=0; side<2; ++side) {
                const auto left = waveStep(side,false);
                const auto right = waveStep(side,true);
                if (PtInRect(&left,point) || PtInRect(&right,point)) {
                    const auto id = waveChoice(side);
                    const int steps = specs[id].steps;
                    const int next = (choice(snapshot_,id)+(PtInRect(&right,point) ? 1 : steps)) % (steps+1);
                    write(id,float(next)/steps);
                    return;
                }
            }
        }
        if (page_ == Page::FX && PtInRect(&addInsert,point)) {
            finishDrag(false);
            chooseInsert();
            return;
        }
        if (page_ == Page::FX && point.x >= 34 && point.x < 277 && point.y >= rackTop &&
            point.y < rackTop + rackRow * static_cast<int>(effects.size()) && (point.y-rackTop)%rackRow < rackRow-3) {
            finishDrag(false);
            const auto index = rackOrder()[(point.y-rackTop)/rackRow];
            if (point.x < 72) toggleEffect(effects[index].power);
            else selectEffect(index);
            return;
        }
        if (!controller_->canEditParameters()) return;
        const int i = hit(point);
        if (i<0) return;
        const auto& control=controls_[i];
        const auto id=control.id;
        if (flags&MK_CONTROL) { write(id,specs[id].initial); return; }
        if (id == echoTrigger) {
            dragged_ = i;
            dragEditRevision_ = controller_->parameterEditRevision();
            controller_->beginEdit(id);
            controller_->edit(id,1.);
            SetCapture(window_);
            refresh();
            return;
        }
        if (control.kind==Kind::Choice || control.kind==Kind::Switch) {
            if (control.kind==Kind::Switch || specs[id].steps==1)
                write(id,controller_->getParamNormalized(id)>=0.5 ? 0.f : 1.f);
            else
                popup(control);
            return;
        }
        dragged_=i;
        moved_=false;
        fineDrag_=(flags & MK_SHIFT) != 0;
        startX_=point.x;
        startY_=point.y;
        startValue_=static_cast<float>(controller_->getParamNormalized(id));
        dragEditRevision_ = controller_->parameterEditRevision();
        controller_->beginEdit(id);
        SetCapture(window_);
    }
    void loadOrSavePreset(const std::filesystem::path& path, bool save) {
        if (path.empty()) return;
        const auto key = presetKey(path);
        if (save ? controller_->savePreset(path,key) : controller_->openPreset(path,key)) {
            refresh();
            InvalidateRect(window_,nullptr,FALSE);
        } else {
            MessageBoxW(window_,save ? L"The preset could not be saved." :
                        L"Select a valid Grain Relay VST3 preset.",L"Grain Relay",MB_ICONERROR);
        }
    }
    void stepPreset(bool forward) {
        const auto resources = resourceDirectory();
        if (resources.empty()) return;
        std::vector<std::filesystem::path> paths;
        addPresetMenu(nullptr,resources / L"Presets",paths);
        if (paths.empty()) return;
        const auto& active = controller_->factoryPresetKey();
        const auto current = std::ranges::find_if(paths,[&](const auto& path) { return presetKey(path) == active; });
        const auto index = current == paths.end() ? (forward ? 0 : paths.size()-1) :
            (static_cast<std::size_t>(current-paths.begin())+(forward ? 1 : paths.size()-1)) % paths.size();
        loadOrSavePreset(paths[index],false);
    }
    void browsePresets() {
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu,MF_STRING,1,L"Open VST3 Preset…");
        AppendMenuW(menu,MF_STRING,2,L"Save Preset As…");
        if (controller_->hasWorkingPatch()) AppendMenuW(menu,MF_STRING,4,L"Return to Working Sound");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        std::vector<std::filesystem::path> paths;
        const auto resources = resourceDirectory();
        if (!resources.empty()) addPresetMenu(menu,resources / L"Presets",paths);
        if (paths.empty()) AppendMenuW(menu,MF_GRAYED,3,L"Factory library is unavailable");
        RECT client {};
        GetClientRect(window_,&client);
        POINT origin {presetButton.left * client.right / width,presetButton.bottom * client.bottom / height};
        ClientToScreen(window_,&origin);
        const auto id = TrackPopupMenu(menu,TPM_RETURNCMD | TPM_NONOTIFY,origin.x,origin.y,0,window_,nullptr);
        DestroyMenu(menu);
        std::filesystem::path path;
        if (id == 4) {
            if (controller_->returnToWorkingPatch()) {
                refresh();
                InvalidateRect(window_,nullptr,FALSE);
            }
            return;
        }
        if (id >= 100 && static_cast<std::size_t>(id - 100) < paths.size()) {
            path = paths[static_cast<std::size_t>(id - 100)];
        } else if (id == 1 || id == 2) {
            std::array<wchar_t,32768> filename {};
            OPENFILENAMEW dialog {};
            dialog.lStructSize = sizeof(dialog);
            dialog.hwndOwner = window_;
            dialog.lpstrFilter = L"Grain Relay Preset (*.vstpreset)\0*.vstpreset\0\0";
            dialog.lpstrFile = filename.data();
            dialog.nMaxFile = static_cast<DWORD>(filename.size());
            dialog.lpstrDefExt = L"vstpreset";
            dialog.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (id == 1 ? OFN_FILEMUSTEXIST : OFN_OVERWRITEPROMPT);
            if (id == 1 ? !GetOpenFileNameW(&dialog) : !GetSaveFileNameW(&dialog)) return;
            path = filename.data();
        }
        loadOrSavePreset(path,id == 2);
    }
    void move(int x, int y) {
        const auto pos=logical(x,y);
        const auto hover=hit(pos);
        if (hover_!=hover) {
            hover_=hover;
            InvalidateRect(window_,nullptr,FALSE);
            TRACKMOUSEEVENT track {sizeof(track),TME_LEAVE,window_,0};
            TrackMouseEvent(&track);
        }
        if (dragged_<0) return;
        if (dragEditRevision_ != controller_->parameterEditRevision()) {
            finishDrag(false);
            return;
        }
        const auto& control=controls_[dragged_];
        if (control.id == echoTrigger) return;
        if (!moved_ && std::abs(pos.x-startX_)+std::abs(pos.y-startY_)<2) return;
        moved_=true;
        const float delta = control.kind==Kind::Dial
            ? static_cast<float>((pos.x-startX_) + (startY_-pos.y)) / 136.f
            : static_cast<float>(pos.x-startX_) / std::max(50L,control.bounds.right-control.bounds.left);
        controller_->edit(control.id,startValue_+delta*(fineDrag_ ? 0.15f : 1.f));
        refresh();
    }
    void finishDrag(bool) {
        if (dragged_<0) return;
        const auto id = controls_[dragged_].id;
        dragged_=-1;
        if (id == echoTrigger && dragEditRevision_ == controller_->parameterEditRevision())
            controller_->edit(id,0.);
        controller_->endEdit(id);
        if (GetCapture()==window_) ReleaseCapture();
        if (window_) refresh();
    }
    void popup(const Control& control) {
        const auto menu=CreatePopupMenu();
        if (!menu) return;
        const auto steps=specs[control.id].steps;
        const auto current=int(std::round(controller_->getParamNormalized(control.id)*steps));
        for (int n=0;n<=steps;++n)
            AppendMenuW(menu,MF_STRING | (n==current ? MF_CHECKED : 0),static_cast<UINT_PTR>(n+1),
                        editorValue(control.id,double(n)/steps).c_str());
        POINT mouse;
        GetCursorPos(&mouse);
        const int selected=TrackPopupMenu(menu,TPM_RETURNCMD | TPM_LEFTALIGN | TPM_NONOTIFY,mouse.x,mouse.y,0,window_,nullptr);
        DestroyMenu(menu);
        if (selected>0) write(control.id,float(selected-1)/steps);
    }
    bool wheel(int x, int y, float motion) {
        const int i=hit(logical(x,y));
        if (i<0) return false;
        const auto id=controls_[i].id;
        if (id == echoTrigger) return false;
        const float delta=specs[id].steps?1.f/specs[id].steps:0.035f;
        write(id,float(controller_->getParamNormalized(id))+delta*motion);
        return true;
    }
    void refresh() {
        const auto& presetKey = controller_->activePresetKey();
        bool changed = activePresetKey_ != presetKey;
        if (changed) activePresetKey_ = presetKey;
        for (std::size_t i=0;i<snapshot_.size();++i) {
            const auto v=float(controller_->getParamNormalized(static_cast<Vst::ParamID>(i)));
            changed=changed||v!=snapshot_[i];
            snapshot_[i]=v;
        }
        if (dragged_ < 0 && (layoutReference_ != reference() ||
            (page_ != Page::FX && layoutMacro_ != rateMacro()) ||
            (page_ == Page::Modulation && layoutRackMacros_ != hasRackMacros(snapshot_)) ||
            (page_ == Page::FX && effects[effect_].power == convolutionMode &&
                layoutConvolutionVariant_ != choice(snapshot_,convolutionVariant)) ||
            (page_ == Page::FX && effects[effect_].power == bvEnabled &&
                (layoutBvBands_ != choice(snapshot_,bvBands) || layoutVocoder_ != (snapshot_[bvVocoder] >= .5f) ||
                 layoutBvFft_ != (snapshot_[bvFft] >= .5f))))) {
            hover_ = -1;
            buildControls();
            changed = true;
        }
        if (changed && window_) InvalidateRect(window_,nullptr,FALSE);
    }
    void card(HDC dc, const Panel& panel) {
        const auto r = panel.bounds;
        block(dc,r,panelColor);
        block(dc,{r.left+1,r.top+1,r.right-1,r.top+35},raised);
        block(dc,{r.left+1,r.top+35,r.right-1,r.top+36},background);
        edge(dc,r,borders);
        block(dc,{r.left+1,r.top+1,r.left+4,r.top+35},panel.accent);
        print(dc,panel.title,{r.left+13,r.top+1,r.right-12,r.top+35},section_,panel.accent);
    }
    void button(HDC dc, RECT r, const wchar_t* caption, bool active=false, COLORREF accent=ice) {
        block(dc,r,active?raised:fieldColor);
        edge(dc,r,active?accent:borders);
        print(dc,caption,r,numeric_,active?accent:muted,DT_CENTER);
    }
    void stepButton(HDC dc, RECT r, bool forward, COLORREF accent) {
        block(dc,r,fieldColor);
        edge(dc,r,borders);
        const LONG x = (r.left+r.right)/2;
        const LONG y = (r.top+r.bottom)/2;
        const LONG direction = forward ? 1 : -1;
        const POINT points[] {{x-3*direction,y-4},{x-3*direction,y+4},{x+4*direction,y}};
        const auto brush = CreateSolidBrush(accent);
        const auto previousBrush = SelectObject(dc,brush);
        const auto previousPen = SelectObject(dc,GetStockObject(NULL_PEN));
        Polygon(dc,points,static_cast<int>(std::size(points)));
        SelectObject(dc,previousPen);
        SelectObject(dc,previousBrush);
        DeleteObject(brush);
    }
    void drawControl(HDC dc, const Control& control, bool hot) {
        const auto r = control.bounds;
        const auto id = control.id;
        const auto v = snapshot_[id];
        const auto accent = control.accent;
        const auto name = control.caption ? std::wstring(control.caption) : label(id);
        const auto value = editorValue(id,v);
        if (control.kind == Kind::Dial) {
            print(dc,name,{r.left,r.bottom-31,r.right,r.bottom-15},small_,text,DT_CENTER);
            print(dc,value,{r.left,r.bottom-15,r.right,r.bottom},numeric_,hot?text:accent,DT_CENTER);
            return;
        }
        if (control.kind == Kind::Switch) {
            const bool active = v >= .5f;
            button(dc,r,!active && name == L"On" ? L"Off" : name.c_str(),active,accent);
            if (hot) edge(dc,r,accent);
            return;
        }
        if (control.kind == Kind::Choice) {
            print(dc,name,{r.left,r.top,r.right,r.top+17},small_,muted);
            const RECT field {r.left,r.top+18,r.right,std::min(r.bottom-1,r.top+46)};
            block(dc,field,hot?raised:fieldColor);
            const bool toggle = specs[id].steps == 1 && id != patternA && id != patternB && id != soundSource &&
                id != bvVocoder && id != bvCenter && id != phaserMonoInput && id != sweeperFlanger && id != quartetStereo;
            const bool active = v >= .5f;
            edge(dc,field,hot?accent:borders);
            if (toggle) {
                const int y = (field.top+field.bottom)/2;
                block(dc,{field.left+9,y-3,field.left+15,y+3},active?accent:borders);
                print(dc,value,{field.left+21,field.top,field.right-4,field.bottom},
                    normal_,active?accent:muted);
            } else {
                print(dc,value,{field.left+8,field.top,field.right-20,field.bottom},normal_,text);
                print(dc,specs[id].steps == 1 ? L"↔" : L"▾",
                    {field.right-18,field.top,field.right-4,field.bottom},normal_,muted,DT_CENTER);
            }
            return;
        }
        SIZE valueSize {};
        const auto previous = SelectObject(dc,numeric_);
        GetTextExtentPoint32W(dc,value.c_str(),static_cast<int>(value.size()),&valueSize);
        SelectObject(dc,previous);
        print(dc,name,{r.left,r.top,r.right-valueSize.cx-4,r.top+17},small_,muted);
        print(dc,value,{r.left,r.top,r.right,r.top+17},numeric_,text,DT_RIGHT);
        const int y=r.top+26;
        const int stop=r.left+int(std::round((r.right-r.left-2)*v))+1;
        const int origin=specs[id].bipolar?(r.left+r.right)/2:r.left;
        block(dc,{r.left,y,r.right,y+3},borders);
        block(dc,{std::min(origin,stop),y,std::max(origin,stop),y+3},accent);
        block(dc,{stop-1,y-3,stop+2,y+6},hot?text:accent);
    }
    void drawRack(HDC dc) {
        card(dc,{{24,76,287,706},L"Effects",mint});
        button(dc,addInsert,L"+ Add effect",false,mint);
        const auto slots = rackOrder();
        for (std::size_t row=0; row<slots.size(); ++row) {
            const auto index = slots[row];
            const auto& slot = effects[index];
            const bool active = choice(snapshot_,slot.power) == effectOnStep(slot.power);
            const LONG start = rackTop+rackRow*static_cast<LONG>(row);
            const RECT r {34,start,277,start+rackRow-3};
            const bool selected = index == effect_;
            if (selected) {
                block(dc,r,raised);
                block(dc,{r.right-2,r.top,r.right,r.bottom},mint);
            } else if (active) {
                block(dc,r,toolbar);
            }
            const int center = (r.top+r.bottom)/2;
            const RECT power {r.left+5,center-8,r.left+33,center+8};
            block(dc,power,active?mint:fieldColor);
            edge(dc,power,active?mint:borders);
            const int thumb = active ? power.right-11 : power.left+3;
            block(dc,{thumb,center-5,thumb+8,center+5},active?fieldColor:muted);
            print(dc,slot.name,{r.left+44,r.top,r.right-53,r.bottom},normal_,active||selected?text:muted);
            const bool mode = specs[slot.power].steps > 1;
            const auto status = active ? L"On" : mode && snapshot_[slot.power]==0 ? L"Bypass" : L"Off";
            print(dc,status,{r.right-55,r.top,r.right-9,r.bottom},small_,active?mint:muted,DT_RIGHT);
        }
    }
    void drawOttBands(HDC dc) {
        constexpr std::array frequencies {
            std::array{L"Below 130 Hz",L"130 Hz – 2.55 kHz",L"Above 2.55 kHz"},
            std::array{L"Below 88.3 Hz",L"88.3 Hz – 2.5 kHz",L"Above 2.5 kHz"}
        };
        const int crossover = choice(snapshot_,ottCrossover);
        const auto thresholds = ThreeBandDynamics::thresholds(snapshot_[ottThreshold],crossover != 0);
        const bool active = snapshot_[ottEnabled] >= .5f;
        for (int band = 0; band < static_cast<int>(ottBands.size()); ++band) {
            const int y = ottBandY(band);
            const auto accent = ottBandColors[band];
            const auto meter = active ? ottMeters_[band] : ThreeBandDynamics::BandMeter {};
            const float level = 20.f * std::log10(std::max(1.e-20f,meter.level));
            const float gain = 20.f * std::log10(std::max(1.e-20f,meter.gain));
            const float threshold = thresholds[band] +
                ThreeBandDynamics::thresholdOffset(snapshot_[ottBands[band].threshold],crossover != 0);
            if (crossover < static_cast<int>(frequencies.size()))
                print(dc,frequencies[crossover][band],{466,y+1,735,y+35},small_,muted);
            const auto labelAndBar = [&](const wchar_t* title, int row, float value,
                                         float minDb, float maxDb, float markDb, bool bipolar) {
                const int line = y+45+33*row;
                const RECT bar {430,line+6,658,line+17};
                const auto pos = [&](float db) {
                    const float normalized = std::clamp((db-minDb)/(maxDb-minDb),0.f,1.f);
                    return bar.left+static_cast<int>((bar.right-bar.left-1)*normalized);
                };
                block(dc,bar,fieldColor);
                edge(dc,bar,borders);
                const int start = bipolar ? pos(0.f) : bar.left+1;
                const int end = pos(value);
                if (start != end && (bipolar || end > start))
                    block(dc,{std::min(start,end),bar.top+2,std::max(start,end),bar.bottom-2},
                        bipolar && value < 0.f ? ice : accent);
                const int mark = pos(markDb);
                block(dc,{mark,bar.top,mark+1,bar.bottom},muted);
                wchar_t readout[24];
                if (value <= -120.f) std::swprintf(readout,std::size(readout),L"−∞ dB");
                else std::swprintf(readout,std::size(readout),L"%+.1f dB",value);
                print(dc,title,{344,line,426,line+24},small_,muted);
                print(dc,readout,{663,line,740,line+24},numeric_,text,DT_RIGHT);
            };
            labelAndBar(L"Input level",0,level,-90.f,12.f,threshold,false);
            labelAndBar(L"Dynamics gain",1,gain,-40.f,40.f,0.f,true);
        }
    }
    static RECT oscDisplay(int side) {
        const int x = oscillatorX(side)+13;
        return {x,202,x+281,326};
    }
    static RECT filterDisplay(int side) {
        const int y = 117 + 151*side;
        return {978,y,1131,y+35};
    }
    FilterMode filterMode(int side) const {
        return static_cast<FilterMode>(choice(snapshot_,side ? fModeB : fModeA));
    }
    RECT modDisplay(int side) const {
        if (page_ == Page::Synth) {
            const int x = 338+244*side;
            return {x,544,x+206,620};
        }
        const int x = 42+562*side;
        return {x,143,x+513,240};
    }
    void drawGraphGrid(HDC dc, RECT r) {
        block(dc,r,fieldColor);
        for (int column=1; column<8; ++column) {
            const int x = r.left+(r.right-r.left)*column/8;
            block(dc,{x,r.top+1,x+1,r.bottom-1},RGB(30,42,54));
        }
        for (int row=1; row<4; ++row) {
            const int y = r.top+(r.bottom-r.top)*row/4;
            block(dc,{r.left+1,y,r.right-1,y+1},row==2?RGB(54,70,82):RGB(30,42,54));
        }
        edge(dc,r,borders);
    }
    void drawDial(Gdiplus::Graphics& graphics, const Control& control, bool hot) {
        using namespace Gdiplus;
        const auto r = control.bounds;
        const float x = (r.left+r.right)*.5f;
        const float area = static_cast<float>(r.bottom-r.top-32);
        const float dialHeight = std::min(area,66.f);
        std::size_t artwork = knobStrips.size();
        switch (control.id) {
            case motionA: case motionB: case resA: case resB:
            case rateA: case rateB: case riffMacro: artwork = 0; break;
            case shiftA: case shiftB: case modPitch: case modIndex: case modShift:
            case modLevel: case modCutoff: case modMotion: case modCross: artwork = 1; break;
            case cutoffA: case cutoffB: artwork = 2; break;
            case drive: case spread: artwork = 3; break;
            default: break;
        }
        if (artwork < knobArtwork_.size() && knobArtwork_[artwork]) {
            const auto& strip = knobStrips[artwork];
            const auto frame = static_cast<int>(std::round(snapshot_[control.id]*(knobFrames-1)));
            const float dialWidth = dialHeight*strip.width/strip.height;
            const RectF target(x-dialWidth*.5f,r.top+(area-dialHeight)*.5f,dialWidth,dialHeight);
            graphics.DrawImage(knobArtwork_[artwork].get(),target,0.f,float(frame*strip.height),
                float(strip.width),float(strip.height),UnitPixel);
            return;
        }
        const float radius = std::min(25.f,area*.43f);
        const float y = r.top+area*.5f;
        const float angle = 138.f+264.f*snapshot_[control.id];
        const float start = specs[control.id].bipolar ? 270.f : 138.f;
        Pen track(color(borders),3.f);
        Pen fill(color(control.accent),3.f);
        track.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        fill.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        const RectF ring(x-radius,y-radius,2*radius,2*radius);
        graphics.DrawArc(&track,ring,138.f,264.f);
        if (std::abs(angle-start) > .1f)
            graphics.DrawArc(&fill,ring,std::min(angle,start),std::abs(angle-start));
        const float capRadius = .76f*radius;
        const RectF cap(x-capRadius,y-capRadius,2*capRadius,2*capRadius);
        LinearGradientBrush surface(cap,color(RGB(84,99,116)),color(RGB(31,40,53)),90.f);
        Pen rim(color(hot?control.accent:borders),1.f);
        graphics.FillEllipse(&surface,cap);
        graphics.DrawEllipse(&rim,cap);
        const float radians = angle*std::numbers::pi_v<float>/180.f;
        const float dx = std::cos(radians);
        const float dy = std::sin(radians);
        Pen pointer(color(hot?text:control.accent),2.1f);
        pointer.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        graphics.DrawLine(&pointer,x+.32f*radius*dx,y+.32f*radius*dy,x+.6f*radius*dx,y+.6f*radius*dy);
    }
    template<class Sample>
    void drawCurve(Gdiplus::Graphics& graphics, RECT r, COLORREF accent, Sample sample,
                   bool unipolar = false, BYTE lineOpacity = 255) {
        using namespace Gdiplus;
        constexpr int points = 193;
        std::array<PointF,points> curve {};
        const float scale = (r.bottom-r.top-16)*.5f;
        const float mid = (r.top+r.bottom)*.5f;
        for (int i=0; i<points; ++i) {
            const float t = static_cast<float>(i)/(points-1);
            const float v = std::clamp(sample(t),-1.f,1.f);
            curve[i] = {r.left+2+t*(r.right-r.left-4),mid-scale*v};
        }
        if (lineOpacity == 255) {
            const float bottom = unipolar ? static_cast<float>(r.bottom-3) : mid;
            GraphicsPath area;
            area.AddLines(curve.data(),points);
            area.AddLine(curve.back(),PointF(curve.back().X,bottom));
            area.AddLine(PointF(curve.back().X,bottom),PointF(curve.front().X,bottom));
            area.CloseFigure();
            SolidBrush shade(color(accent,29));
            graphics.FillPath(&shade,&area);
        }
        Pen line(color(accent,lineOpacity),lineOpacity == 255 ? 1.9f : 1.f);
        graphics.DrawLines(&line,curve.data(),points);
    }
    void drawFilterResponse(Gdiplus::Graphics& graphics, int side) {
        const auto mode = filterMode(side);
        if (mode == FilterMode::amplitudeModulation) return;
        MotionFilter filter;
        filter.prepare(48000.);
        filter.set(mode,MotionFilter::cutoffOctaves(snapshot_[side ? cutoffB : cutoffA]),snapshot_[side ? resB : resA]);
        drawCurve(graphics,filterDisplay(side),side ? amber : ice,[&](float position) {
            const double magnitude = std::max(0.00001,filter.responseMagnitude(30.0*std::pow(600.0,position)));
            return static_cast<float>((20.0*std::log10(magnitude)+12.0)/30.0);
        },true);
    }
    const ReferenceBank::Table* table(int side) const {
        return layoutReference_ ? ReferenceBank::get().table(choice(snapshot_,side ? refWaveB : refWaveA)) : nullptr;
    }
    int selectedGrain(int side, int count) const {
        return static_cast<int>(snapshot_[side ? indexB : indexA]*(count-1));
    }
    void drawOscillator(Gdiplus::Graphics& graphics, int side) {
        auto r = oscDisplay(side);
        r.left += 8;
        r.right -= 8;
        r.bottom -= 15;
        const auto accent = side ? amber : ice;
        const float index = snapshot_[side ? indexB : indexA];
        if (const auto* ref = table(side)) {
            const auto& wave = ref->wave;
            const auto& band = wave.bands[8];
            if (wave.grainCount < 1 || band.period <= 0 || wave.pcm.empty()) return;
            const int selected = selectedGrain(side,wave.grainCount);
            const auto sample = [&](int grain, float phase) {
                const auto offset = std::int64_t{band.grid} + std::int64_t{grain} * band.period;
                const auto i = offset+static_cast<int>(phase*(band.period-1));
                return i >= 0 && static_cast<std::size_t>(i) < wave.pcm.size()
                    ? wave.pcm[static_cast<std::size_t>(i)]/32768.f : 0.f;
            };
            float peak = 0.04f;
            for (int point=0; point<192; ++point)
                peak = std::max(peak,std::abs(sample(selected,point/191.f)));
            const int stride = std::max(1,wave.grainCount/24);
            for (int layer=-3; layer<=3; ++layer) {
                const int nearby = selected+stride*layer;
                if (layer == 0 || nearby < 0 || nearby >= wave.grainCount) continue;
                auto ghost = r;
                OffsetRect(&ghost,layer*2,layer*3);
                drawCurve(graphics,ghost,accent,[&](float phase) {
                    return .66f*sample(nearby,phase)/peak;
                },false,static_cast<BYTE>(78-12*std::abs(layer)));
            }
            drawCurve(graphics,r,accent,[&](float phase) {
                return .82f*sample(selected,phase)/peak;
            });
        } else {
            const int wave = choice(snapshot_,side ? waveB : waveA);
            drawCurve(graphics,r,accent,[&](float phase) {
                return WaveBank::get().sample(wave,WaveBank::bandCount-1,index*(WaveBank::grainCount-1),phase);
            });
        }
    }
    void drawModulator(Gdiplus::Graphics& graphics, int side) {
        const auto r = modDisplay(side);
        const auto accent = side ? amber : ice;
        const auto id = choice(snapshot_,side ? shapeB : shapeA);
        if (layoutReference_) {
            if (const auto* shape = ReferenceBank::get().shape(id); shape && !shape->knots.empty()) {
                modulation_reference::Lfo lfo;
                const modulation_reference::Curve curve {shape->knots.data(),shape->knots.size(),shape->linear};
                drawCurve(graphics,r,accent,[&](float phase) {
                    lfo.seek(curve,phase*shape->knots.back().phase,true);
                    return lfo.value(curve);
                });
            }
        } else {
            Lfo lfo;
            drawCurve(graphics,r,accent,[&](float phase) {
                return lfo.tick(id,0.f,true,false,120.f,48000.,true,15.99999*phase);
            });
        }
    }
    void drawEnvelope(Gdiplus::Graphics& graphics) {
        const auto id = static_cast<Param>(attackA+4*envelopeLane_);
        const float attack = .015f+.26f*snapshot_[id];
        const float decay = .08f+.235f*snapshot_[id+1];
        const float release = .05f+.26f*snapshot_[id+3];
        const int sustainStep = modulation_reference::envelopeIndex(snapshot_[id+2]);
        const float sustain = modulation_reference::envelopeCoefficients(sustainStep,48000.).sustain;
        const auto envelope = [&](float t) {
            if (t < attack) return t/attack;
            if (t < attack+decay)
                return std::lerp(sustain,1.f,std::exp(-5.5f*(t-attack)/decay));
            if (t > 1.f-release)
                return sustain*std::exp(-5.5f*(t-1.f+release)/release);
            return sustain;
        };
        drawCurve(graphics,envelopeDisplay,envelopeLane_==0 ? ice : envelopeLane_==1 ? amber : mint,
            [&](float t) { return 2.f*envelope(t)-1.f; },true);
    }
    void drawRouting(HDC dc) {
        const RECT field {829,548,1130,702};
        block(dc,field,fieldColor);
        edge(dc,field,borders);
        const auto set = [&](Param id) { return snapshot_[id] >= .5f; };
        const auto wire = [&](bool active, COLORREF accent, std::initializer_list<POINT> path) {
            const auto pen = CreatePen(PS_SOLID,active ? 2 : 1,active ? accent : borders);
            const auto previous = SelectObject(dc,pen);
            Polyline(dc,path.begin(),static_cast<int>(path.size()));
            SelectObject(dc,previous);
            DeleteObject(pen);
        };
        const bool a = set(refOnA);
        const bool b = set(refOnB);
        const bool filterB = (a && set(routeAFilter)) || (b && set(routeBFilter));
        const bool shaped = (a && set(routeAShaper)) || (filterB && set(routeIntoShaper));
        wire(a && set(routeAFilter),ice,{{894,568},{903,568},{903,619},{913,619}});
        wire(a && set(routeAShaper),ice,{{894,566},{974,566},{974,570},{992,570}});
        wire(a && !set(routeAFilter) && !set(routeAShaper),ice,{{868,580},{868,601},{1040,601},{1040,671},{1060,671}});
        wire(b && set(routeBFilter),amber,{{894,641},{905,641},{905,631},{913,631}});
        wire(b && !set(routeBFilter),amber,{{867,653},{867,695},{1109,695},{1109,685}});
        wire(filterB && set(routeIntoShaper),amber,{{976,618},{985,618},{985,580},{992,580}});
        wire(filterB && !set(routeIntoShaper),amber,{{976,630},{1023,630},{1023,678},{1060,678}});
        wire(shaped,mint,{{1051,575},{1060,575}});
        wire(shaped,mint,{{1094,587},{1094,662}});
        button(dc,{840,557,894,580},L"OSC A",a,ice);
        button(dc,{840,630,894,653},L"OSC B",b,amber);
        button(dc,{913,612,976,637},L"FILTER B",filterB,amber);
        button(dc,{992,563,1051,587},L"SHAPER",shaped,mint);
        button(dc,{1060,563,1129,587},L"FILTER A",shaped,ice);
        button(dc,{1060,662,1129,686},L"OUTPUT",a || b,mint);
    }
    void paint() {
        PAINTSTRUCT ps {};
        paintTo(BeginPaint(window_,&ps));
        EndPaint(window_,&ps);
    }
    void paintTo(HDC target) {
        RECT client {};
        GetClientRect(window_,&client);
        if (!target || client.right<=0 || client.bottom<=0) return;
        HDC dc=CreateCompatibleDC(target);
        HBITMAP buffer=CreateCompatibleBitmap(target,client.right,client.bottom);
        if (!dc || !buffer) {
            if (dc) DeleteDC(dc);
            if (buffer) DeleteObject(buffer);
            return;
        }
        const auto old=SelectObject(dc,buffer);
        const int state=SaveDC(dc);
        SetMapMode(dc,MM_ANISOTROPIC);
        SetWindowExtEx(dc,width,height,nullptr);
        SetViewportExtEx(dc,client.right,client.bottom,nullptr);
        SetBkMode(dc,TRANSPARENT);
        block(dc,{0,0,width,height},background);
        block(dc,{0,0,width,64},toolbar);
        block(dc,{0,63,width,64},borders);
        const POINT mark[] {{24,40},{32,40},{37,26},{44,26},{49,40},{56,40}};
        const auto pen = CreatePen(PS_SOLID,2,ice);
        const auto oldPen = SelectObject(dc,pen);
        Polyline(dc,mark,static_cast<int>(std::size(mark)));
        SelectObject(dc,oldPen);
        DeleteObject(pen);
        print(dc,L"Grain Relay",{70,9,246,54},title_,text);
        block(dc,presetButton,fieldColor);
        edge(dc,presetButton,borders);
        const auto& key = controller_->activePresetKey();
        const auto presetName = key.size() > 2 ? std::filesystem::path(key.substr(2)).stem().wstring() : L"Presets";
        print(dc,presetName,{876,17,1050,51},normal_,text);
        print(dc,L"▾",{1050,17,1069,51},normal_,muted,DT_CENTER);
        stepButton(dc,presetPrevious,false,mint);
        stepButton(dc,presetNext,true,mint);
        constexpr std::array pageNames {L"Synth",L"Modulation",L"FX Rack"};
        for (int i = 0; i < static_cast<int>(pageNames.size()); ++i) {
            const RECT tab {tabs.left+111*i,tabs.top,tabs.left+111*(i+1)-5,tabs.bottom};
            const bool selected = page_ == static_cast<Page>(i);
            block(dc,tab,selected ? raised : toolbar);
            if (selected) block(dc,{tab.left,tab.bottom-2,tab.right,tab.bottom},ice);
            print(dc,pageNames[i],tab,normal_,selected?ice:muted,DT_CENTER);
        }
        for (const auto& panel : panels_) card(dc,panel);
        if (page_ == Page::Synth) {
            for (int side=0; side<2; ++side) {
                const auto graph = oscDisplay(side);
                const auto accent = side ? amber : ice;
                drawGraphGrid(dc,graph);
                stepButton(dc,waveStep(side,false),false,accent);
                stepButton(dc,waveStep(side,true),true,accent);
                if (const auto* ref = table(side); ref && ref->wave.grainCount > 0) {
                    const int count = ref->wave.grainCount;
                    const auto position = std::to_wstring(selectedGrain(side,count)+1)+L" / "+std::to_wstring(count);
                    print(dc,position,{graph.left,graph.bottom-20,graph.right-9,graph.bottom-3},small_,muted,DT_RIGHT);
                }
                drawGraphGrid(dc,modDisplay(side));
                const auto filter = filterDisplay(side);
                drawGraphGrid(dc,filter);
                if (filterMode(side) == FilterMode::amplitudeModulation)
                    print(dc,L"Amplitude modulation",filter,small_,muted,DT_CENTER);
            }
            drawGraphGrid(dc,envelopeDisplay);
            constexpr std::array names {L"Amp A",L"Amp B",L"Filter"};
            constexpr std::array accents {ice,amber,mint};
            for (int lane=0; lane<3; ++lane) {
                const int x=envelopeTabs.left+envelopeTabWidth*lane;
                button(dc,{x,envelopeTabs.top,x+envelopeTabWidth-4,envelopeTabs.bottom},
                    names[lane],lane==envelopeLane_,accents[lane]);
            }
            print(dc,L"Direct to output",{29,199,151,218},small_,mint);
            if (layoutReference_) drawRouting(dc);
        } else if (page_ == Page::Modulation) {
            for (int side=0; side<2; ++side) drawGraphGrid(dc,modDisplay(side));
        } else {
            drawRack(dc);
            if (effects[effect_].power == ottEnabled) drawOttBands(dc);
        }
        for (std::size_t i=0; i<controls_.size(); ++i)
            drawControl(dc,controls_[i],static_cast<int>(i)==hover_ || static_cast<int>(i)==dragged_);
        RestoreDC(dc,state);
        if (graphicsToken_) {
            Gdiplus::Graphics graphics(dc);
            graphics.SetPageUnit(Gdiplus::UnitPixel);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.ScaleTransform(float(client.right)/width,float(client.bottom)/height);
            if (page_ == Page::Synth) {
                for (int side=0; side<2; ++side) {
                    drawOscillator(graphics,side);
                    drawModulator(graphics,side);
                    drawFilterResponse(graphics,side);
                }
                drawEnvelope(graphics);
            } else if (page_ == Page::Modulation) {
                for (int side=0; side<2; ++side) drawModulator(graphics,side);
            }
            for (std::size_t i=0; i<controls_.size(); ++i)
                if (controls_[i].kind == Kind::Dial)
                    drawDial(graphics,controls_[i],static_cast<int>(i)==hover_ || static_cast<int>(i)==dragged_);
        }
        BitBlt(target,0,0,client.right,client.bottom,dc,0,0,SRCCOPY);
        SelectObject(dc,old);
        DeleteObject(buffer);
        DeleteDC(dc);
    }
};
} // namespace

IPlugView* createEditor(Controller& controller) { return new Editor(controller); }
} // namespace relay
