/*
 * Blacksmith/window/src/bs_window_gamepad.swift
 * Sealed Apple GameController.framework (GCController) + CoreHaptics hardware
 * gamepad capture running on a dedicated userInteractive serial DispatchQueue.
 *
 * Supports up to BS_GAMEPAD_MAX_PLAYERS (4) hot-pluggable extended gamepads
 * (DualSense, Xbox, Switch Pro, MFi) with canonical button/axis mapping and
 * optional CoreHaptics rumble. ZERO mutable globals (Gate A6a); ZERO raw libc
 * memory primitives (Gate A21).
 */
import BsWindowC
import CoreHaptics
import Dispatch
import Foundation
import GameController

private final class BsLocked: @unchecked Sendable {
    private var value: GamepadLockedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init?(initialState: GamepadLockedState) {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        value = initialState
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout GamepadLockedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
}

private let kGamepadMaxPlayers: Int = 4

private struct GamepadSnapshot {
    var playerIndex: UInt32 = 0
    var connected: Bool = false
    var buttons: UInt32 = 0
    var seq: UInt32 = 0
    var lx: Int16 = 0
    var ly: Int16 = 0
    var rx: Int16 = 0
    var ry: Int16 = 0
    var lt: UInt16 = 0
    var rt: UInt16 = 0
    var name: String = ""

    func write(into dst: UnsafeMutablePointer<bs_gamepad_state_t>) {
        bs_mem_zero(nil, dst, UInt64(MemoryLayout<bs_gamepad_state_t>.size))
        dst.pointee.player_index = playerIndex
        dst.pointee.connected = connected ? 1 : 0
        dst.pointee.buttons = buttons
        dst.pointee.seq = seq
        dst.pointee.lx = lx
        dst.pointee.ly = ly
        dst.pointee.rx = rx
        dst.pointee.ry = ry
        dst.pointee.lt = lt
        dst.pointee.rt = rt
        withUnsafeMutableBytes(of: &dst.pointee.name) { raw in
            let cap = raw.count - 1
            var i = 0
            for b in name.utf8 {
                if i >= cap { break }
                raw[i] = b
                i += 1
            }
            raw[i] = 0
        }
    }
}

private final class GamepadSlot {
    var ctrl: GCController?
    var hapticEngine: CHHapticEngine?
    var snapshot = GamepadSnapshot()

    init(index: UInt32) {
        snapshot.playerIndex = index
    }
}

private final class GamepadLockedState {
    var alive: Bool = true
    let s0 = GamepadSlot(index: 0)
    let s1 = GamepadSlot(index: 1)
    let s2 = GamepadSlot(index: 2)
    let s3 = GamepadSlot(index: 3)

    func slot(_ idx: Int) -> GamepadSlot {
        switch idx {
        case 0: return s0
        case 1: return s1
        case 2: return s2
        default: return s3
        }
    }
}

private func floatToS16(_ v: Float) -> Int16 {
    guard v.isFinite else { return 0 }
    let clamped = min(max(v, -1.0), 1.0)
    return Int16(clamped * 32767.0)
}

private func floatToU16(_ v: Float) -> UInt16 {
    guard v.isFinite else { return 0 }
    let clamped = min(max(v, 0.0), 1.0)
    return UInt16(clamped * 65535.0)
}

private func clampUnit(_ v: Float) -> Float {
    guard v.isFinite else { return 0.0 }
    return min(max(v, 0.0), 1.0)
}

private func readButtonMask(_ eg: GCExtendedGamepad) -> UInt32 {
    var btns: UInt32 = 0
    if eg.buttonA.isPressed                    { btns |= BS_GAMEPAD_BTN_A.rawValue }
    if eg.buttonB.isPressed                    { btns |= BS_GAMEPAD_BTN_B.rawValue }
    if eg.buttonX.isPressed                    { btns |= BS_GAMEPAD_BTN_X.rawValue }
    if eg.buttonY.isPressed                    { btns |= BS_GAMEPAD_BTN_Y.rawValue }
    if eg.dpad.up.isPressed                    { btns |= BS_GAMEPAD_BTN_DPAD_UP.rawValue }
    if eg.dpad.down.isPressed                  { btns |= BS_GAMEPAD_BTN_DPAD_DOWN.rawValue }
    if eg.dpad.left.isPressed                  { btns |= BS_GAMEPAD_BTN_DPAD_LEFT.rawValue }
    if eg.dpad.right.isPressed                 { btns |= BS_GAMEPAD_BTN_DPAD_RIGHT.rawValue }
    if eg.leftShoulder.isPressed               { btns |= BS_GAMEPAD_BTN_L1.rawValue }
    if eg.rightShoulder.isPressed              { btns |= BS_GAMEPAD_BTN_R1.rawValue }
    if eg.leftThumbstickButton?.isPressed == true  { btns |= BS_GAMEPAD_BTN_L3.rawValue }
    if eg.rightThumbstickButton?.isPressed == true { btns |= BS_GAMEPAD_BTN_R3.rawValue }
    if eg.buttonMenu.isPressed                 { btns |= BS_GAMEPAD_BTN_START.rawValue }
    if eg.buttonOptions?.isPressed == true     { btns |= BS_GAMEPAD_BTN_SELECT.rawValue }
    if eg.buttonHome?.isPressed == true        { btns |= BS_GAMEPAD_BTN_HOME.rawValue }
    return btns
}

private func captureSnapshot(_ ctrl: GCController, index: UInt32, nextSeq: UInt32) -> GamepadSnapshot {
    var snap = GamepadSnapshot()
    snap.playerIndex = index
    snap.connected = true
    snap.seq = nextSeq
    if let vn = ctrl.vendorName, !vn.isEmpty {
        snap.name = vn
    } else {
        snap.name = "Gamepad \(index + 1)"
    }
    if let eg = ctrl.extendedGamepad {
        snap.buttons = readButtonMask(eg)
        snap.lx = floatToS16(eg.leftThumbstick.xAxis.value)
        snap.ly = floatToS16(eg.leftThumbstick.yAxis.value)
        snap.rx = floatToS16(eg.rightThumbstick.xAxis.value)
        snap.ry = floatToS16(eg.rightThumbstick.yAxis.value)
        snap.lt = floatToU16(eg.leftTrigger.value)
        snap.rt = floatToU16(eg.rightTrigger.value)
    }
    return snap
}

private final class GamepadEngine: @unchecked Sendable {
    private let onEvent: bs_gamepad_event_cb_t?
    private let ctx: UnsafeMutableRawPointer?
    private let queue: DispatchQueue
    private let state: BsLocked
    private var connectObs: NSObjectProtocol?
    private var disconnectObs: NSObjectProtocol?

    init?(onEvent: bs_gamepad_event_cb_t?, ctx: UnsafeMutableRawPointer?) {
        guard let locked = BsLocked(initialState: GamepadLockedState()) else { return nil }
        self.onEvent = onEvent
        self.ctx = ctx
        self.queue = DispatchQueue(label: "com.blacksmith.gamepad", qos: .userInteractive)
        self.state = locked
    }

    func start() {
        autoreleasepool {
            let nc = NotificationCenter.default
            connectObs = nc.addObserver(forName: .GCControllerDidConnect, object: nil, queue: nil) { [weak self] note in
                guard let self, let ctrl = note.object as? GCController else { return }
                self.queue.async { [weak self] in
                    self?.attachController(ctrl)
                }
            }
            disconnectObs = nc.addObserver(forName: .GCControllerDidDisconnect, object: nil, queue: nil) { [weak self] note in
                guard let self, let ctrl = note.object as? GCController else { return }
                self.queue.async { [weak self] in
                    self?.detachController(ctrl)
                }
            }
            let existing = GCController.controllers()
            if !existing.isEmpty {
                queue.async { [weak self] in
                    guard let self else { return }
                    for ctrl in existing { self.attachController(ctrl) }
                }
            }
        }
    }

    func shutdown() {
        let tornDown: ([GCController], [CHHapticEngine]) = state.withLock { st in
            st.alive = false
            var ctrls: [GCController] = []
            var engines: [CHHapticEngine] = []
            for i in 0..<kGamepadMaxPlayers {
                let slot = st.slot(i)
                if let c = slot.ctrl { ctrls.append(c); slot.ctrl = nil }
                if let e = slot.hapticEngine { engines.append(e); slot.hapticEngine = nil }
            }
            return (ctrls, engines)
        }
        autoreleasepool {
            let nc = NotificationCenter.default
            if let obs = connectObs    { nc.removeObserver(obs); connectObs = nil }
            if let obs = disconnectObs { nc.removeObserver(obs); disconnectObs = nil }
            for c in tornDown.0 {
                c.extendedGamepad?.valueChangedHandler = nil
                c.handlerQueue = DispatchQueue.main
            }
            for e in tornDown.1 { e.stop(completionHandler: nil) }
        }
        queue.sync {}
    }

    func getState(playerIndex: UInt32, out: UnsafeMutablePointer<bs_gamepad_state_t>) -> Int32 {
        guard playerIndex < UInt32(kGamepadMaxPlayers) else { return BS_WINDOW_ERR_INVALID.rawValue }
        let snap = state.withLock { $0.slot(Int(playerIndex)).snapshot }
        snap.write(into: out)
        return BS_WINDOW_OK.rawValue
    }

    func setRumble(playerIndex: UInt32, lowFreq: Float, highFreq: Float, durationMs: UInt32) -> Int32 {
        guard playerIndex < UInt32(kGamepadMaxPlayers) else { return BS_WINDOW_ERR_INVALID.rawValue }
        let lo = clampUnit(lowFreq)
        let hi = clampUnit(highFreq)
        return autoreleasepool {
            let snap: (GCController, CHHapticEngine?)? = state.withLock { st in
                guard st.alive else { return nil }
                let slot = st.slot(Int(playerIndex))
                guard let ctrl = slot.ctrl else { return nil }
                return (ctrl, slot.hapticEngine)
            }
            guard let (ctrl, existing) = snap else { return BS_WINDOW_ERR_INVALID.rawValue }
            let eng: CHHapticEngine?
            if let existing {
                eng = existing
            } else if let created = ctrl.haptics?.createEngine(withLocality: .default) {
                let installed: CHHapticEngine? = state.withLock { st in
                    let slot = st.slot(Int(playerIndex))
                    guard st.alive, slot.ctrl === ctrl else { return nil }
                    if let winner = slot.hapticEngine { return winner }
                    slot.hapticEngine = created
                    return created
                }
                if installed !== created { created.stop(completionHandler: nil) }
                eng = installed
            } else {
                eng = nil
            }
            guard let eng else { return BS_WINDOW_ERR_INVALID.rawValue }
            let intensity = max(lo, hi)
            if intensity <= 0.001 || durationMs == 0 {
                eng.stop(completionHandler: nil)
                return BS_WINDOW_OK.rawValue
            }
            let sharpness: Float = (lo + hi > 0.001) ? (hi / (lo + hi)) : 0.5
            return playHapticPulse(eng, intensity: intensity, sharpness: sharpness, durationSec: Double(durationMs) * 0.001)
        }
    }

    private func playHapticPulse(_ eng: CHHapticEngine, intensity: Float, sharpness: Float, durationSec: Double) -> Int32 {
        do {
            try eng.start()
            let pInt = CHHapticEventParameter(parameterID: .hapticIntensity, value: intensity)
            let pShp = CHHapticEventParameter(parameterID: .hapticSharpness, value: sharpness)
            let ev = CHHapticEvent(
                eventType: .hapticContinuous,
                parameters: [pInt, pShp],
                relativeTime: 0.0,
                duration: durationSec
            )
            let pat = try CHHapticPattern(events: [ev], parameters: [])
            let player = try eng.makePlayer(with: pat)
            try player.start(atTime: CHHapticTimeImmediate)
            return BS_WINDOW_OK.rawValue
        } catch {
            return BS_WINDOW_ERR_INVALID.rawValue
        }
    }

    private func dispatchCallback(eventType: UInt32, playerIndex: UInt32, snap: GamepadSnapshot) {
        guard let cb = onEvent else { return }
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_gamepad_event_t>.size)) else { return }
        defer { bs_mem_host_free(nil, raw) }
        let ev = raw.assumingMemoryBound(to: bs_gamepad_event_t.self)
        ev.pointee.event_type = eventType
        ev.pointee.player_index = playerIndex
        withUnsafeMutablePointer(to: &ev.pointee.state) { statePtr in
            snap.write(into: statePtr)
        }
        _ = cb(ctx, ev)
    }

    private func emitStateChange(index: Int, ctrl: GCController) {
        let snap: GamepadSnapshot? = state.withLock { st in
            let slot = st.slot(index)
            guard st.alive, slot.ctrl === ctrl else { return nil }
            let nextSeq = slot.snapshot.seq &+ 1
            let captured = captureSnapshot(ctrl, index: UInt32(index), nextSeq: nextSeq)
            slot.snapshot = captured
            return captured
        }
        if let snap {
            dispatchCallback(eventType: BS_GAMEPAD_EVENT_STATE.rawValue, playerIndex: UInt32(index), snap: snap)
        }
    }

    private func attachController(_ ctrl: GCController) {
        guard let eg = ctrl.extendedGamepad else { return }
        let attached: (Int, GamepadSnapshot)? = state.withLock { st in
            guard st.alive else { return nil }
            var freeIdx: Int?
            for i in 0..<kGamepadMaxPlayers {
                let s = st.slot(i)
                if s.ctrl === ctrl { return nil }
                if freeIdx == nil && s.ctrl == nil { freeIdx = i }
            }
            guard let idx = freeIdx else { return nil }
            let slot = st.slot(idx)
            slot.ctrl = ctrl
            ctrl.playerIndex = GCControllerPlayerIndex(rawValue: idx) ?? .indexUnset
            ctrl.handlerQueue = queue
            let nextSeq = slot.snapshot.seq &+ 1
            let snap = captureSnapshot(ctrl, index: UInt32(idx), nextSeq: nextSeq)
            slot.snapshot = snap
            eg.valueChangedHandler = { [weak self, weak ctrl] _, _ in
                guard let self, let ctrl else { return }
                self.emitStateChange(index: idx, ctrl: ctrl)
            }
            return (idx, snap)
        }
        if let (slot, snap) = attached {
            dispatchCallback(eventType: BS_GAMEPAD_EVENT_CONNECTED.rawValue, playerIndex: UInt32(slot), snap: snap)
        }
    }

    private func detachController(_ ctrl: GCController) {
        let detached: (Int, GamepadSnapshot, Bool, CHHapticEngine?)? = state.withLock { st in
            for i in 0..<kGamepadMaxPlayers {
                let slot = st.slot(i)
                guard slot.ctrl === ctrl else { continue }
                let eng = slot.hapticEngine
                slot.hapticEngine = nil
                slot.ctrl = nil
                let nextSeq = slot.snapshot.seq &+ 1
                var cleared = GamepadSnapshot()
                cleared.playerIndex = UInt32(i)
                cleared.seq = nextSeq
                slot.snapshot = cleared
                return (i, cleared, st.alive, eng)
            }
            return nil
        }
        guard let (slot, snap, alive, eng) = detached else { return }
        ctrl.extendedGamepad?.valueChangedHandler = nil
        ctrl.handlerQueue = DispatchQueue.main
        eng?.stop(completionHandler: nil)
        if alive {
            dispatchCallback(eventType: BS_GAMEPAD_EVENT_DISCONNECTED.rawValue, playerIndex: UInt32(slot), snap: snap)
        }
    }
}

@_cdecl("bs_gamepad_create")
public func bs_gamepad_create(_ deps: UnsafePointer<bs_gamepad_deps_t>?) -> OpaquePointer? {
    guard let engine = GamepadEngine(
        onEvent: deps?.pointee.on_event,
        ctx: deps?.pointee.ctx
    ) else { return nil }
    engine.start()
    return OpaquePointer(Unmanaged.passRetained(engine).toOpaque())
}

@_cdecl("bs_gamepad_destroy")
public func bs_gamepad_destroy(_ gp: OpaquePointer?) {
    guard let gp else { return }
    let engine = Unmanaged<GamepadEngine>.fromOpaque(UnsafeMutableRawPointer(gp)).takeRetainedValue()
    engine.shutdown()
}

@_cdecl("bs_gamepad_get_state")
public func bs_gamepad_get_state(
    _ gp: OpaquePointer?,
    _ playerIndex: UInt32,
    _ outState: UnsafeMutablePointer<bs_gamepad_state_t>?
) -> Int32 {
    guard let outState else { return BS_WINDOW_ERR_INVALID.rawValue }
    bs_mem_zero(nil, outState, UInt64(MemoryLayout<bs_gamepad_state_t>.size))
    guard let gp else { return BS_WINDOW_ERR_INVALID.rawValue }
    let engine = Unmanaged<GamepadEngine>.fromOpaque(UnsafeMutableRawPointer(gp)).takeUnretainedValue()
    return engine.getState(playerIndex: playerIndex, out: outState)
}

@_cdecl("bs_gamepad_set_rumble")
public func bs_gamepad_set_rumble(
    _ gp: OpaquePointer?,
    _ playerIndex: UInt32,
    _ lowFreq: Float,
    _ highFreq: Float,
    _ durationMs: UInt32
) -> Int32 {
    guard let gp else { return BS_WINDOW_ERR_INVALID.rawValue }
    let engine = Unmanaged<GamepadEngine>.fromOpaque(UnsafeMutableRawPointer(gp)).takeUnretainedValue()
    return engine.setRumble(playerIndex: playerIndex, lowFreq: lowFreq, highFreq: highFreq, durationMs: durationMs)
}
