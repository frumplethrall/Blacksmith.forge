/*
 * Blacksmith/window/src/bs_window_raw_mouse.swift
 * Sealed Apple GameController.framework (GCMouse / GCKeyboard) raw hardware
 * mouse capture running on a dedicated userInteractive serial DispatchQueue.
 *
 * Completely off AppKit Thread 0 and independent of macOS WindowServer pointer
 * acceleration, display refresh rate, and game FPS.
 * ZERO mutable globals (Gate A6a). ZERO raw libc memory primitives (Gate A21).
 */
import BsWindowC
import Dispatch
import Foundation
import GameController

private final class BsLocked: @unchecked Sendable {
    private var value: RawMouseSharedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init?(initialState: RawMouseSharedState) {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        value = initialState
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout RawMouseSharedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
}

private let kRawMouseMaxDevices: Int = 16
private let kRawMouseStreamWindowNs: UInt64 = 120 * 1_000_000

private struct RawMouseSharedState {
    var alive: Bool = true
    var captureActive: Bool = false
    var deviceCount: UInt32 = 0
    var lastPacketNs: UInt64 = 0
    var packetsReceived: UInt64 = 0
    var packetsEmitted: UInt64 = 0
}

private struct FixedMouseSlots {
    private var slots: [GCMouse?] = Array(repeating: nil, count: kRawMouseMaxDevices)
    private(set) var count: Int = 0

    func contains(_ mouse: GCMouse) -> Bool {
        for i in 0..<count {
            if slots[i] === mouse { return true }
        }
        return false
    }

    mutating func append(_ mouse: GCMouse) -> Bool {
        guard count < kRawMouseMaxDevices, !contains(mouse) else { return false }
        slots[count] = mouse
        count += 1
        return true
    }

    mutating func remove(_ mouse: GCMouse) {
        for i in 0..<count {
            if slots[i] === mouse {
                let last = count - 1
                slots[i] = slots[last]
                slots[last] = nil
                count = last
                return
            }
        }
    }

    mutating func drain(_ body: (GCMouse) -> Void) {
        for i in 0..<count {
            if let m = slots[i] { body(m) }
            slots[i] = nil
        }
        count = 0
    }
}

private final class RawMouseEngine: @unchecked Sendable {
    private let onDelta: bs_raw_mouse_delta_cb_t
    private let onOverlayHotkey: bs_raw_mouse_overlay_hotkey_cb_t?
    private let ctx: UnsafeMutableRawPointer?
    private let queue: DispatchQueue
    private let shared: BsLocked

    // Queue-confined state (accessed strictly on `queue`)
    private var connectObs: NSObjectProtocol?
    private var disconnectObs: NSObjectProtocol?
    private var kbConnectObs: NSObjectProtocol?
    private var kbDisconnectObs: NSObjectProtocol?
    private var keyboard: GCKeyboard?
    private var devices = FixedMouseSlots()
    private var fracDx: Double = 0.0
    private var fracDy: Double = 0.0

    init?(
        onDelta: bs_raw_mouse_delta_cb_t,
        onOverlayHotkey: bs_raw_mouse_overlay_hotkey_cb_t?,
        ctx: UnsafeMutableRawPointer?
    ) {
        guard let locked = BsLocked(initialState: RawMouseSharedState()) else { return nil }
        self.onDelta = onDelta
        self.onOverlayHotkey = onOverlayHotkey
        self.ctx = ctx
        self.queue = DispatchQueue(label: "com.blacksmith.raw_mouse", qos: .userInteractive)
        self.shared = locked
    }

    func setCapture(_ active: Bool) {
        let changed = shared.withLock { st -> Bool in
            guard st.alive else { return false }
            let prev = st.captureActive
            st.captureActive = active
            return prev != active
        }
        guard changed else { return }
        queue.async { [weak self] in
            autoreleasepool {
                guard let self else { return }
                let (alive, cap) = self.shared.withLock { ($0.alive, $0.captureActive) }
                guard alive else { return }
                if cap {
                    self.startCaptureOnQueue()
                } else {
                    self.stopCaptureOnQueue()
                }
            }
        }
    }

    func isStreaming() -> Bool {
        let (cap, lastNs) = shared.withLock { ($0.captureActive, $0.lastPacketNs) }
        guard cap, lastNs != 0 else { return false }
        let nowNs = bs_os_uptime_ns()
        return nowNs >= lastNs && (nowNs - lastNs) <= kRawMouseStreamWindowNs
    }

    func fillStats(_ out: UnsafeMutablePointer<bs_raw_mouse_stats_t>) {
        let snap = shared.withLock { $0 }
        out.pointee.connected_devices = snap.deviceCount
        out.pointee.capture_active = snap.captureActive ? 1 : 0
        out.pointee.packets_received = snap.packetsReceived
        out.pointee.packets_emitted = snap.packetsEmitted
    }

    func shutdown() {
        shared.withLock { st in
            st.alive = false
            st.captureActive = false
        }
        queue.sync {
            autoreleasepool {
                self.stopCaptureOnQueue()
            }
        }
    }

    private func handleDeltaOnQueue(dx: Float, dy: Float) {
        let nowNs = bs_os_uptime_ns()
        let shouldEmit = shared.withLock { st -> Bool in
            guard st.alive else { return false }
            st.packetsReceived &+= 1
            st.lastPacketNs = nowNs
            return st.captureActive
        }
        guard shouldEmit else {
            fracDx = 0.0
            fracDy = 0.0
            return
        }
        // GCMouseInput uses Cartesian Y-up (+dy = up); Win32 RAWMOUSE.lLastY is Y-down.
        guard dx.isFinite && dy.isFinite else { return }
        fracDx += Double(dx)
        fracDy += Double(-dy)
        let cx = min(max(fracDx, Double(Int32.min)), Double(Int32.max))
        let cy = min(max(fracDy, Double(Int32.min)), Double(Int32.max))
        let ix = Int32(cx)
        let iy = Int32(cy)
        fracDx = cx - Double(ix)
        fracDy = cy - Double(iy)
        if ix != 0 || iy != 0 {
            shared.withLock { $0.packetsEmitted &+= 1 }
            onDelta(ctx, ix, iy)
        }
    }

    private func attachMouseOnQueue(_ mouse: GCMouse) {
        let alive = shared.withLock { $0.alive }
        guard alive, devices.append(mouse) else { return }
        shared.withLock { $0.deviceCount = UInt32(devices.count) }
        mouse.handlerQueue = queue
        mouse.mouseInput?.mouseMovedHandler = { [weak self] _, deltaX, deltaY in
            guard let self else { return }
            self.handleDeltaOnQueue(dx: deltaX, dy: deltaY)
        }
    }

    private func detachMouseOnQueue(_ mouse: GCMouse) {
        mouse.mouseInput?.mouseMovedHandler = nil
        mouse.handlerQueue = DispatchQueue.main
        devices.remove(mouse)
        shared.withLock { $0.deviceCount = UInt32(devices.count) }
    }

    private func attachKeyboardOnQueue(_ kb: GCKeyboard) {
        guard let hotkeyCb = onOverlayHotkey else { return }
        let alive = shared.withLock { $0.alive }
        guard alive, keyboard !== kb else { return }
        if let prev = keyboard {
            prev.keyboardInput?.keyChangedHandler = nil
            prev.handlerQueue = DispatchQueue.main
        }
        keyboard = kb
        kb.handlerQueue = queue
        let cbCtx = ctx
        kb.keyboardInput?.keyChangedHandler = { [weak self] kbInput, _, keyCode, pressed in
            guard pressed, keyCode == .tab, let self else { return }
            guard self.shared.withLock({ $0.alive }) else { return }
            let shift = (kbInput.button(forKeyCode: .leftShift)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .rightShift)?.isPressed == true)
            let other = (kbInput.button(forKeyCode: .leftGUI)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .rightGUI)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .leftControl)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .rightControl)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .leftAlt)?.isPressed == true) ||
                        (kbInput.button(forKeyCode: .rightAlt)?.isPressed == true)
            if shift && !other {
                hotkeyCb(cbCtx)
            }
        }
    }

    private func detachKeyboardOnQueue(_ kb: GCKeyboard) {
        kb.keyboardInput?.keyChangedHandler = nil
        kb.handlerQueue = DispatchQueue.main
        if keyboard === kb { keyboard = nil }
    }

    private func startCaptureOnQueue() {
        let canStart = shared.withLock { $0.alive && $0.captureActive }
        guard canStart, connectObs == nil else { return }
        let nc = NotificationCenter.default
        connectObs = nc.addObserver(forName: .GCMouseDidConnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let mouse = note.object as? GCMouse else { return }
            self.queue.async { [weak self] in
                guard let self, self.shared.withLock({ $0.alive && $0.captureActive }) else { return }
                self.attachMouseOnQueue(mouse)
            }
        }
        disconnectObs = nc.addObserver(forName: .GCMouseDidDisconnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let mouse = note.object as? GCMouse else { return }
            self.queue.async { [weak self] in
                guard let self, self.shared.withLock({ $0.alive }) else { return }
                self.detachMouseOnQueue(mouse)
            }
        }
        for mouse in GCMouse.mice() {
            attachMouseOnQueue(mouse)
        }
        startKeyboardObserversOnQueue(nc)
    }

    private func startKeyboardObserversOnQueue(_ nc: NotificationCenter) {
        guard onOverlayHotkey != nil, kbConnectObs == nil else { return }
        kbConnectObs = nc.addObserver(forName: .GCKeyboardDidConnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let kb = note.object as? GCKeyboard else { return }
            self.queue.async { [weak self] in
                guard let self, self.shared.withLock({ $0.alive && $0.captureActive }) else { return }
                self.attachKeyboardOnQueue(kb)
            }
        }
        kbDisconnectObs = nc.addObserver(forName: .GCKeyboardDidDisconnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let kb = note.object as? GCKeyboard else { return }
            self.queue.async { [weak self] in
                guard let self, self.shared.withLock({ $0.alive }) else { return }
                self.detachKeyboardOnQueue(kb)
            }
        }
        if let kb = GCKeyboard.coalesced {
            attachKeyboardOnQueue(kb)
        }
    }

    private func stopCaptureOnQueue() {
        let nc = NotificationCenter.default
        if let obs = connectObs      { nc.removeObserver(obs); connectObs = nil }
        if let obs = disconnectObs   { nc.removeObserver(obs); disconnectObs = nil }
        if let obs = kbConnectObs    { nc.removeObserver(obs); kbConnectObs = nil }
        if let obs = kbDisconnectObs { nc.removeObserver(obs); kbDisconnectObs = nil }
        devices.drain { mouse in
            mouse.mouseInput?.mouseMovedHandler = nil
            mouse.handlerQueue = DispatchQueue.main
        }
        if let kb = keyboard {
            kb.keyboardInput?.keyChangedHandler = nil
            kb.handlerQueue = DispatchQueue.main
            keyboard = nil
        }
        fracDx = 0.0
        fracDy = 0.0
        shared.withLock { st in
            st.deviceCount = 0
            st.lastPacketNs = 0
        }
    }
}

@_cdecl("bs_raw_mouse_create")
public func bs_raw_mouse_create(_ deps: UnsafePointer<bs_raw_mouse_deps_t>?) -> OpaquePointer? {
    guard let deps, let onDelta = deps.pointee.on_delta else { return nil }
    guard let engine = RawMouseEngine(
        onDelta: onDelta,
        onOverlayHotkey: deps.pointee.on_overlay_hotkey,
        ctx: deps.pointee.ctx
    ) else { return nil }
    return OpaquePointer(Unmanaged.passRetained(engine).toOpaque())
}

@_cdecl("bs_raw_mouse_destroy")
public func bs_raw_mouse_destroy(_ rm: OpaquePointer?) {
    guard let rm else { return }
    let engine = Unmanaged<RawMouseEngine>.fromOpaque(UnsafeMutableRawPointer(rm)).takeRetainedValue()
    engine.shutdown()
}

@_cdecl("bs_raw_mouse_set_capture")
public func bs_raw_mouse_set_capture(_ rm: OpaquePointer?, _ active: Int32) {
    guard let rm else { return }
    let engine = Unmanaged<RawMouseEngine>.fromOpaque(UnsafeMutableRawPointer(rm)).takeUnretainedValue()
    engine.setCapture(active != 0)
}

@_cdecl("bs_raw_mouse_is_streaming")
public func bs_raw_mouse_is_streaming(_ rm: OpaquePointer?) -> Int32 {
    guard let rm else { return 0 }
    let engine = Unmanaged<RawMouseEngine>.fromOpaque(UnsafeMutableRawPointer(rm)).takeUnretainedValue()
    return engine.isStreaming() ? 1 : 0
}

@_cdecl("bs_raw_mouse_get_stats")
public func bs_raw_mouse_get_stats(_ rm: OpaquePointer?, _ out: UnsafeMutablePointer<bs_raw_mouse_stats_t>?) {
    guard let out else { return }
    bs_mem_zero(nil, out, UInt64(MemoryLayout<bs_raw_mouse_stats_t>.size))
    guard let rm else { return }
    let engine = Unmanaged<RawMouseEngine>.fromOpaque(UnsafeMutableRawPointer(rm)).takeUnretainedValue()
    engine.fillStats(out)
}
