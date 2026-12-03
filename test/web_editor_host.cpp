// Build with the SDK host support used by RhythmRackCheck. The browser driver
// uses the local Python installation with Playwright and the installed WebView2.
#include <winsock2.h>
#pragma comment(lib, "ws2_32.lib")
#define main common_rack_checks_main
#include "host.cpp"
#undef main

#include "public.sdk/source/vst/vstpresetfile.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"

#include <chrono>
#include <cstring>
#include <iterator>
#include <set>

namespace {
namespace fs = std::filesystem;

const char browserSetup[] = R"PY(
import os
import pathlib
import re
import shutil
import sys
import time
import urllib.request
from playwright.sync_api import Error, expect, sync_playwright

port, action, target_id, screenshot = sys.argv[1:]
url = "http://127.0.0.1:" + port
deadline = time.monotonic() + 40
while time.monotonic() < deadline:
    try:
        with urllib.request.urlopen(url + "/json/version", timeout=1) as r:
            if r.status == 200:
                break
    except OSError:
        time.sleep(.1)
else:
    raise RuntimeError("Embedded WebView2 did not publish the test CDP endpoint")

def save_capture(page, suffix):
    if screenshot != "-":
        path = pathlib.Path(screenshot)
        path.parent.mkdir(exist_ok=True, parents=True)
        result = path.with_name(path.stem + suffix + path.suffix)
        image = page.screenshot(path=str(result), type="png", animations="disabled")
        print("CAPTURE", result, len(image), "bytes", flush=True)

def submit_native_save(path):
    # The SDK host owns the dialog. Only message controls belonging to this
    # driver's parent process. This also works for the offscreen host window.
    from ctypes import WINFUNCTYPE, byref, create_unicode_buffer, windll, wintypes
    api = windll.user32
    callback = WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def windows(parent=None):
        found = []
        visit = callback(lambda hwnd, param: found.append(hwnd) is None)
        if parent is None:
            api.EnumWindows(visit, 0)
        else:
            api.EnumChildWindows(wintypes.HWND(parent), visit, 0)
        return found
    def class_name(handle):
        name = create_unicode_buffer(128)
        api.GetClassNameW(wintypes.HWND(handle), name, len(name))
        return name.value
    limit = time.monotonic() + 10
    while time.monotonic() < limit:
        for dialog in windows():
            pid = wintypes.DWORD()
            api.GetWindowThreadProcessId(wintypes.HWND(dialog), byref(pid))
            title = create_unicode_buffer(128)
            api.GetWindowTextW(wintypes.HWND(dialog), title, len(title))
            if pid.value != os.getppid() or title.value != "Save Riddm Rack Preset" or class_name(dialog) != "#32770":
                continue
            controls = windows(dialog)
            edits = [w for w in controls if class_name(w) == "Edit" and api.IsWindowVisible(wintypes.HWND(w))]
            # Modern and classic common dialogs put the filename edit in a ComboBox.
            filename = next((w for w in edits if class_name(api.GetParent(wintypes.HWND(w))) == "ComboBox"), None)
            if filename is None and len(edits) == 1:
                filename = edits[0]
            if filename is None:
                continue
            # Explorer's filename model updates on actual edit notifications.
            # WM_SETTEXT alone can change the displayed label without committing it.
            edit = wintypes.HWND(filename)
            api.SendMessageW(edit, 0x00b1, 0, -1)  # EM_SETSEL
            utf16 = str(path).encode("utf-16-le")
            for offset in range(0, len(utf16), 2):
                api.SendMessageW(edit, 0x0102, int.from_bytes(utf16[offset:offset + 2], "little"), 1)  # WM_CHAR
            save = next(w for w in controls if class_name(w) == "Button" and api.GetDlgCtrlID(wintypes.HWND(w)) == 1)
            api.PostMessageW(wintypes.HWND(save), 0x00f5, 0, 0)  # BM_CLICK
            for attempt in range(70):
                if path.exists():
                    return
                time.sleep(.05)
            api.PostMessageW(wintypes.HWND(dialog), 0x0010, 0, 0)  # WM_CLOSE
            raise RuntimeError("The native Save button did not create the temporary preset")
        time.sleep(.05)
    raise RuntimeError("Test host did not open a preset Save As dialog")

with sync_playwright() as p:
    browser = p.chromium.connect_over_cdp(url, timeout=12000)
    page = None
    while time.monotonic() < deadline and page is None:
        for context in browser.contexts:
            for candidate in reversed(context.pages):
                try:
                    if not candidate.is_closed() and candidate.locator("body[data-ready='true']").count():
                        page = candidate
                        break
                except Error as error:
                    if "Execution context was destroyed" not in str(error) and not candidate.is_closed():
                        raise
            if page: break
        if page is None: time.sleep(.1)
    if page is None:
        print("WebView pages:", [(v.url, v.locator("body").inner_text()[:250]) for c in browser.contexts for v in c.pages])
        raise RuntimeError("Riddm Rack HTML did not finish binding to its VST controller")
    page.set_default_timeout(7000)
    assert page.locator("#native").count() == 0, "the legacy editor switch is gone"
    if action == "remember-webview":
        assert page.evaluate("window.riddmReopenProbe === undefined")
        page.locator("#page-matrix").click()
        page.evaluate("window.riddmReopenProbe = performance.timeOrigin")
        print("PASS marked the first editor document", flush=True)
        sys.exit(0)
    if action == "warm-webview":
        assert page.evaluate("window.riddmReopenProbe === performance.timeOrigin"), "reopen recreated the page"
        expect(page.locator("#page-matrix")).to_have_attribute("aria-pressed", "true")
        bypass = page.locator("#globals .control").filter(has=page.get_by_text("Rack bypass", exact=True))
        expect(bypass.locator("button")).to_have_attribute("aria-pressed", "true")
        print("PASS retained the editor document and received closed-window automation", flush=True)
        sys.exit(0)
    if action.startswith("resize-"):
        w, h, scale = {
            "resize-compact": (970, 590, 1),
            "resize-width": (1340, 590, 1),
            "resize-height": (1340, 800, 1),
            "resize-dpi": (1340, 800, 1.25),
        }[action]
        page.wait_for_function("""([w,h,scale]) =>
            Math.abs(innerWidth-w) <= 2 && Math.abs(innerHeight-h) <= 2 &&
            Math.abs(devicePixelRatio-scale) < 0.02""", arg=[w,h,scale])
        assert page.locator("#globals").evaluate("(e) => e.getBoundingClientRect().right <= innerWidth")
        assert page.locator(".mod-deck").evaluate("(e) => e.getBoundingClientRect().bottom <= innerHeight + 1")
        print("PASS", action, "viewport", page.evaluate("[innerWidth, innerHeight, devicePixelRatio]"), flush=True)
        sys.exit(0)
)PY";
const char browserPresetChecks[] = R"PY(    if action.startswith("factory"):
        preset = page.locator("#factory-preset")
        expect(preset.locator("optgroup")).not_to_have_count(0)
        expect(preset.get_by_role("option", name="Riddim Yonk 1", exact=True)).to_have_count(1)
        option = preset.get_by_role("option", name="Riddim Yonk 1", exact=True)
        expected = option.get_attribute("value")
        assert expected is not None
        if action == "factory-load":
            assert preset.input_value() != expected
            preset.select_option(value=expected)
            expect(preset).to_have_attribute("aria-busy", "false")
            active = page.locator("#chain .effect[data-on='true']")
            expect(active.first).to_be_attached()
            enabled = active.evaluate_all("(cards) => cards.map(c => c.dataset.name)")
            prospective = page.locator("#factory-preset-next")
            expect(prospective).to_be_enabled()
            prospective.click()
            expect(preset).not_to_have_value(expected)
            expect(preset).to_have_attribute("aria-busy", "false")
            page.locator("#factory-preset-back").click()
            expect(preset).to_have_value(expected)
            expect(preset).to_have_attribute("aria-busy", "false")
            assert active.evaluate_all("(cards) => cards.map(c => c.dataset.name)") == enabled
            # Only change the test-owned copy of the VST3 bundle.
            library = pathlib.Path(__file__).parent / "Rhythm Rack.vst3" / "Contents" / "Resources" / "Presets"
            source, = library.rglob("Riddim Yonk 1.vstpreset")
            group = library / "000 Live discovery"
            group.mkdir()
            staged = group / "000 Discovery fixture.VSTPRESET"
            shutil.copyfile(source, staged)
            def refresh():
                preset.click()
                page.keyboard.press("Escape")
            refresh()
            added = preset.get_by_role("option", name=staged.stem, exact=True)
            expect(added).to_have_count(1)
            expect(preset.locator("option:checked")).to_have_text("Riddim Yonk 1")
            renamed = staged.with_stem("001 Renamed discovery fixture")
            staged.rename(renamed)
            refresh()
            expect(added).to_have_count(0)
            new_option = preset.get_by_role("option", name=renamed.stem, exact=True)
            expect(new_option).to_have_count(1)
            expect(preset.locator("option:checked")).to_have_text("Riddim Yonk 1")
            preset.select_option(value=new_option.get_attribute("value"))
            expect(preset).to_have_attribute("aria-busy", "false")
            preset.select_option(value=option.get_attribute("value"))
            expect(preset).to_have_attribute("aria-busy", "false")
            bypass = page.locator("#globals .control").filter(has=page.get_by_text("Rack bypass", exact=True))
            bypass.locator("button[aria-pressed='false']").click()
            expect(bypass.locator("button")).to_have_attribute("aria-pressed", "true")
            from concurrent.futures import ThreadPoolExecutor
            saved_path = group / "Saved edited rack.vstpreset"
            with ThreadPoolExecutor(max_workers=1) as executor:
                native = executor.submit(submit_native_save, saved_path)
                page.locator("#factory-preset-save").click()
                native.result(timeout=12)
            saved_option = preset.get_by_role("option", name=saved_path.stem, exact=True)
            expect(saved_option).to_have_count(1)
            assert saved_path.exists()
            preset.select_option(value=option.get_attribute("value"))
            expect(preset).to_have_attribute("aria-busy", "false")
            expect(bypass.locator("button")).to_have_attribute("aria-pressed", "false")
            print("PASS live discovery, uppercase extension, rename, stable selection and native Save As; Riddim Yonk 1 chain:", enabled, flush=True)
            save_capture(page, "-factory")
        else:
            expect(preset).to_have_value(expected)
            expect(page.locator("#chain .effect[data-on='true']").first).to_be_attached()
            print("PASS factory selector and active effect chain after project recall", flush=True)
            save_capture(page, "-factory-reopened")
        sys.exit(0)
)PY";
const char browserControlChecks[] = R"PY(    utility = page.locator(".effect[data-name='Utility']")
    utility.wait_for(state="attached")
    if action == "release-controls":
        assert page.locator(".bus-bar .bus-tab").evaluate("(e) => e.tagName") == "SPAN"
        latch = page.locator("#globals .control").filter(has=page.get_by_text("Note latch", exact=True)).locator("button")
        for pressed in ["true", "false"]:
            latch.click()
            expect(latch).to_have_attribute("aria-pressed", pressed)
        toggle = page.locator("#active-only")
        toggle.click()
        expect(page.locator("#nav-list .nav-item")).to_have_count(0)
        toggle.click()
        leds = page.locator("#nav-list .nav-led")
        names = leds.evaluate_all("(buttons) => buttons.map(e => e.getAttribute('aria-label'))")
        assert len(names) >= 36
        for name in names:
            led = page.locator("#nav-list").get_by_role("button", name=name, exact=True)
            for pressed in ["true", "false"]:
                led.click()
                expect(led).to_have_attribute("aria-pressed", pressed)
        for deck, count in [("env", 4), ("lfo", 10)]:
            tabs = page.locator(f"#{deck}-tabs button")
            expect(tabs).to_have_count(count)
            for index in range(count):
                tabs.nth(index).click()
                expect(tabs.nth(index)).to_have_attribute("aria-pressed", "true")
        lfo = page.locator("#lfo-body")
        anchor = lfo.get_by_role("button", name="HOST", exact=True)
        expect(anchor).to_be_disabled()
        modes = lfo.locator("select").filter(has=page.get_by_role("option", name="Retrigger", exact=True))
        modes.select_option(label="Retrigger")
        expect(anchor).to_be_enabled()
        anchor.click()
        expect(anchor).to_have_attribute("aria-pressed", "false")
        modes.select_option(label="One shot")
        lfo.locator(".deck-more-btn").click()
        loop = lfo.locator(".control").filter(has=page.get_by_text("Loop", exact=True)).locator("button")
        expect(lfo.get_by_text("Loop start", exact=True)).to_have_count(0)
        loop.click()
        expect(lfo.get_by_text("Loop start", exact=True)).to_be_visible()
        lfo.get_by_role("button", name="BPM", exact=True).click()
        expect(lfo.get_by_text("Range", exact=True)).to_be_visible()
        lfo.locator(".deck-more-btn").click()

        knob = utility.locator(f".control[data-param='{target_id}']")
        if not knob.count():
            utility.locator(".effect-more").click()
        chips = page.locator("#perf-chips .perf-chip")
        names = ["Note", "Velocity", "Release velocity", "Note gate", "Note random 1",
                 "Note random 2", "Note alternate 1", "Note alternate 2", "Mod wheel",
                 "Pitch bend", "Pressure", "Breath", "Expression", "Input level", "Sidechain level"]
        expect(chips).to_have_count(len(names))
        for index, name in enumerate(names):
            chip = page.locator("#perf-chips").get_by_role("button", name=name, exact=True)
            chip.click()
            expect(chip).to_have_attribute("aria-pressed", "true")
            expect(page.locator("#route-status")).to_contain_text(name + " selected")
            chip.drag_to(knob)
            expect(page.locator("#route-count")).to_have_text(str(index + 1))
            expect(page.locator("#route-status")).to_contain_text(name + " → Utility level")

        page.locator("#page-matrix").click()
        back = page.locator("#matrix-back")
        next_page = page.locator("#matrix-next")
        expect(back).to_be_disabled()
        next_page.click()
        expect(page.locator("#matrix-count")).to_have_text("13–24 / 64")
        expect(back).to_be_enabled()
        back.click()
        expect(page.locator("#matrix-count")).to_have_text("1–12 / 64")
        assigned = page.locator("#matrix-active")
        assigned.click()
        expect(page.locator("#matrix-count")).to_have_text("1–12 / 15")
        next_page.click()
        expect(page.locator("#matrix-count")).to_have_text("13–15 / 15")
        expect(next_page).to_be_disabled()
        print("PASS insert power and active filter, LFO and envelope tabs, LFO conditional controls, Note Latch, 15 MIDI/AUX drops and Matrix paging", flush=True)
        sys.exit(0)
)PY";
const char browserEditChecks[] = R"PY(    if action == "edit":
        save_capture(page, "")
        scream = page.locator(".effect[data-name='Scream 4'] .effect-power")
        scream.select_option(label="Off")
        led = page.locator("#nav-list").get_by_role("button", name="Toggle Scream 4")
        led.click()
        page.locator("#chain-count").filter(has_text="1 active").wait_for(state="visible")
        assert scream.locator("option:checked").inner_text() == "On"
        led.click()
        page.locator("#chain-count").filter(has_text="0 active").wait_for(state="visible")
        assert scream.locator("option:checked").inner_text() == "Bypass"
        device = page.locator(".effect[data-name='Scream 4']")
        cut = device.locator('[data-section="Cut"]')
        assert cut.locator('[role="slider"][aria-orientation="vertical"]').count() == 3
        mid = cut.get_by_role("slider", name="Cut Mid")
        before = mid.get_attribute("aria-valuenow")
        mid.press("ArrowUp")
        expect(mid).not_to_have_attribute("aria-valuenow", before)
        expect(mid).to_have_attribute("aria-valuetext", re.compile(r" dB$"))
        mid.press("ArrowDown")
        damage = device.get_by_role("slider", name="Damage Type", exact=True)
        for _ in range(9):
            damage.press("ArrowDown")
        for name in ("Overdrive", "Distortion", "Fuzz", "Tube", "Tape", "Feedback", "Modulation", "Warp", "Digital", "Scream"):
            expect(damage).to_have_attribute("aria-valuetext", name)
            if name == "Digital":
                expect(device.get_by_role("slider", name="Damage P1: Resolution")).to_be_visible()
                expect(device.get_by_role("slider", name="Damage P2: Rate")).to_be_visible()
            if name != "Scream":
                damage.press("ArrowUp")
        damage.press("Home")
        model = device.get_by_role("slider", name="Body Type", exact=True)
        original_model = model.get_attribute("aria-valuetext")
        for _ in range(4):
            model.press("ArrowDown")
        for name in "ABCDE":
            expect(model).to_have_attribute("aria-valuetext", name)
            model.press("ArrowUp")
        for _ in range(ord("E") - ord(original_model)):
            model.press("ArrowDown")
        device.scroll_into_view_if_needed()
        save_capture(page, "-scream")
        print("PASS all Scream modes, mode-specific labels, and vertical Cut faders", flush=True)
        page.get_by_role("tablist", name="Envelopes").get_by_role("button", name="ENV 2").click()
        page.locator("#env-body .deck-more-btn").click()
        for name in ("Envelope 2 Amount", "Envelope 2 Destination", "Envelope 2 Start level", "Envelope 2 End level"):
            page.locator(f'#env-body .control[data-label="{name}"]').wait_for(state="visible")
        endpoint = page.locator("#env-body .control[data-label='Envelope 2 End level'] [role='slider']")
        endpoint.press("ArrowUp")
        assert float(endpoint.get_attribute("aria-valuenow")) > 0
        page.locator("#env-body .deck-more-btn").click()
        page.get_by_role("tablist", name="Envelopes").get_by_role("button", name="ENV 1").click()
        print("PASS navigator power, live active count, direct envelope controls and editable endpoint", flush=True)
        bypass = page.locator("#globals .control").filter(has=page.get_by_text("Rack bypass", exact=True))
        bypass.locator("button[aria-pressed='false']").click()
        bypass.locator("button[aria-pressed='true']").click()
        bypass.locator("button[aria-pressed='false']").wait_for(state="visible")
        bode = page.locator(".effect[data-name='Bode Frequency Shifter']")
        order = lambda: page.locator("#chain .effect").evaluate_all("(cards) => cards.map(c => c.dataset.name)")
        assert order().index("Utility") > order().index("Bode Frequency Shifter")
        utility.locator(".effect-grip").drag_to(bode.locator(".effect-header"), target_position={"x": 60, "y": 6})
        page.locator('#chain .effect[data-name="Utility"] ~ .effect[data-name="Bode Frequency Shifter"]').wait_for(state="attached")
    power = utility.locator(".effect-power")
    if action == "edit":
        power.click()
    page.locator(".effect[data-name='Utility'][data-on='true']").wait_for(state="attached")
    knob = utility.locator(f".control[data-param='{target_id}']")
    if not knob.is_visible():
        utility.locator(".effect-more").click()
    knob.scroll_into_view_if_needed()
    chip = page.locator(f".route-chip[data-target='{target_id}']").first
    if action == "edit":
        source = page.locator(".source-chip[data-source='1']").first
        source.wait_for(state="visible")
        # drive normal trusted Chromium input; the page performs its own hit
        # testing and sends its ordinary edit messages to the plug-in.
        source.drag_to(knob)
    chip.wait_for(state="visible")
    dial = knob.locator("[role='slider']")
    polarity = knob.locator(".route-polarity")
    menu = page.get_by_role("group", name="Modulation options")
    expect(polarity).to_have_text("BI")  # Utility level starts at the center.
    if action == "edit":
        expect(chip).to_have_text("LFO 1 +20%")
        original_knob = dial.get_attribute("aria-valuenow")
        polarity.click()
        expect(polarity).to_have_text("UNI")
        dial.click(modifiers=["Shift", "Alt"])
        expect(polarity).to_have_text("BI")
        dial.click(button="right")
        menu.get_by_role("button", name="Invert depth").click()
        expect(chip).to_have_text("LFO 1 -20%")
        expect(menu.get_by_role("slider", name="Signed modulation depth")).to_have_attribute("aria-valuenow", "-20")
        save_capture(page, "-route-menu")
        menu.get_by_role("button", name="Invert depth").click()
        expect(chip).to_have_text("LFO 1 +20%")
        page.keyboard.press("Escape")
        expect(menu).to_be_hidden()
        box = dial.bounding_box()
        assert box is not None
        x, y = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
        page.keyboard.down("Alt")
        try:
            page.mouse.move(x, y)
            page.mouse.down()
            page.mouse.move(x, y + 25, steps=8)
            page.mouse.up()
        finally:
            page.keyboard.up("Alt")
        expect(chip).to_have_text("LFO 1 -20%")
        expect(dial).to_have_attribute("aria-valuenow", original_knob)
        expect(dial.locator(".mod-range")).to_have_attribute("data-negative", "true")
        print("PASS destination polarity, right-click sign flip, and Alt-drag edit without changing the base knob", flush=True)
    else:
        expect(chip).to_have_text("LFO 1 -20%")
    save_capture(page, "-routed" if action == "edit" else "-reopened")
    page.locator("#page-matrix").click()
    page.locator("#matrix-page").wait_for(state="visible")
    row = int(chip.get_attribute("data-row"))
    expect(page.get_by_role("button", name=f"Route {row + 1} Polarity", exact=True)).to_have_attribute("aria-pressed", "true")
    expect(page.get_by_role("slider", name=f"Route {row + 1} Amount", exact=True)).to_have_attribute("aria-valuenow", "-20")
    if action == "edit":
        save_capture(page, "-matrix")
        switch = page.get_by_role("button", name=f"Route {row + 1} Bypass", exact=True)
        switch.click()
        page.locator(f"tr[data-row='{row}'] button[aria-label$=' Bypass'][aria-pressed='true']").wait_for()
    page.locator("#page-effects").click()
    page.locator("#rack-page").wait_for(state="visible")
    if action == "edit":
        utility.locator(f".control[data-param='{target_id}'][data-modulated='false']").wait_for()
        source.drag_to(knob)
        utility.locator(f".control[data-param='{target_id}'][data-modulated='true']").wait_for()
        assert int(chip.get_attribute("data-row")) == row and page.locator("#route-count").inner_text() == "1"
        print("PASS repeated drag reactivates the same bypassed row", row + 1, flush=True)

        lfo_tabs = page.get_by_role("tablist", name="LFOs")
        lfo_tabs.get_by_role("button", name="LFO 2", exact=True).click()
        page.get_by_label("LFO 2 Shape type", exact=True).select_option(label="XY path")
        page.get_by_role("button", name="Y Src", exact=True).click()
        width = utility.locator(".control[data-label='Utility width']")
        width.locator(".knob-face").click(button="right")
        menu.get_by_role("button", name="Assign LFO 2 Y", exact=True).click()
        page.locator("#route-status").filter(has_text="LFO 2 Y").wait_for()
        expect(width.locator(".route-polarity")).to_have_text("UNI")
        page.locator("#page-matrix").click()
        row_2_source = page.get_by_label("Route 2 Source", exact=True)
        assert row_2_source.locator("option:checked").inner_text() == "LFO 2 Y"
        row_2_source.select_option(label="None")
        page.locator("#route-count").filter(has_text="1").wait_for(state="visible")
        page.locator("#page-effects").click()

        # Assign a second source to the same control and verify that the menu
        # edits only the route chosen there, including signed depth.
        dial.click(button="right")
        menu.get_by_role("button", name="Assign LFO 2 Y", exact=True).click()
        expect(chip).to_have_text("LFO 2 Y +20%")
        second = int(chip.get_attribute("data-row"))
        dial.click(button="right")
        chooser = menu.get_by_role("combobox", name="Modulation route")
        expect(chooser.get_by_role("option")).to_have_count(2)
        chooser.select_option(value=str(row))
        expect(chip).to_have_text("LFO 1 -20%")
        expect(menu.get_by_role("slider")).to_have_attribute("aria-valuenow", "-20")
        chooser.select_option(value=str(second))
        menu.get_by_role("button", name="Invert depth").click()
        expect(chip).to_have_text("LFO 2 Y -20%")
        menu.get_by_role("button", name="Open in Matrix").click()
        expect(page.get_by_role("slider", name=f"Route {row + 1} Amount", exact=True)).to_have_attribute("aria-valuenow", "-20")
        page.get_by_label(f"Route {second + 1} Source", exact=True).select_option(label="None")
        page.get_by_label(f"Route {second + 1} Destination", exact=True).select_option(label="None")
        page.locator("#route-count").filter(has_text="1").wait_for(state="visible")
        page.locator("#page-effects").click()
        lfo_tabs.get_by_role("button", name="LFO 1", exact=True).click()
        expect(chip).to_have_text("LFO 1 -20%")
        print("PASS LFO Y assignment and independent edits for two routes on one destination", flush=True)

        add = page.locator("#add-compressor")
        add.click()
        comp1 = page.locator(".effect[data-name='Compressor 1']")
        comp2 = page.locator(".effect[data-name='Compressor 2']")
        comp1.locator(".effect-power[aria-pressed='true']").wait_for()
        comp1.get_by_label("Compressor 1 Mode", exact=True).select_option(label="Multiband")
        gain1 = comp1.get_by_role("slider", name="Compressor 1 Gain", exact=True)
        gain1.press("ArrowUp")
        gain1_value = gain1.get_attribute("aria-valuenow")
        comp1.get_by_role("button", name="Copy", exact=True).click()
        comp2.get_by_label("Compressor 2 Mode", exact=True).wait_for()
        assert comp2.get_by_label("Compressor 2 Mode", exact=True).locator("option:checked").inner_text() == "Multiband"
        gain2 = comp2.get_by_role("slider", name="Compressor 2 Gain", exact=True)
        assert gain2.get_attribute("aria-valuenow") == gain1_value
        gain2.press("ArrowDown")
        assert gain2.get_attribute("aria-valuenow") != gain1_value
        assert gain1.get_attribute("aria-valuenow") == gain1_value
        source.drag_to(comp2.locator(".control[data-label='Compressor 2 Gain']"))
        comp2.locator(".route-chip").wait_for()
        comp2.get_by_role("button", name="Remove Compressor 2").click()
        comp2.wait_for(state="detached")
        page.locator("#route-count").filter(has_text="1").wait_for()
        add.click()
        comp2.get_by_label("Compressor 2 Mode", exact=True).wait_for()
        assert comp2.get_by_label("Compressor 2 Mode", exact=True).locator("option:checked").inner_text() == "Single"
        assert comp2.locator(".route-chip").count() == 0
        source.drag_to(comp2.locator(".control[data-label='Compressor 2 Mix']"))
        comp2.locator(".route-chip").wait_for()
        # Move the second compressor ahead of the first in the insert chain.
        comp2.locator(".effect-grip").drag_to(comp1.locator(".effect-header"))
        page.locator('#chain .effect[data-name="Compressor 2"] ~ .effect[data-name="Compressor 1"]').wait_for(state="attached")
        save_capture(page, "-compressors")
        comp1.locator(".effect-power").click()
        comp2.locator(".effect-power").click()
        print("PASS Compressor add, copy, independent edits, drop, remove, slot reuse and reorder", flush=True)
    else:
        comp1 = page.locator(".effect[data-name='Compressor 1']")
        comp2 = page.locator(".effect[data-name='Compressor 2']")
        comp1.locator(".effect-power[aria-pressed='false']").wait_for(state="attached")
        assert comp1.get_by_label("Compressor 1 Mode", exact=True).locator("option:checked").inner_text() == "Multiband"
        assert comp2.get_by_label("Compressor 2 Mode", exact=True).locator("option:checked").inner_text() == "Single"
        assert comp2.locator(".route-chip").count() == 1
        page.locator('#chain .effect[data-name="Compressor 2"] ~ .effect[data-name="Compressor 1"]').wait_for(state="attached")
        print("PASS reopened compressor instances, edited settings, order and route", flush=True)
    print("PASS embedded WebView2", action, "UI route badge", repr(chip.inner_text()), flush=True)
)PY";

class Handler final : public FObject, public IComponentHandler {
public:
    explicit Handler(Host& host) : host_(host) {}
    DEFINE_INTERFACES
        DEF_INTERFACE(IComponentHandler)
    END_DEFINE_INTERFACES(FObject)
    REFCOUNT_METHODS(FObject)
    tresult PLUGIN_API beginEdit(ParamID id) override {
        open.insert(id);
        return kResultOk;
    }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override {
        if (!open.contains(id) || !std::isfinite(value)) invalid = true;
        edits.insert(id);
        if (id == rackBypass) bypassValues.push_back(value);
        if (id == matrixParam(0, MatrixField::bypass))
            rowBypassValues.push_back(value);
        host_.automate(std::array{Control{id, value}});
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(ParamID id) override {
        if (!open.erase(id)) invalid = true;
        return kResultOk;
    }
    tresult PLUGIN_API restartComponent(int32) override { return kResultOk; }
    std::set<ParamID> edits, open;
    std::vector<double> bypassValues, rowBypassValues;
    bool invalid{};
private:
    Host& host_;
};

unsigned localPort() {
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "start loopback socket");
    const SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    const bool ok = sock != INVALID_SOCKET &&
        bind(sock, reinterpret_cast<sockaddr*>(&address), length) == 0 &&
        getsockname(sock, reinterpret_cast<sockaddr*>(&address), &length) == 0;
    if (sock != INVALID_SOCKET) closesocket(sock);
    WSACleanup();
    require(ok, "reserve an available local debug port");
    return ntohs(address.sin_port);
}

void drainMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void drive(const fs::path& script, unsigned port, std::wstring_view action, const fs::path& capture) {
    // The paths are files, never directories ending in a backslash. Double
    // quotes are illegal in Windows filenames.
    std::wstring command = L"python.exe -u \"" + script.wstring() + L"\" " + std::to_wstring(port) +
        L" " + std::wstring(action) + L" " + std::to_wstring(utilityLevel) + L" \"" +
        (capture.empty() ? L"-" : capture.wstring()) + L"\"";
    STARTUPINFOW start{};
    start.cb = sizeof(start);
    const auto log = script.parent_path() / (std::wstring(action) + L".log");
    SECURITY_ATTRIBUTES inherited {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const HANDLE output = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     &inherited, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(output != INVALID_HANDLE_VALUE && input != INVALID_HANDLE_VALUE, "open browser driver transcript");
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = input;
    start.hStdOutput = start.hStdError = output;
    PROCESS_INFORMATION child{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &start, &child);
    CloseHandle(output);
    CloseHandle(input);
    require(created != 0, "start Python Playwright browser driver");
    CloseHandle(child.hThread);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(75);
    DWORD result = STILL_ACTIVE;
    while (std::chrono::steady_clock::now() < limit) {
        if (MsgWaitForMultipleObjects(1, &child.hProcess, FALSE, 100, QS_ALLINPUT) == WAIT_OBJECT_0) break;
        drainMessages();
    }
    drainMessages();
    GetExitCodeProcess(child.hProcess, &result);
    if (result == STILL_ACTIVE) {
        TerminateProcess(child.hProcess, 1);
        WaitForSingleObject(child.hProcess, 3000);
    }
    CloseHandle(child.hProcess);
    std::ifstream transcript(log);
    if (transcript.peek() != std::char_traits<char>::eof()) std::cout << transcript.rdbuf() << std::flush;
    require(result == 0, "complete Chromium pointer/drag and DOM checks");
}

class SizingFrame final : public FObject, public IPlugFrame {
public:
    DEFINE_INTERFACES
        DEF_INTERFACE(IPlugFrame)
    END_DEFINE_INTERFACES(FObject)
    REFCOUNT_METHODS(FObject)

    explicit SizingFrame(HWND parent) : parent_(parent) {}

    tresult PLUGIN_API resizeView(IPlugView* view,ViewRect* rect) override {
        if (!SetWindowPos(parent_,nullptr,0,0,rect->getWidth(),rect->getHeight(),
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE)) return kResultFalse;
        return view->onSize(rect);
    }
private:
    HWND parent_;
};

void attachAndDrive(Host& host, const fs::path& script, unsigned port, std::wstring_view action,
                    const fs::path& capture, bool destroyParentFirst = false) {
    EditorWindow editor {owned(host.controller->createView(ViewType::kEditor))};
    ViewRect rect{};
    require(editor.view && editor.view->getSize(&rect) == kResultOk, "create HTML VST editor");
    FUnknownPtr<IPlugViewContentScaleSupport> scale(editor.view);
    require(scale && scale->setContentScaleFactor(1.f) == kResultTrue, "declare host baseline DPI");
    // A shown, non-activating offscreen window lets Chromium composite its
    // framebuffer without taking the user's keyboard focus or desktop space.
    editor.parent = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Riddm Rack SDK smoke",
        WS_POPUP | WS_CLIPCHILDREN, -15000, -15000, rect.getWidth(), rect.getHeight(),
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(editor.parent != nullptr, "create offscreen host window");
    IPtr<SizingFrame> frame = owned(new SizingFrame(editor.parent));
    require(editor.view->setFrame(frame) == kResultTrue, "set the mock DAW resize callback");
    ShowWindow(editor.parent, SW_SHOWNOACTIVATE);
    const auto started = std::chrono::steady_clock::now();
    require(editor.view->attached(editor.parent, kPlatformTypeHWND) == kResultOk, "attach HTML VST editor");
    editor.attached = true;
    if (action == L"remember-webview" || action == L"warm-webview") {
        bool visible = false;
        do {
            EnumChildWindows(editor.parent,[](HWND child,LPARAM state) -> BOOL {
                wchar_t name[64]{};
                GetClassNameW(child,name,64);
                if (!IsWindowVisible(child) || !std::wstring_view(name).starts_with(L"Chrome_WidgetWin_"))
                    return TRUE;
                *reinterpret_cast<bool*>(state) = true;
                return FALSE;
            },reinterpret_cast<LPARAM>(&visible));
            if (visible) break;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,2,QS_ALLINPUT);
            drainMessages();
        } while (std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
        require(visible,"WebView became visible in the VST editor window");
        const auto elapsed = std::chrono::steady_clock::now() - started;
        std::cout << (action == L"warm-webview" ? "Reopen" : "First open") << " to visible WebView: "
                  << std::chrono::duration<double,std::milli>(elapsed).count() << " ms\n";
    }
    drive(script, port, action, capture);
    if (action == L"edit") {
        const auto checkBounds = [&](int w,int h) {
            ViewRect size{};
            RECT bounds{};
            require(editor.view->getSize(&size) == kResultOk &&
                size.getWidth() == w && size.getHeight() == h, "VST3 reports the assigned size");
            require(GetClientRect(GetWindow(editor.parent,GW_CHILD),&bounds) &&
                bounds.right == w && bounds.bottom == h, "Win32 editor uses the assigned size");
        };
        const auto resize = [&](int w,int h,std::wstring_view stage) {
            ViewRect request{0,0,w,h};
            require(editor.view->canResize() == kResultTrue &&
                editor.view->checkSizeConstraint(&request) == kResultTrue &&
                request.getWidth() == w && request.getHeight() == h,
                "host can resize height independently of width");
            require(frame->resizeView(editor.view,&request) == kResultOk, "apply live DAW resize");
            checkBounds(w,h);
            drive(script,port,stage,{});
        };
        resize(970,590,L"resize-compact");
        resize(1340,590,L"resize-width");
        resize(1340,800,L"resize-height");
        require(scale->setContentScaleFactor(1.25f) == kResultTrue, "DAW changes editor DPI during use");
        checkBounds(1675,1000);
        drive(script,port,L"resize-dpi",{});
    }
    if (destroyParentFirst) {
        DestroyWindow(editor.parent);
        editor.parent = nullptr;
    }
}

int routedRow(Host& host) {
    int matched = -1;
    for (int i = 0; i < matrixRows; ++i) {
        const auto src = std::lround(host.controller->getParamNormalized(matrixParam(i, MatrixField::source)) * (modSourceCount - 1));
        const auto dst = std::lround(host.controller->getParamNormalized(matrixParam(i, MatrixField::destination)) * destinationDomain);
        if (src == firstLfo && dst == utilityLevel + 1) {
            require(matched == -1, "identical repeated drop must not duplicate the route");
            matched = i;
        }
    }
    return matched;
}

void runWebCheck(const ModulePtr& module, const fs::path& script, unsigned port, const fs::path& capture) {
    {
        Host host(module);
        host.start();
        attachAndDrive(host, script, port, L"release-controls", {});
        for (int index = 0; index < 15; ++index) {
            const auto source = host.controller->getParamNormalized(matrixParam(index, MatrixField::source));
            const auto destination = host.controller->getParamNormalized(matrixParam(index, MatrixField::destination));
            require(std::lround(source * (modSourceCount - 1)) == noteNumber + index &&
                std::lround(destination * destinationDomain) == utilityLevel + 1,
                "each MIDI/AUX drag reaches the VST3 controller");
        }
    }
    drainMessages();
    {
        Host host(module);
        host.start();
        attachAndDrive(host, script, port, L"remember-webview", {});
        require(host.controller->setParamNormalized(rackBypass,1.) == kResultOk,
                "update host automation while the editor is closed");
        attachAndDrive(host, script, port, L"warm-webview", {}, true);
        attachAndDrive(host, script, port, L"warm-webview", {});
        std::cout << "PASS WebView reuse across two editor recreations, retained active tab and latest automation\n";
    }
    drainMessages();
    MemoryStream saved, controllerState;
    int row = -1;
    Audio signal(48000, {.125, .125});
    Audio firstRender;
    {
        Host host(module);
        host.start();
        IPtr<Handler> handler = owned(new Handler(host));
        require(host.controller->setComponentHandler(handler) == kResultOk, "register DAW automation receiver");
        attachAndDrive(host, script, port, L"edit", capture);
        row = routedRow(host);
        require(row >= 0 && handler->edits.contains(matrixParam(row, MatrixField::source)) &&
            handler->edits.contains(matrixParam(row, MatrixField::destination)) &&
            handler->edits.contains(utilityOn) && host.controller->getParamNormalized(utilityOn) == 1.,
            "actual drop and power gestures reach VST3 controller and DAW automation");
        require(handler->edits.contains(matrixParam(row, MatrixField::bipolar)) &&
            handler->edits.contains(matrixParam(row, MatrixField::amount)) &&
            host.controller->getParamNormalized(matrixParam(row, MatrixField::bipolar)) == 1. &&
            std::abs(host.controller->getParamNormalized(matrixParam(row, MatrixField::amount)) - .4) < .005 &&
            host.controller->getParamNormalized(utilityLevel) == .5,
            "editor shortcuts set negative bipolar modulation independently of the base value through VST3");
        require(handler->edits.contains(utilityOrder) &&
            host.controller->getParamNormalized(utilityOrder) < host.controller->getParamNormalized(bodeOrder),
            "HTML chain reorder reaches VST3 order parameters");
        require(handler->edits.contains(envelopeLevel(1,true)) &&
            host.controller->getParamNormalized(envelopeLevel(1,true)) > 0.,
            "HTML envelope endpoint edit reaches the VST3 controller");
        require(handler->edits.contains(matrixParam(1, MatrixField::destination)) &&
            std::lround(host.controller->getParamNormalized(matrixParam(1, MatrixField::destination)) *
                destinationDomain) == utilityWidth + 1, "Y source gesture creates a second native route");
        require(handler->edits.contains(compressorParam(0,CompressorParam::present)) &&
            handler->edits.contains(compressorParam(1,CompressorParam::present)) &&
            handler->edits.contains(compressorParam(1,CompressorParam::gain)),
            "native controller receives edits for individual effect instances");
        require(handler->bypassValues == std::vector<double>{1., 0.}, "global bypass and re-enable reach DAW automation");
        require(handler->rowBypassValues == std::vector<double>{1., 0.}, "matrix bypass and repeated drop reactivate the existing row");
        require(handler->open.empty() && !handler->invalid, "balanced automation edit gestures");
        host.save(saved);
        require(host.controller->getState(&controllerState) == kResultOk, "save controller state after UI edits");
        firstRender = host.render(signal);
        host.controller->setComponentHandler(nullptr);
    }
    drainMessages();
    Host recalled(module);
    recalled.start();
    recalled.load(saved);
    rewind(controllerState);
    require(recalled.controller->setState(&controllerState) == kResultOk, "restore controller state after UI edits");
    require(routedRow(recalled) == row, "UI-created matrix route restored into a fresh VST3 instance");
    require(recalled.controller->getParamNormalized(envelopeLevel(1,true)) > 0.,
            "UI-created envelope endpoint restored into a fresh VST3 instance");
    attachAndDrive(recalled, script, port, L"reopen", capture);
    require(recalled.render(signal) == firstRender, "saved editor route recalls identical audible modulation");
    Host bypassed(module);
    bypassed.start();
    bypassed.load(saved);
    bypassed.automate(std::array{Control{matrixParam(row, MatrixField::bypass), 1.}});
    const auto base = bypassed.render(signal);
    Host opposite(module);
    opposite.start();
    opposite.load(saved);
    const auto depth = matrixParam(row, MatrixField::amount);
    opposite.automate(std::array{Control{depth, 1. - recalled.controller->getParamNormalized(depth)}});
    const auto positive = opposite.render(signal);
    Host unipolar(module);
    unipolar.start();
    unipolar.load(saved);
    unipolar.automate(std::array{Control{matrixParam(row, MatrixField::bipolar), 0.}});
    const auto oneSided = unipolar.render(signal);
    double maxDelta = 0., minLevel = 100., maxLevel = -100.;
    double directionDelta = 0., polarityDelta = 0.;
    for (std::size_t n = 4096; n < firstRender.size(); ++n) {
        maxDelta = std::max(maxDelta, std::abs(base[n][0] - firstRender[n][0]));
        minLevel = std::min(minLevel, firstRender[n][0]);
        maxLevel = std::max(maxLevel, firstRender[n][0]);
        directionDelta = std::max(directionDelta, std::abs(positive[n][0] - firstRender[n][0]));
        polarityDelta = std::max(polarityDelta, std::abs(oneSided[n][0] - firstRender[n][0]));
    }
    require(maxDelta > .005 && maxLevel - minLevel > .005, "browser drag produces measurable time-varying audio versus bypassed route");
    require(directionDelta > .005 && polarityDelta > .005, "depth sign and polarity make independent audible changes");
    std::cout << "PASS dragged LFO 1 to Utility Level on route " << row + 1 << ", saved and reloaded in a fresh instance; "
              << "modulated range " << minLevel << " to " << maxLevel << ", max difference from bypass " << maxDelta << '\n';
}

void loadFactoryFile(Host& host, const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    require(bytes.size() > 48, "read packaged VST3 factory file");
    MemoryStream input(bytes.data(), bytes.size());
    if (!PresetFile::loadPreset(&input, processorUid, host.component, host.controller))
        throw std::runtime_error("Steinberg SDK could not load " + path.string());
}

float savedControl(Host& host, ParamID id) {
    MemoryStream state;
    host.save(state);
    const std::size_t offset = (3 + static_cast<std::size_t>(id)) * sizeof(float);
    require(offset + sizeof(float) <= static_cast<std::size_t>(state.getSize()), "automated value exists in Rack state");
    float value{};
    std::memcpy(&value, state.getData() + offset, sizeof(float));
    return value;
}

void checkImportedMacros(const ModulePtr& module, const fs::path& preset, const Audio& stimulus) {
    Host original(module);
    original.start();
    loadFactoryFile(original, preset);
    require(savedControl(original, macroParam(2)) == 42.f / 127.f &&
            savedControl(original, roomMix) == 24.f / 127.f &&
            savedControl(original, roomDecay) == 17.f / 127.f &&
            savedControl(original, macroParam(4)) == 0.f &&
            savedControl(original, bvEnabled) == 0.f, "SW - MM 02 retains original macro and destination positions");
    const auto baseline = original.render(stimulus);

    Host edited(module);
    edited.start();
    loadFactoryFile(edited, preset);
    edited.automate(std::array{Control{macroParam(2), 1.}});
    require(savedControl(edited, roomMix) == 74.f / 127.f && savedControl(edited, roomDecay) == 54.f / 127.f,
            "continuous Macro 3 reaches both imported RV7000 Room destinations at exact native range endpoints");
    require(edited.render(stimulus) != baseline, "moving the imported reverb macro changes the stereo render");
    edited.automate(std::array{Control{macroParam(4), 1.}});
    require(savedControl(edited, bvEnabled) == .5f, "imported Macro 5 enables BV512 in its stepped On mode");
    edited.automate(std::array{Control{macroParam(4), 0.}});
    require(savedControl(edited, bvEnabled) == 0.f, "imported Macro 5 restores the original BV512 bypass");

    Host overridden(module);
    overridden.start();
    loadFactoryFile(overridden, preset);
    overridden.automate(std::array{Control{macroParam(2), 1.}, Control{roomMix, .25}});
    require(savedControl(overridden, roomMix) == .25f && savedControl(overridden, roomDecay) == 54.f / 127.f,
            "direct automation at the same offset takes priority only for its target");
    std::cout << "PASS SW - MM 02 live Combinator macro ranges, stepped BV512 power, audible Room response and automation priority.\n";
}

void checkImportedCvAudio(const ModulePtr& module, const fs::path& preset) {
    Audio stimulus(48000);
    for (std::size_t n = 0; n < stimulus.size(); ++n) {
        const auto t = static_cast<double>(n) / rate;
        const auto sample = .22 * std::sin(2. * std::numbers::pi * 111. * t)
                          + .12 * std::sin(2. * std::numbers::pi * 3643. * t);
        stimulus[n] = {sample, -.67 * sample};
    }
    const std::array notes{Note{0,36,true,1}, Note{5613,36,false,1}, Note{5849,36,true,2}};
    const auto checkLane = [&](Control power, ParamID selector, float expectedSource) {
        const auto render = [&](bool useCv) {
            Host host(module);
            host.start();
            loadFactoryFile(host, preset);
            require(savedControl(host,soundSource) == 1.f && savedControl(host,selector) == expectedSource,
                    "SW - MM 01 contains the expected synth CV settings");
            if (useCv) host.automate(std::array{power});
            else host.automate(std::array{power,Control{selector,0.}});
            return host.render(stimulus,{},notes);
        };
        const auto active = render(true);
        const auto disabled = render(false);
        double peakDifference = 0.;
        for (std::size_t n=0; n<active.size(); ++n) {
            for (std::size_t side=0; side<2; ++side)
                peakDifference = std::max(peakDifference,std::abs(active[n][side] - disabled[n][side]));
        }
        require(peakDifference > 1.e-5, "synth modulator CV measurably changes the VST3 effect output");
        return peakDifference;
    };
    const auto sweeper = checkLane({macroParam(3),1.},sweeperFreqCvSource,1.f/3.f);
    const auto echo = checkLane({echoMode,.5},echoFilterCvSource,2.f/3.f);
    std::cout << "PASS SW - MM 01 imported CV changes Sweeper and Echo audio compared to disabled connections (peak differences "
              << sweeper << ", " << echo << ").\n";
}

void runFactoryCheck(const ModulePtr& module, const fs::path& bundle, const fs::path& script,
                     unsigned port, const fs::path& capture) {
    Host direct(module);
    direct.start();
    const auto library = bundle / L"Contents" / L"Resources" / L"Presets";
    fs::path target, macroFixture, cvFixture;
    std::size_t count = 0;
    for (const auto& entry : fs::recursive_directory_iterator(library)) {
        if (!entry.is_regular_file() || _wcsicmp(entry.path().extension().c_str(), L".vstpreset") != 0) continue;
        loadFactoryFile(direct, entry.path());
        ++count;
        if (entry.path().stem() == L"Riddim Yonk 1") {
            require(target.empty(), "Riddim Yonk 1 has a single entry");
            target = entry.path();
        } else if (entry.path().stem() == L"SW - MM 02") {
            require(macroFixture.empty(), "SW - MM 02 has a single entry");
            macroFixture = entry.path();
        } else if (entry.path().stem() == L"SW - MM 01") {
            require(cvFixture.empty(), "SW - MM 01 has a single entry");
            cvFixture = entry.path();
        }
    }
    require(!target.empty() && !macroFixture.empty() && !cvFixture.empty(),
            "expected bundled presets for sound and recall checks");
    loadFactoryFile(direct, target);

    MemoryStream expected, saved, cursor;
    direct.save(expected);
    Audio stimulus(8192);
    for (std::size_t n = 0; n < stimulus.size(); ++n) {
        const auto t = static_cast<double>(n) / rate;
        const auto sample = .21 * std::sin(2. * std::numbers::pi * 93. * t)
                          + .13 * std::sin(2. * std::numbers::pi * 317. * t);
        stimulus[n] = {sample, -.73 * sample};
    }
    const auto reference = direct.render(stimulus);
    Host blank(module);
    blank.start();
    const auto dry = blank.render(stimulus);
    require(reference != dry, "Riddim Yonk 1 alters the input signal");

    {
        Host picked(module);
        picked.start();
        IPtr<Handler> handler = owned(new Handler(picked));
        require(picked.controller->setComponentHandler(handler) == kResultOk, "register factory host state handler");
        attachAndDrive(picked, script, port, L"factory-load", capture);
        picked.save(saved);
        require(picked.controller->getState(&cursor) == kResultOk, "save dedicated factory cursor");
        require(saved.getSize() == expected.getSize() && saved.getSize() > 0 &&
                std::memcmp(saved.getData(), expected.getData(), static_cast<std::size_t>(saved.getSize())) == 0,
                "embedded picker selects the identical processor state as Steinberg preset loading");
        require(picked.render(stimulus) == reference, "embedded picker and Steinberg preset render the same stereo audio");
        picked.controller->setComponentHandler(nullptr);
    }
    drainMessages();
    Host reopened(module);
    reopened.start();
    reopened.load(saved);
    rewind(cursor);
    require(reopened.controller->setState(&cursor) == kResultOk, "recall the selected factory cursor");
    attachAndDrive(reopened, script, port, L"factory-reopen", capture);
    require(reopened.render(stimulus) == reference, "fresh instance renders the same stereo audio after factory-state recall");
    Host userFile(module);
    userFile.start();
    loadFactoryFile(userFile, library / L"000 Live discovery" / L"Saved edited rack.vstpreset");
    require(savedControl(userFile, rackBypass) == 1.f && userFile.controller->getParamNormalized(rackBypass) == 1.,
            "SDK restores processor and controller rack bypass edited before native Save As");
    checkImportedMacros(module, macroFixture, stimulus);
    checkImportedCvAudio(module, cvFixture);
    std::cout << "PASS " << count << " packaged files loaded through Steinberg VST3 preset API. "
              << "Riddim Yonk 1 UI, direct file, and project-reopened renders match sample for sample.\n";
}
}

int main(int argc, char** argv) {
    const bool factory = argc >= 3 && std::string_view(argv[argc - 1]) == "--factory";
    const int args = argc - (factory ? 1 : 0);
    if (args < 2 || args > 3) {
        std::cerr << "Usage: RhythmRackWebCheck <VST3 bundle> [editor.png] [--factory]\n";
        return 2;
    }
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int result = 0;
    fs::path scratch;
    bool ownsScratch = false;
    try {
        require(SUCCEEDED(com), "enter the UI single-threaded apartment");
        scratch = fs::temp_directory_path() / ("riddm-web-check-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
        ownsScratch = fs::create_directory(scratch);
        require(ownsScratch, "create isolated WebView2 test directory");
        const auto port = localPort();
        const auto browserArgs = L"--remote-debugging-address=127.0.0.1 --remote-debugging-port=" + std::to_wstring(port);
        require(SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", browserArgs.c_str()) &&
                SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", (scratch / L"profile").c_str()),
                "configure the isolated WebView2 in this test process");
        const auto script = scratch / "browser_driver.py";
        std::ofstream driver(script, std::ios::binary);
        driver << browserSetup << browserPresetChecks << browserControlChecks << browserEditChecks;
        driver.close();
        require(bool(driver), "write the browser test driver");
        std::string error;
        auto bundle = fs::absolute(argv[1]);
        if (factory) {
            const auto fixture = scratch / "Rhythm Rack.vst3";
            fs::copy(bundle, fixture, fs::copy_options::recursive);
            bundle = fixture;
        }
        const auto module = VST3::Hosting::Module::create(bundle.string(), error);
        if (!module) throw std::runtime_error(error);
        const auto capture = args == 3 ? fs::absolute(argv[2]) : fs::path{};
        if (factory) runFactoryCheck(module, bundle, script, port, capture);
        else runWebCheck(module, script, port, capture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL HTML editor: " << error.what() << '\n';
        result = 1;
    }
    if (ownsScratch) {
        std::error_code ec;
        for (int attempt = 0; attempt < 40; ++attempt) {
            fs::remove_all(scratch, ec);
            if (!ec) break;
            drainMessages();
            Sleep(100);
        }
        if (ec) std::cerr << "WebView2 test profile is still in use at " << scratch << '\n';
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
