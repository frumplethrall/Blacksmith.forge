/*
 * Blacksmith/window/src/bs_window_surface.swift
 * Standalone Thread-0 AppKit / NSWindow / CALayer desktop bitmap surface window.
 *
 * Links ONLY AppKit + QuartzCore + CoreGraphics + CoreFoundation — ZERO Metal,
 * Forge, GDI, Vulkan, Direct3D, or Wine headers; ZERO mutable globals (Gate A6a);
 * ZERO raw libc memory primitives (Gate A21).
 */
import AppKit
import BsWindowC
import CoreFoundation
import CoreGraphics
import Foundation
import QuartzCore

private final class BsLocked: @unchecked Sendable {
    private var value: SurfaceLockedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init?(initialState: SurfaceLockedState) {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        value = initialState
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout SurfaceLockedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
}

private let kSwMinDim: UInt32 = 16
private let kSwMaxDim: UInt32 = 16384

private func swFreeProviderData(_ info: UnsafeMutableRawPointer?, _ data: UnsafeRawPointer, _ size: Int) {
    _ = info
    _ = size
    bs_mem_host_free(nil, UnsafeMutableRawPointer(mutating: data))
}

private func swClampDim(_ v: UInt32, fallback: UInt32) -> UInt32 {
    let eff = (v == 0) ? fallback : v
    return min(max(eff, kSwMinDim), kSwMaxDim)
}

private func swClampScrollInt32(_ v: CGFloat) -> Int32 {
    guard v.isFinite else { return 0 }
    let scaled = Double(v) * 120.0
    let clamped = min(max(scaled, Double(Int32.min)), Double(Int32.max))
    return Int32(llround(clamped))
}

private func swPrimaryScreenTop() -> CGFloat {
    let sc = NSScreen.screens.first ?? NSScreen.main
    return sc.map { $0.frame.origin.y + $0.frame.size.height } ?? 1080.0
}

private func swDesktopToAppKitContent(x: Int32, y: Int32, w: UInt32, h: UInt32) -> NSRect {
    let screenTop = swPrimaryScreenTop()
    let appKitY = screenTop - CGFloat(y) - CGFloat(h)
    return NSRect(x: CGFloat(x), y: appKitY, width: CGFloat(w), height: CGFloat(h))
}

private func swAppKitContentToDesktop(_ content: NSRect) -> (x: Int32, y: Int32, w: UInt32, h: UInt32) {
    let screenTop = swPrimaryScreenTop()
    let dx = Int32(llround(min(max(Double(content.origin.x), Double(Int32.min)), Double(Int32.max))))
    let dy = Int32(llround(min(max(Double(screenTop - content.origin.y - content.size.height), Double(Int32.min)), Double(Int32.max))))
    let dw: UInt32 = content.size.width > 0.0 ? UInt32(llround(min(Double(content.size.width), Double(UInt32.max)))) : 0
    let dh: UInt32 = content.size.height > 0.0 ? UInt32(llround(min(Double(content.size.height), Double(UInt32.max)))) : 0
    return (dx, dy, dw, dh)
}

private final class SurfaceLockedState {
    var alive: Bool = true
    var x: Int32 = 0
    var y: Int32 = 0
    var width: UInt32 = 0
    var height: UInt32 = 0
    var visible: Bool = false
    var closed: Bool = false
    var presentedWidth: UInt32 = 0
    var presentedHeight: UInt32 = 0
    var presentCount: UInt64 = 0
    var title: String = "Window"
    var pendingImg: CGImage?
    var pendingW: UInt32 = 0
    var pendingH: UInt32 = 0
    var presentScheduled: Bool = false
}

private final class BSSurfaceView: NSView {
    weak var owner: SurfaceWindowBox?
    var bitmapLayer: CALayer?
    private var btnMask: UInt32 = 0

    override func makeBackingLayer() -> CALayer {
        let layer = CALayer()
        layer.backgroundColor = CGColor.black
        layer.contentsGravity = .resize
        layer.masksToBounds = true
        self.bitmapLayer = layer
        return layer
    }

    override var wantsUpdateLayer: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func keyDown(with event: NSEvent) {
        guard let owner else { return }
        var ch: UInt32 = 0
        if let chars = event.characters, let first = chars.utf16.first {
            ch = UInt32(first)
        }
        owner.emitInputEvent(
            type: BS_SURFACE_INPUT_KEYDOWN.rawValue,
            code: UInt32(event.keyCode),
            x: event.isARepeat ? 1 : 0,
            y: Int32(ch)
        )
    }

    override func keyUp(with event: NSEvent) {
        owner?.emitInputEvent(type: BS_SURFACE_INPUT_KEYUP.rawValue, code: UInt32(event.keyCode), x: 0, y: 0)
    }

    private func emitMouseMove(_ event: NSEvent) {
        guard let owner else { return }
        var cx: Int32 = 0
        var cy: Int32 = 0
        bs_win_client_pos_from_event(self, event, &cx, &cy)
        owner.emitInputEvent(type: BS_SURFACE_INPUT_MOUSEMOVE.rawValue, code: btnMask, x: cx, y: cy)
    }

    private func emitMouseButton(_ event: NSEvent, button btn: UInt32, down: Bool) {
        guard let owner else { return }
        let bit: UInt32 = (btn < 8) ? (1 << btn) : 0
        if down { btnMask |= bit } else { btnMask &= ~bit }
        var cx: Int32 = 0
        var cy: Int32 = 0
        bs_win_client_pos_from_event(self, event, &cx, &cy)
        let code = (btn & 0xFF) | (btnMask << 8)
        let evType = down ? BS_SURFACE_INPUT_MOUSEDOWN.rawValue : BS_SURFACE_INPUT_MOUSEUP.rawValue
        owner.emitInputEvent(type: evType, code: code, x: cx, y: cy)
    }

    override func mouseMoved(with event: NSEvent)        { emitMouseMove(event) }
    override func mouseDragged(with event: NSEvent)      { emitMouseMove(event) }
    override func rightMouseDragged(with event: NSEvent) { emitMouseMove(event) }
    override func otherMouseDragged(with event: NSEvent) { emitMouseMove(event) }

    override func mouseDown(with event: NSEvent)      { emitMouseButton(event, button: 0, down: true) }
    override func mouseUp(with event: NSEvent)        { emitMouseButton(event, button: 0, down: false) }
    override func rightMouseDown(with event: NSEvent) { emitMouseButton(event, button: 1, down: true) }
    override func rightMouseUp(with event: NSEvent)   { emitMouseButton(event, button: 1, down: false) }
    func clearButtonMask() { btnMask = 0 }

    override func otherMouseDown(with event: NSEvent) {
        let bn = event.buttonNumber
        guard bn >= 0 && bn < 8 else { return }
        emitMouseButton(event, button: UInt32(bn), down: true)
    }
    override func otherMouseUp(with event: NSEvent) {
        let bn = event.buttonNumber
        guard bn >= 0 && bn < 8 else { return }
        emitMouseButton(event, button: UInt32(bn), down: false)
    }

    override func scrollWheel(with event: NSEvent) {
        guard let owner else { return }
        let dx = swClampScrollInt32(event.scrollingDeltaX)
        let dy = swClampScrollInt32(event.scrollingDeltaY)
        owner.emitInputEvent(type: BS_SURFACE_INPUT_MOUSEWHEEL.rawValue, code: 0, x: dx, y: dy)
    }
}

private final class BSSurfaceWindowDelegate: NSObject, NSWindowDelegate {
    weak var owner: SurfaceWindowBox?

    private func syncGeometry(from w: NSWindow, emitType: UInt32) {
        guard let owner else { return }
        let content = w.contentRect(forFrameRect: w.frame)
        let g = swAppKitContentToDesktop(content)
        owner.updateGeometry(x: g.x, y: g.y, w: g.w, h: g.h)
        if emitType != 0 {
            owner.emitWindowEvent(type: emitType, x: g.x, y: g.y, w: g.w, h: g.h, flags: 0)
        }
    }

    func windowDidResize(_ note: Notification) {
        guard let w = note.object as? NSWindow else { return }
        syncGeometry(from: w, emitType: BS_SURFACE_WIN_EVENT_RESIZE.rawValue)
    }

    func windowDidMove(_ note: Notification) {
        guard let w = note.object as? NSWindow else { return }
        syncGeometry(from: w, emitType: BS_SURFACE_WIN_EVENT_MOVE.rawValue)
    }

    func windowDidBecomeKey(_ note: Notification) {
        if let w = note.object as? NSWindow {
            syncGeometry(from: w, emitType: 0)
        }
        guard let owner else { return }
        let g = owner.readGeometry()
        owner.emitWindowEvent(type: BS_SURFACE_WIN_EVENT_FOCUS.rawValue, x: g.x, y: g.y, w: g.w, h: g.h, flags: 1)
    }

    func windowDidResignKey(_ note: Notification) {
        owner?.onResignKey()
        owner?.emitWindowEvent(type: BS_SURFACE_WIN_EVENT_FOCUS.rawValue, x: 0, y: 0, w: 0, h: 0, flags: 0)
    }

    func windowWillClose(_ note: Notification) {
        guard let owner else { return }
        // Native desktop windows never stop NSApp when closed individually.
        if owner.markClosedIfOpen() {
            owner.emitWindowEvent(type: BS_SURFACE_WIN_EVENT_CLOSE.rawValue, x: 0, y: 0, w: 0, h: 0, flags: 0)
        }
    }
}

private final class SurfaceWindowBox: @unchecked Sendable {
    private let onWindowEvent: bs_surface_window_event_cb_t?
    private let onInputEvent: bs_surface_input_event_cb_t?
    private let userCtx: UnsafeMutableRawPointer?
    private let state: BsLocked

    // Thread-0 AppKit-confined objects
    private var window: NSWindow?
    private var view: BSSurfaceView?
    private var delegate: BSSurfaceWindowDelegate?
    private var surfaceLayer: CALayer?

    init?(
        onWindowEvent: bs_surface_window_event_cb_t?,
        onInputEvent: bs_surface_input_event_cb_t?,
        userCtx: UnsafeMutableRawPointer?
    ) {
        guard let locked = BsLocked(initialState: SurfaceLockedState()) else { return nil }
        self.onWindowEvent = onWindowEvent
        self.onInputEvent = onInputEvent
        self.userCtx = userCtx
        self.state = locked
    }

    func onResignKey() { view?.clearButtonMask() }

    func setupOnMain(x: Int32, y: Int32, w: UInt32, h: UInt32, visible: Bool, title: String) -> Bool {
        _ = NSApplication.shared
        NSApp.setActivationPolicy(.regular)

        var contentRect = swDesktopToAppKitContent(x: x, y: y, w: w, h: h)
        if x == 0 && y == 0, let sc = NSScreen.screens.first ?? NSScreen.main {
            let vis = sc.visibleFrame
            contentRect.origin.x = vis.origin.x + floor((vis.size.width - CGFloat(w)) * 0.5)
            contentRect.origin.y = vis.origin.y + floor((vis.size.height - CGFloat(h)) * 0.5)
        }

        guard let win = bs_win_create_standard_nswindow(contentRect, title) else { return false }
        let v = BSSurfaceView(frame: NSRect(x: 0.0, y: 0.0, width: CGFloat(w), height: CGFloat(h)))
        v.wantsLayer = true
        v.owner = self
        win.contentView = v
        win.makeFirstResponder(v)
        let sLayer = v.bitmapLayer ?? v.layer

        let del = BSSurfaceWindowDelegate()
        del.owner = self
        win.delegate = del

        self.window = win
        self.view = v
        self.delegate = del
        self.surfaceLayer = sLayer

        let actual = swAppKitContentToDesktop(win.contentRect(forFrameRect: win.frame))
        state.withLock { st in
            st.x = actual.x
            st.y = actual.y
            st.width = actual.w
            st.height = actual.h
            st.visible = visible
            st.closed = false
            st.title = title
        }

        if visible {
            win.makeKeyAndOrderFront(nil)
            NSApp.finishLaunching()
            NSApp.activate(ignoringOtherApps: true)
            win.makeKeyAndOrderFront(nil)
        } else {
            win.orderOut(nil)
        }
        return true
    }

    func updateGeometry(x: Int32, y: Int32, w: UInt32, h: UInt32) {
        state.withLock { st in
            st.x = x; st.y = y; st.width = w; st.height = h
        }
    }

    func readGeometry() -> (x: Int32, y: Int32, w: UInt32, h: UInt32) {
        state.withLock { ($0.x, $0.y, $0.width, $0.height) }
    }

    func markClosedIfOpen() -> Bool {
        state.withLock { st in
            let wasOpen = !st.closed
            st.closed = true
            st.visible = false
            return wasOpen
        }
    }

    func emitWindowEvent(type: UInt32, x: Int32, y: Int32, w: UInt32, h: UInt32, flags: UInt32) {
        guard let cb = onWindowEvent else { return }
        var ev = bs_surface_window_event_t(event_type: type, x: x, y: y, width: w, height: h, flags: flags)
        cb(userCtx, &ev)
    }

    func emitInputEvent(type: UInt32, code: UInt32, x: Int32, y: Int32) {
        guard let cb = onInputEvent else { return }
        var ev = bs_surface_input_event_t(event_type: type, code: code, x: x, y: y)
        cb(userCtx, &ev)
    }

    func presentBgra(width: UInt32, height: UInt32, stride: UInt32, pixels: UnsafeRawPointer) -> Int32 {
        guard width > 0, height > 0, width <= kSwMaxDim, height <= kSwMaxDim else {
            return BS_SURFACE_WIN_ERR_INVALID.rawValue
        }
        let tightStride = UInt64(width) * 4
        guard UInt64(stride) >= tightStride else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
        if state.withLock({ !$0.alive || $0.closed }) { return BS_SURFACE_WIN_ERR_CLOSED.rawValue }

        let totalBytes = tightStride * UInt64(height)
        guard let owned = bs_mem_host_alloc(nil, totalBytes, 16) else {
            return BS_SURFACE_WIN_ERR_NOMEM.rawValue
        }
        if UInt64(stride) == tightStride {
            bs_mem_copy(nil, owned, totalBytes, pixels, totalBytes)
        } else {
            for r in 0..<Int(height) {
                let dstRow = owned.advanced(by: r * Int(tightStride))
                let srcRow = pixels.advanced(by: r * Int(stride))
                bs_mem_copy(nil, dstRow, tightStride, srcRow, tightStride)
            }
        }

        guard let provider = CGDataProvider(
            dataInfo: nil,
            data: owned,
            size: Int(totalBytes),
            releaseData: swFreeProviderData
        ) else {
            bs_mem_host_free(nil, owned)
            return BS_SURFACE_WIN_ERR_NOMEM.rawValue
        }
        let cs = CGColorSpace(name: CGColorSpace.sRGB) ?? CGColorSpaceCreateDeviceRGB()
        let bi = CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.noneSkipFirst.rawValue)
        guard let img = CGImage(
            width: Int(width),
            height: Int(height),
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: Int(tightStride),
            space: cs,
            bitmapInfo: bi,
            provider: provider,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        ) else {
            return BS_SURFACE_WIN_ERR_NOMEM.rawValue
        }

        let sched: (ok: Bool, needSched: Bool) = state.withLock { st in
            guard st.alive, !st.closed else { return (false, false) }
            st.pendingImg = img
            st.pendingW = width
            st.pendingH = height
            let need = !st.presentScheduled
            if need { st.presentScheduled = true }
            return (true, need)
        }
        guard sched.ok else { return BS_SURFACE_WIN_ERR_CLOSED.rawValue }
        guard sched.needSched else { return BS_SURFACE_WIN_OK.rawValue }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let commitImg: CGImage? = self.state.withLock { st in
                let cur = st.pendingImg
                let pw = st.pendingW
                let ph = st.pendingH
                st.pendingImg = nil
                st.presentScheduled = false
                guard st.alive, !st.closed, let cur else { return nil }
                st.presentedWidth = pw
                st.presentedHeight = ph
                st.presentCount &+= 1
                return cur
            }
            guard let commitImg, let layer = self.surfaceLayer else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer.contents = commitImg
            CATransaction.commit()
        }
        return BS_SURFACE_WIN_OK.rawValue
    }

    func setTitle(_ title: String) -> Int32 {
        let ok = state.withLock { st -> Bool in
            guard st.alive, !st.closed else { return false }
            st.title = title
            return true
        }
        guard ok else { return BS_SURFACE_WIN_ERR_CLOSED.rawValue }
        bs_win_run_main_async { [weak self] in
            guard let self, self.state.withLock({ $0.alive }) else { return }
            self.window?.title = title
        }
        return BS_SURFACE_WIN_OK.rawValue
    }

    func setFrame(x: Int32, y: Int32, width: UInt32, height: UInt32, visible: Bool) -> Int32 {
        let cw = swClampDim(width, fallback: 640)
        let ch = swClampDim(height, fallback: 480)
        let ok = state.withLock { st -> Bool in
            guard st.alive, !st.closed else { return false }
            st.x = x; st.y = y; st.width = cw; st.height = ch; st.visible = visible
            return true
        }
        guard ok else { return BS_SURFACE_WIN_ERR_CLOSED.rawValue }
        bs_win_run_main_async { [weak self] in
            guard let self, self.state.withLock({ $0.alive }), let win = self.window else { return }
            let content = swDesktopToAppKitContent(x: x, y: y, w: cw, h: ch)
            let frame = win.frameRect(forContentRect: content)
            win.setFrame(frame, display: true)
            if visible {
                NSApp.setActivationPolicy(.regular)
                NSApp.activate(ignoringOtherApps: true)
                win.makeKeyAndOrderFront(nil)
            } else {
                win.orderOut(nil)
            }
        }
        return BS_SURFACE_WIN_OK.rawValue
    }

    func requestClose() -> Int32 {
        if state.withLock({ !$0.alive || $0.closed }) { return BS_SURFACE_WIN_ERR_CLOSED.rawValue }
        bs_win_run_main_sync { [weak self] in
            guard let self, self.state.withLock({ $0.alive }) else { return }
            self.window?.close()
        }
        return BS_SURFACE_WIN_OK.rawValue
    }

    func fillState(_ out: UnsafeMutablePointer<bs_surface_window_state_t>) {
        bs_mem_zero(nil, out, UInt64(MemoryLayout<bs_surface_window_state_t>.size))
        let snap = state.withLock { st in
            (st.x, st.y, st.width, st.height, st.visible, st.closed,
             st.presentedWidth, st.presentedHeight, st.presentCount, st.title)
        }
        out.pointee.x = snap.0
        out.pointee.y = snap.1
        out.pointee.width = snap.2
        out.pointee.height = snap.3
        out.pointee.visible = snap.4 ? 1 : 0
        out.pointee.closed = snap.5 ? 1 : 0
        out.pointee.presented_width = snap.6
        out.pointee.presented_height = snap.7
        out.pointee.present_count = snap.8
        withUnsafeMutableBytes(of: &out.pointee.title) { raw in
            let cap = raw.count - 1
            var i = 0
            for b in snap.9.utf8 {
                if i >= cap { break }
                raw[i] = b
                i += 1
            }
            raw[i] = 0
        }
    }

    func shutdown() {
        state.withLock { st in
            st.alive = false
            st.pendingImg = nil
            st.presentScheduled = false
        }
        bs_win_run_main_sync {
            autoreleasepool {
                self.surfaceLayer?.contents = nil
                self.view?.owner = nil
                self.view?.bitmapLayer = nil
                self.view?.wantsLayer = false
                self.delegate?.owner = nil
                self.delegate = nil
                self.view = nil
                self.surfaceLayer = nil
                bs_win_detach_and_close_nswindow(self.window)
                self.window = nil
            }
            bs_win_flush_windowserver()
        }
    }
}

@_cdecl("bs_surface_window_create")
public func bs_surface_window_create(
    _ info: UnsafePointer<bs_surface_window_create_info_t>?
) -> OpaquePointer? {
    let flags = info?.pointee.flags ?? 0
    guard flags == 0 else { return nil }

    let x = info?.pointee.x ?? 0
    let y = info?.pointee.y ?? 0
    let initW = swClampDim(info?.pointee.width ?? 0, fallback: 640)
    let initH = swClampDim(info?.pointee.height ?? 0, fallback: 480)
    let visible = (info?.pointee.visible ?? 0) != 0
    let title: String
    if let rawTitle = info?.pointee.title, rawTitle[0] != 0 {
        title = String(cString: rawTitle)
    } else {
        title = "Window"
    }

    guard let box = SurfaceWindowBox(
        onWindowEvent: info?.pointee.on_window_event,
        onInputEvent: info?.pointee.on_input_event,
        userCtx: info?.pointee.user_ctx
    ) else { return nil }
    var setupOk = false
    bs_win_run_main_sync {
        setupOk = box.setupOnMain(x: x, y: y, w: initW, h: initH, visible: visible, title: title)
    }
    guard setupOk else { return nil }
    return OpaquePointer(Unmanaged.passRetained(box).toOpaque())
}

@_cdecl("bs_surface_window_destroy")
public func bs_surface_window_destroy(_ win: OpaquePointer?) {
    guard let win else { return }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeRetainedValue()
    box.shutdown()
}

@_cdecl("bs_surface_window_present_bgra")
public func bs_surface_window_present_bgra(
    _ win: OpaquePointer?,
    _ width: UInt32,
    _ height: UInt32,
    _ stride: UInt32,
    _ bgraPixels: UnsafeRawPointer?
) -> Int32 {
    guard let win, let bgraPixels else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeUnretainedValue()
    return box.presentBgra(width: width, height: height, stride: stride, pixels: bgraPixels)
}

@_cdecl("bs_surface_window_set_title")
public func bs_surface_window_set_title(
    _ win: OpaquePointer?,
    _ utf8Title: UnsafePointer<CChar>?
) -> Int32 {
    guard let win, let utf8Title else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeUnretainedValue()
    return box.setTitle(String(cString: utf8Title))
}

@_cdecl("bs_surface_window_set_frame")
public func bs_surface_window_set_frame(
    _ win: OpaquePointer?,
    _ x: Int32,
    _ y: Int32,
    _ width: UInt32,
    _ height: UInt32,
    _ visible: UInt32
) -> Int32 {
    guard let win else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeUnretainedValue()
    return box.setFrame(x: x, y: y, width: width, height: height, visible: visible != 0)
}

@_cdecl("bs_surface_window_request_close")
public func bs_surface_window_request_close(_ win: OpaquePointer?) -> Int32 {
    guard let win else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeUnretainedValue()
    return box.requestClose()
}

@_cdecl("bs_surface_window_get_state")
public func bs_surface_window_get_state(
    _ win: OpaquePointer?,
    _ outState: UnsafeMutablePointer<bs_surface_window_state_t>?
) -> Int32 {
    guard let win, let outState else { return BS_SURFACE_WIN_ERR_INVALID.rawValue }
    let box = Unmanaged<SurfaceWindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeUnretainedValue()
    box.fillState(outState)
    return BS_SURFACE_WIN_OK.rawValue
}

private final class SurfaceAppLoopBox: @unchecked Sendable {
    private let lk: UnsafeMutablePointer<bs_lock_t>
    private var alive: Bool = true
    private var pending: Bool = false
    // Thread-0 AppKit-confined ownership flag
    private var ownsAppLoop: Bool = false

    init?() {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }

    deinit { bs_mem_host_free(nil, lk) }

    func ensure() {
        bs_lock_lock(lk)
        let shouldSchedule = alive && !pending
        if shouldSchedule { pending = true }
        bs_lock_unlock(lk)
        guard shouldSchedule else { return }
        bs_win_run_main_loop_entry { [weak self] in
            guard let self else { return }
            bs_lock_lock(self.lk)
            let runNow = self.alive && self.pending
            if runNow { self.pending = false }
            bs_lock_unlock(self.lk)
            guard runNow else { return }
            _ = NSApplication.shared
            NSApp.setActivationPolicy(.regular)
            NSApp.activate(ignoringOtherApps: true)
            if !NSApp.isRunning {
                self.ownsAppLoop = true
                NSApp.run()
            }
        }
    }

    func cancelPending() {
        bs_lock_lock(lk)
        pending = false
        bs_lock_unlock(lk)
    }

    func shutdown() {
        bs_lock_lock(lk)
        alive = false
        pending = false
        bs_lock_unlock(lk)
        bs_win_run_main_sync {
            if self.ownsAppLoop {
                self.ownsAppLoop = false
                bs_win_post_app_stop()
            }
        }
    }
}

@_cdecl("bs_surface_app_loop_create")
public func bs_surface_app_loop_create() -> OpaquePointer? {
    guard let box = SurfaceAppLoopBox() else { return nil }
    return OpaquePointer(Unmanaged.passRetained(box).toOpaque())
}

@_cdecl("bs_surface_app_loop_ensure")
public func bs_surface_app_loop_ensure(_ loop: OpaquePointer?) {
    guard let loop else { return }
    let box = Unmanaged<SurfaceAppLoopBox>.fromOpaque(UnsafeMutableRawPointer(loop)).takeUnretainedValue()
    box.ensure()
}

@_cdecl("bs_surface_app_loop_cancel_pending")
public func bs_surface_app_loop_cancel_pending(_ loop: OpaquePointer?) {
    guard let loop else { return }
    let box = Unmanaged<SurfaceAppLoopBox>.fromOpaque(UnsafeMutableRawPointer(loop)).takeUnretainedValue()
    box.cancelPending()
}

@_cdecl("bs_surface_app_loop_destroy")
public func bs_surface_app_loop_destroy(_ loop: OpaquePointer?) {
    guard let loop else { return }
    let box = Unmanaged<SurfaceAppLoopBox>.fromOpaque(UnsafeMutableRawPointer(loop)).takeRetainedValue()
    box.shutdown()
}
