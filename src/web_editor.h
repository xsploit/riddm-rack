#pragma once

#include <memory>
#include <windows.h>

namespace rhythm {
class Controller;
inline constexpr int rackMinEditorWidth = 940, rackMinEditorHeight = 570;

class WebEditorSurface {
public:
    WebEditorSurface(HWND window,HMODULE module,Controller& controller,float scale);
    ~WebEditorSurface();
    void refresh();
    void resize();
    void setScale(float scale);
    void windowMoved();
    bool park();
    bool resume(HWND window,float scale);
    bool onOwningThread() const;
    const wchar_t* error() const;

private:
    class Session;
    std::shared_ptr<Session> session_;
};
}
