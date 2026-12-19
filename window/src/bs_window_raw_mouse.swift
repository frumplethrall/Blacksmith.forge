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
import Darwin
import Dispatch
import Foundation
import GameController

private final class BsLocked: @unchecked Sendable {
    private var value: RawMouseSharedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init(initialState: RawMouseSharedState) {
        value = initialState
        lk = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size))!
            .assumingMemoryBound(to: bs_lock_t.self)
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
    private var s0: GCMouse?;  private var s1: GCMouse?;  private var s2: GCMouse?;  private var s3: GCMouse?
    private var s4: GCMouse?;  private var s5: GCMouse?;  private var s6: GCMouse?;  private var s7: GCMouse?
    private var s8: GCMouse?;  private var s9: GCMouse?;  private var s10: GCMouse?; private var s11: GCMouse?
    private var s12: GCMouse?; private var s13: GCMouse?; private var s14: GCMouse?; private var s15: GCMouse?
    private(set) var count: Int = 0

    private func get(_ idx: Int) -> GCMouse? {
        switch idx {
        case 0: return s0;   case 1: return s1;   case 2: return s2;   case 3: return s3
        case 4: return s4;   case 5: return s5;   case 6: return s6;   case 7: return s7
        case 8: return s8;   case 9: return s9;   case 10: return s10; case 11: return s11
        case 12: return s12; case 13: return s13; case 14: return s14; case 15: return s15
        default: return nil
        }
    }

    private mutating func set(_ idx: Int, _ val: GCMouse?) {
        switch idx {
        case 0: s0 = val;   case 1: s1 = val;   case 2: s2 = val;   case 3: s3 = val
        case 4: s4 = val;   case 5: s5 = val;   case 6: s6 = val;   case 7: s7 = val
        case 8: s8 = val;   case 9: s9 = val;   case 10: s10 = val; case 11: s11 = val
        case 12: s12 = val; case 13: s13 = val; case 14: s14 = val; case 15: s15 = val
        default: break
        }
    }

    func contains(_ mouse: GCMouse) -> Bool {
        for i in 0..<count {
            if get(i) === mouse { return true }
        }
        return false
    }

    mutating func append(_ mouse: GCMouse) -> Bool {
        guard count < kRawMouseMaxDevices, !contains(mouse) else { return false }
        set(count, mouse)
        count += 1
        return true
    }

    mutating func remove(_ mouse: GCMouse) {
        for i in 0..<count {
            if get(i) === mouse {
                let last = count - 1
                set(i, get(last))
                set(last, nil)
                count = last
                return
            }
        }
    }

    mutating func drain(_ body: (GCMouse) -> Void) {
        for i in 0..<count {
            if let m = get(i) { body(m) }
            set(i, nil)
        }
        count = 0
    }
}

private final class RawMouseEngine: @unchecked Sendable {
    private let onDelta: bs_raw_mouse_delta_cb_t
    private let onOverlayHotkey: bs_raw_mouse_overlay_hotkey_cb_t?
    private let ctx: UnsafeMutableRawPointer?
    private let queue: DispatchQueue
    private let shared = BsLocked(initialState: RawMouseSharedState())

    // Queue-confined state (accessed strictly on `queue`)
    private var connectObs: NSObjectProtocol?
    private var disconnectObs: NSObjectProtocol?
    private var kbConnectObs: NSObjectProtocol?
    private var kbDisconnectObs: NSObjectProtocol?
    private var keyboard: GCKeyboard?
    private var devices = FixedMouseSlots()
    private var fracDx: Double = 0.0
    private var fracDy: Double = 0.0

    init(
        onDelta: bs_raw_mouse_delta_cb_t,
        onOverlayHotkey: bs_raw_mouse_overlay_hotkey_cb_t?,
        ctx: UnsafeMutableRawPointer?
    ) {
        self.onDelta = onDelta
        self.onOverlayHotkey = onOverlayHotkey
        self.ctx = ctx
        self.queue = DispatchQueue(label: "com.blacksmith.raw_mouse", qos: .userInteractive)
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
        fracDx += Double(dx)
        fracDy += Double(-dy)
        let ix = Int32(fracDx)
        let iy = Int32(fracDy)
        fracDx -= Double(ix)
        fracDy -= Double(iy)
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
    let engine = RawMouseEngine(
        onDelta: onDelta,
        onOverlayHotkey: deps.pointee.on_overlay_hotkey,
        ctx: deps.pointee.ctx
    )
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
