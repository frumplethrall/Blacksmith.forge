/*
 * Blacksmith/window/src/bs_window.swift
 * Standalone Thread-0 AppKit / NSWindow / CAMetalLayer shell.
 *
 * Links ONLY AppKit + QuartzCore + CoreFoundation + CoreGraphics — ZERO <Metal/Metal.h>,
 * ZERO Forge/Vulkan/D3D/Wine/ring headers, ZERO mutable globals (Gate A6a),
 * ZERO raw libc memory primitives (Gate A21).
 * Honors macOS windowing first: never changes physical display resolution or refresh mode.
 */
import AppKit
import BsWindowC
import CoreFoundation
import CoreGraphics
import Foundation
import QuartzCore

private final class BsLocked: @unchecked Sendable {
    private var value: WindowLockedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init?(initialState: WindowLockedState) {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        value = initialState
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout WindowLockedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
}

private let kCursorMaxPixels: Int = Int(BS_CURSOR_MAX_DIM * BS_CURSOR_MAX_DIM)
private let kCursorRgbaCapBytes: UInt64 = UInt64(kCursorMaxPixels * 4)

private func cStringFrom(_ ptr: UnsafePointer<CChar>?, fallback: String) -> String {
    guard let ptr, ptr[0] != 0 else { return fallback }
    return String(cString: ptr)
}

private func writeLine(_ fp: OpaquePointer, _ text: String) {
    text.withCString { cstr in
        _ = bs_os_file_puts(fp, cstr)
    }
}

private func clampInt32(_ v: Double) -> Int32 {
    guard v.isFinite else { return 0 }
    return Int32(min(max(v, Double(Int32.min)), Double(Int32.max)))
}

private func formatF1(_ v: Double) -> String {
    let clamped = v.isFinite ? min(max(v, -1e11), 1e11) : 0.0
    let tenths = Int64((clamped * 10.0).rounded())
    let sign = tenths < 0 ? "-" : ""
    let mag = tenths < 0 ? -tenths : tenths
    return "\(sign)\(mag / 10).\(mag % 10)"
}

private func formatF2(_ v: Double) -> String {
    let clamped = v.isFinite ? min(max(v, -1e10), 1e10) : 0.0
    let hundredths = Int64((clamped * 100.0).rounded())
    let sign = hundredths < 0 ? "-" : ""
    let mag = hundredths < 0 ? -hundredths : hundredths
    let frac = mag % 100
    return "\(sign)\(mag / 100).\(frac < 10 ? "0" : "")\(frac)"
}

// ============================================================================
// Optional BS_CAPTURE_DIR Host-Side Input Latency Telemetry
// ============================================================================

private final class InputTelemetryLogger {
    private var fp: OpaquePointer?
    private var startNs: UInt64 = 0
    private var logLines: UInt32 = 0
    private var lagCount: UInt64 = 0, lagSumUs: UInt64 = 0, lagMaxUs: UInt64 = 0
    private var lagBkt0: UInt64 = 0, lagBkt1: UInt64 = 0, lagBkt2: UInt64 = 0, lagBkt3: UInt64 = 0
    private var cntKeyDown: UInt64 = 0, cntKeyRep: UInt64 = 0, cntKeyRepDrop: UInt64 = 0, cntKeyUp: UInt64 = 0
    private var cntMouseAbs: UInt64 = 0, cntMouseRel: UInt64 = 0, cntMoveRel: UInt64 = 0, cntDragRel: UInt64 = 0
    private var cntMoveZero: UInt64 = 0, cntDragZero: UInt64 = 0
    private var moveLagSumUs: UInt64 = 0, moveLagMaxUs: UInt64 = 0, moveAbsDelta: UInt64 = 0
    private var dragLagSumUs: UInt64 = 0, dragLagMaxUs: UInt64 = 0, dragAbsDelta: UInt64 = 0
    private var cntBtnDown: UInt64 = 0, cntBtnUp: UInt64 = 0, cntWheel: UInt64 = 0
    private var cntFocus: UInt64 = 0, cntPushDrop: UInt64 = 0

    var isActive: Bool { fp != nil }

    init() {
        guard let envDir = bs_os_getenv("BS_CAPTURE_DIR"), envDir[0] != 0 else { return }
        let path = String(cString: envDir) + "/input_host.txt"
        fp = path.withCString { bs_os_file_open($0, BS_OS_FILE_WRITE_TRUNC) }
        startNs = bs_os_uptime_ns()
        if let f = fp {
            writeLine(f, "=== BLACKSMITH HOST INPUT TELEMETRY ===\n")
            bs_os_file_flush(f)
        }
    }

    func writeTag(_ tag: String, body: String) {
        guard let f = fp, logLines < 450 else { return }
        let nowNs = bs_os_uptime_ns()
        let tMs = Double(nowNs &- startNs) / 1e6
        writeLine(f, "\(tag) t=\(formatF2(tMs))ms \(body)\n")
        logLines += 1
        bs_os_file_flush(f)
    }

    func noteFocus(gained: UInt32, ptW: UInt32, ptH: UInt32, captured: Bool, relative: Bool) {
        guard isActive else { return }
        cntFocus += 1
        writeTag("FOCUS", body: "gained=\(gained) pt=\(ptW)x\(ptH) cap=\(captured ? 1 : 0) rel=\(relative ? 1 : 0)")
    }

    func noteKeyRepeatDrop() { if isActive { cntKeyRepDrop += 1 } }
    func noteKeyDown(isRepeat: Bool) { if isActive { if isRepeat { cntKeyRep += 1 } else { cntKeyDown += 1 } } }
    func noteKeyUp() { if isActive { cntKeyUp += 1 } }
    func noteMouseAbs() { if isActive { cntMouseAbs += 1 } }
    func noteBtn(down: Bool) { if isActive { if down { cntBtnDown += 1 } else { cntBtnUp += 1 } } }
    func noteWheel() { if isActive { cntWheel += 1 } }
    func noteRelZero(isDrag: Bool) { if isActive { if isDrag { cntDragZero += 1 } else { cntMoveZero += 1 } } }

    func recordRelMotion(event: NSEvent, code: UInt32, dx: Int32, dy: Int32, isDrag: Bool, relative: Bool, rc: Int32) {
        guard isActive else { return }
        cntMouseRel += 1
        let ad = UInt64(dx < 0 ? -Int64(dx) : Int64(dx)) + UInt64(dy < 0 ? -Int64(dy) : Int64(dy))
        let lagUs = recordEventLag(event: event, type: 6, code: code, x: dx, y: dy, relative: relative, rc: rc)
        if isDrag {
            cntDragRel += 1
            dragAbsDelta += ad
            dragLagSumUs += lagUs
            if lagUs > dragLagMaxUs { dragLagMaxUs = lagUs }
        } else {
            cntMoveRel += 1
            moveAbsDelta += ad
            moveLagSumUs += lagUs
            if lagUs > moveLagMaxUs { moveLagMaxUs = lagUs }
        }
    }

    @discardableResult
    func recordEventLag(event: NSEvent?, type: UInt32, code: UInt32, x: Int32, y: Int32, relative: Bool, rc: Int32) -> UInt64 {
        guard let f = fp else { return 0 }
        let nowNs = bs_os_uptime_ns()
        var lagUs: UInt64 = 0
        if let ev = event, ev.timestamp > 0.0 {
            let evNs = UInt64(ev.timestamp * 1e9)
            if nowNs > evNs { lagUs = (nowNs - evNs) / 1000 }
            lagCount += 1
            lagSumUs += lagUs
            if lagUs > lagMaxUs { lagMaxUs = lagUs }
            if lagUs < 1000       { lagBkt0 += 1 }
            else if lagUs < 4000  { lagBkt1 += 1 }
            else if lagUs < 16000 { lagBkt2 += 1 }
            else                  { lagBkt3 += 1 }
        }
        if rc != BS_WINDOW_OK.rawValue { cntPushDrop += 1 }
        let discrete = (type == 1 || type == 2 || type == 4 || type == 5 || type == 7)
        if logLines < 450 && (discrete || lagUs >= 8000 || rc != BS_WINDOW_OK.rawValue) {
            let tMs = Double(nowNs &- startNs) / 1e6
            let hexCode = String(code, radix: 16)
            writeLine(f, "EV t=\(formatF2(tMs))ms lag=\(lagUs)us type=\(type) code=0x\(hexCode) xy=(\(x),\(y)) rel=\(relative ? 1 : 0) rc=\(rc)\n")
            logLines += 1
            if (logLines & 31) == 0 { bs_os_file_flush(f) }
        }
        let tot = cntKeyDown + cntKeyUp + cntMouseAbs + cntMouseRel + cntBtnDown + cntBtnUp
        if tot > 0 && (tot % 1000) == 0 {
            dumpSummary("periodic")
        }
        return lagUs
    }

    func dumpSummary(_ tag: String) {
        guard let f = fp else { return }
        let meanUs = lagCount > 0 ? (Double(lagSumUs) / Double(lagCount)) : 0.0
        let mvLag = cntMoveRel > 0 ? (Double(moveLagSumUs) / Double(cntMoveRel)) : 0.0
        let dgLag = cntDragRel > 0 ? (Double(dragLagSumUs) / Double(cntDragRel)) : 0.0
        let line = "SUMMARY(\(tag)): kd=\(cntKeyDown) kd_rep=\(cntKeyRep) kd_rep_drop=\(cntKeyRepDrop) ku=\(cntKeyUp) " +
            "m_abs=\(cntMouseAbs) m_rel=\(cntMouseRel) bd=\(cntBtnDown) bu=\(cntBtnUp) wh=\(cntWheel) " +
            "foc=\(cntFocus) push_drop=\(cntPushDrop) | " +
            "appkit_lag_us(n=\(lagCount) mean=\(formatF1(meanUs)) max=\(lagMaxUs) " +
            "bkt[<1m=\(lagBkt0) 1-4m=\(lagBkt1) 4-16m=\(lagBkt2) >16m=\(lagBkt3)]) | " +
            "move(n=\(cntMoveRel) z=\(cntMoveZero) d=\(moveAbsDelta) lag=\(formatF1(mvLag))/\(moveLagMaxUs)us) " +
            "drag(n=\(cntDragRel) z=\(cntDragZero) d=\(dragAbsDelta) lag=\(formatF1(dgLag))/\(dragLagMaxUs)us)\n"
        writeLine(f, line)
        bs_os_file_flush(f)
    }

    func close() {
        guard let f = fp else { return }
        dumpSummary("exit")
        _ = bs_os_file_close(f)
        fp = nil
    }
}

// ============================================================================
// Locked Cross-Thread Window State (Bellows host memory for 64 KiB cursor buffer)
// ============================================================================

private struct CursorDebugFields: Sendable {
    var mode: UInt32 = BS_CURSOR_MODE_SYSTEM.rawValue
    var w: UInt32 = 0, h: UInt32 = 0, hx: UInt32 = 0, hy: UInt32 = 0
    var cap: UInt32 = 0, hid: UInt32 = 0, nza: UInt32 = 0, clip: UInt32 = 0, warps: UInt32 = 0
}

private final class WindowLockedState {
    var alive: Bool = true
    var hasWindow: Bool = false
    var appLoopPending: Bool = false
    var btnMask: UInt32 = 0
    var presentedFlips: UInt64 = 0
    var firstFrameRaised: Bool = false
    var displayStatePath: String = "", gpuLabel: String = ""
    var onHotkey: bs_window_hotkey_cb_t?, hotkeyCtx: UnsafeMutableRawPointer?, hotkeys = bs_window_hotkey_table_t()
    var onPatronHotkey: bs_window_patron_hotkey_cb_t?, patronHotkeyCtx: UnsafeMutableRawPointer?, patronHotkeys: UnsafeMutablePointer<bs_window_patron_hotkey_table_t>?

    // Cursor / clip / relative-hint mailbox (written by worker, applied on Thread 0)
    var cursorPendingSeq: UInt32 = 0, cursorAppliedSeq: UInt32 = 0
    var cursorPendingMode: UInt32 = BS_CURSOR_MODE_SYSTEM.rawValue
    var cursorPendingW: UInt32 = 0, cursorPendingH: UInt32 = 0
    var cursorPendingHx: UInt32 = 0, cursorPendingHy: UInt32 = 0
    var cursorPendingRgba: UnsafeMutableRawPointer?

    var clipPendingMode: UInt32 = BS_CURSOR_CLIP_NONE.rawValue
    var clipPendingSeq: UInt32 = 0, clipAppliedSeq: UInt32 = 0
    var relHintPending: Int32 = -1, relHintSeq: UInt32 = 0, relHintAppliedSeq: UInt32 = 0
    var dbg = CursorDebugFields()

    init() { cursorPendingRgba = bs_mem_host_calloc(nil, 1, kCursorRgbaCapBytes); bs_win_hotkeys_init_defaults(&hotkeys); patronHotkeys = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_window_patron_hotkey_table_t>.size))?.assumingMemoryBound(to: bs_window_patron_hotkey_table_t.self); bs_win_patron_hotkeys_init(patronHotkeys) }
    deinit {
        if let p = cursorPendingRgba { bs_mem_host_free(nil, p); cursorPendingRgba = nil }
        if let p = patronHotkeys { bs_mem_host_free(nil, p); patronHotkeys = nil }
    }
}

private func applyWindowMouseConfinement(_ window: NSWindow, rect: NSRect) {
    let sel = NSSelectorFromString("setMouseConfinementRect:")
    guard window.responds(to: sel), let imp = window.method(for: sel) else { return }
    typealias SetConfFn = @convention(c) (AnyObject, Selector, NSRect) -> Void
    let fn = unsafeBitCast(imp, to: SetConfFn.self)
    fn(window, sel, rect)
}

private func makeInvisibleCursor() -> NSCursor? {
    guard let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: 1,
        pixelsHigh: 1,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .calibratedRGB,
        bytesPerRow: 4,
        bitsPerPixel: 32
    ), let dst = rep.bitmapData else {
        return nil
    }
    bs_mem_zero(nil, dst, 4)
    let img = NSImage(size: NSSize(width: 1.0, height: 1.0))
    img.addRepresentation(rep)
    return NSCursor(image: img, hotSpot: .zero)
}

// ============================================================================
// BSMetalHostView — Thread-0 AppKit View, Aspect Layout, Cursor & Input
// ============================================================================

private final class BSMetalHostView: NSView {
    weak var owner: WindowBox?
    var metalSublayer: CAMetalLayer?
    var baseTitle: String = "Blacksmith \(BS_VER_STRING)"

    private var gameFocused = false, mouseCaptured = false, swallowLeftUp = false
    private var btnMask: UInt32 = 0
    private var fracDX: Double = 0.0, fracDY: Double = 0.0
    private var lastModFlags: NSEvent.ModifierFlags = []
    private var heldKeysLo: UInt64 = 0, heldKeysHi: UInt64 = 0

    private var invisibleCursor: NSCursor?, gameCursor: NSCursor?
    private var cursorCache: OpaquePointer?, cursorApplyBuf: UnsafeMutableRawPointer?
    private var hasGameCursor = false, gameCursorHidden = false, manualCursorMode = false
    private var manuallyReleasedFocus = false, wasFocusedBeforeResign = false
    private var wasFocusedBeforeOverlay = false, directOverlayInteractive = false, managedOverlayInteractive = false
    private var overlayToggledByRawKb = false, cgMouseDisassociated = false, osCursorHidden = false
    private var hasLastAbsPos = false
    private var lastAbsX: Int32 = 0, lastAbsY: Int32 = 0, lastAbsBtnMask: UInt32 = 0

    private var effCursorMode: UInt32 = BS_CURSOR_MODE_SYSTEM.rawValue
    private var effCursorW: UInt32 = 0, effCursorH: UInt32 = 0
    private var effCursorHotX: UInt32 = 0, effCursorHotY: UInt32 = 0, effCursorNza: UInt32 = 0
    private var cursorClipMode: UInt32 = BS_CURSOR_CLIP_NONE.rawValue
    private var sdlRelativeHint: Int32 = -1, cursorWarpedCenter: UInt32 = 0

    private var lastLayoutBoundsW: CGFloat = 0.0, lastLayoutBoundsH: CGFloat = 0.0
    private var lastLayoutDrawW: CGFloat = 0.0, lastLayoutDrawH: CGFloat = 0.0
    private let telemetry = InputTelemetryLogger()

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        cursorCache = bs_win_cursor_cache_create()
        cursorApplyBuf = bs_mem_host_alloc(nil, kCursorRgbaCapBytes, 16)
        invisibleCursor = makeInvisibleCursor()
        layerContentsPlacement = .scaleProportionallyToFit
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { nil }

    deinit {
        if let cache = cursorCache {
            bs_win_cursor_cache_destroy(cache)
            cursorCache = nil
        }
        if let buf = cursorApplyBuf {
            bs_mem_host_free(nil, buf)
            cursorApplyBuf = nil
        }
    }

    override func makeBackingLayer() -> CALayer {
        let root = CALayer()
        root.backgroundColor = CGColor.black
        root.masksToBounds = true

        let ml = CAMetalLayer()
        let winScale = window?.backingScaleFactor ?? 0.0
        let sc = winScale > 0.0 ? winScale : (NSScreen.main?.backingScaleFactor ?? 1.0)
        ml.contentsScale = sc > 0.0 ? sc : 1.0
        ml.contentsGravity = .resizeAspect
        ml.backgroundColor = CGColor.black
        ml.frame = bounds
        root.addSublayer(ml)
        metalSublayer = ml
        lastLayoutBoundsW = 0.0
        lastLayoutBoundsH = 0.0
        lastLayoutDrawW = 0.0
        lastLayoutDrawH = 0.0
        return root
    }

    func updateMetalLayerFrame() {
        guard let ml = metalSublayer else { return }
        let bsz = bounds.size
        guard bsz.width > 0.0 && bsz.height > 0.0 else { return }

        var dsz = ml.drawableSize
        var ioW: UInt32 = 0
        var ioH: UInt32 = 0
        if let ovl = owner?.overlayHost, bs_win_ovl_has_game_iosurface(ovl, &ioW, &ioH) != 0 {
            dsz = CGSize(width: CGFloat(ioW), height: CGFloat(ioH))
        }
        let ww = Double(bsz.width)
        let wh = Double(bsz.height)
        let bw = dsz.width > 0.0 ? Double(dsz.width) : ww
        let bh = dsz.height > 0.0 ? Double(dsz.height) : wh
        if bsz.width == lastLayoutBoundsW && bsz.height == lastLayoutBoundsH &&
           CGFloat(bw) == lastLayoutDrawW && CGFloat(bh) == lastLayoutDrawH {
            return
        }
        lastLayoutBoundsW = bsz.width
        lastLayoutBoundsH = bsz.height
        lastLayoutDrawW = CGFloat(bw)
        lastLayoutDrawH = CGFloat(bh)

        var picW = ww
        var picH = wh
        var picX = 0.0
        var picY = 0.0
        if ww * bh > wh * bw {
            picW = wh * (bw / bh)
            picX = (ww - picW) * 0.5
        } else if wh * bw > ww * bh {
            picH = ww * (bh / bw)
            picY = (wh - picH) * 0.5
        }
        let picRect = CGRect(x: CGFloat(picX), y: CGFloat(picY), width: CGFloat(picW), height: CGFloat(picH))
        let winScale = window?.backingScaleFactor ?? 0.0
        let sc = winScale > 0.0 ? winScale : ml.contentsScale
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        ml.frame = picRect
        if sc > 0.0 { ml.contentsScale = sc }
        CATransaction.commit()
        if let ovl = owner?.overlayHost {
            bs_win_ovl_update_layout(ovl, picRect, bsz, sc)
        }
    }

    override func layout() {
        super.layout()
        updateMetalLayerFrame()
    }

    override var wantsUpdateLayer: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        for ta in trackingAreas {
            removeTrackingArea(ta)
        }
        let opts: NSTrackingArea.Options = [.cursorUpdate, .activeInKeyWindow, .inVisibleRect]
        addTrackingArea(NSTrackingArea(rect: bounds, options: opts, owner: self, userInfo: nil))
    }

    override func resetCursorRects() {
        if gameFocused && isMouseRelativeActive() {
            if let inv = invisibleCursor { addCursorRect(bounds, cursor: inv) }
        } else if gameFocused && !mouseCaptured && !managedOverlayInteractive && hasGameCursor, let cur = gameCursor {
            addCursorRect(bounds, cursor: cur)
        }
    }

    override func cursorUpdate(with event: NSEvent) {
        if gameFocused && isMouseRelativeActive(), let inv = invisibleCursor {
            inv.set()
        } else if gameFocused && !mouseCaptured && !managedOverlayInteractive && hasGameCursor, let cur = gameCursor {
            cur.set()
        } else {
            super.cursorUpdate(with: event)
        }
    }

    func applyGameCursorNow() {
        guard let w = window else { return }
        w.invalidateCursorRects(for: self)
        if isMouseRelativeActive() {
            invisibleCursor?.set()
            return
        }
        if w.isKeyWindow {
            let loc = convert(w.mouseLocationOutsideOfEventStream, from: nil)
            if bounds.contains(loc) {
                if gameFocused && !managedOverlayInteractive && hasGameCursor, let cur = gameCursor {
                    cur.set()
                } else {
                    NSCursor.arrow.set()
                }
            }
        }
    }

    private func applyCursorMode(
        vis: UInt32,
        w: UInt32,
        h: UInt32,
        hx: UInt32,
        hy: UInt32,
        rgba: UnsafePointer<UInt8>?,
        rgbaBytes: Int,
        seq: UInt32
    ) {
        let prevHidden = gameCursorHidden
        let hadCursor = hasGameCursor
        let prevCursor = gameCursor
        let prevMode = effCursorMode

        var effMode = BS_CURSOR_MODE_SYSTEM.rawValue
        var nzaCount: UInt32 = 0
        var effW: UInt32 = 0
        var effH: UInt32 = 0
        var effHx: UInt32 = 0
        var effHy: UInt32 = 0

        hasGameCursor = true
        if vis == BS_CURSOR_MODE_HIDDEN.rawValue {
            effMode = BS_CURSOR_MODE_HIDDEN.rawValue
            gameCursorHidden = true
            gameCursor = invisibleCursor ?? NSCursor.arrow
        } else if vis == BS_CURSOR_MODE_CUSTOM.rawValue {
            if let cached = bs_win_cursor_cache_acquire(cursorCache, w, h, hx, hy, rgba, rgbaBytes, &nzaCount) {
                effHx = hx < w ? hx : (w - 1)
                effHy = hy < h ? hy : (h - 1)
                effW = w
                effH = h
                effMode = BS_CURSOR_MODE_CUSTOM.rawValue
                gameCursorHidden = false
                gameCursor = cached
            } else {
                effMode = BS_CURSOR_MODE_SYSTEM.rawValue
                gameCursorHidden = false
                gameCursor = NSCursor.arrow
                nzaCount = 0
            }
        } else {
            effMode = BS_CURSOR_MODE_SYSTEM.rawValue
            gameCursorHidden = false
            gameCursor = NSCursor.arrow
        }

        let unchanged = hadCursor && prevCursor === gameCursor && prevMode == effMode &&
            prevHidden == gameCursorHidden && effCursorW == effW && effCursorH == effH &&
            effCursorHotX == effHx && effCursorHotY == effHy && effCursorNza == nzaCount

        effCursorMode = effMode
        effCursorW = effW
        effCursorH = effH
        effCursorHotX = effHx
        effCursorHotY = effHy
        effCursorNza = nzaCount
        if gameFocused && !manualCursorMode && prevHidden != gameCursorHidden {
            mouseCaptured = wantsAutoRelativeCapture()
        }
        if !unchanged {
            syncCursorPresentationAndDebug()
        }
        if telemetry.isActive {
            let mf = metalSublayer?.frame ?? .zero
            let ds = metalSublayer?.drawableSize ?? .zero
            let body = "seq=\(seq) vis=\(vis) eff=\(effMode) sz=\(effW)x\(effH) hot=(\(effHx),\(effHy)) nza=\(nzaCount) " +
                "draw=\(Int(ds.width))x\(Int(ds.height)) pic=(\(formatF1(Double(mf.origin.x))),\(formatF1(Double(mf.origin.y)))," +
                "\(formatF1(Double(mf.size.width))),\(formatF1(Double(mf.size.height)))) " +
                "foc=\(gameFocused ? 1 : 0) cap=\(mouseCaptured ? 1 : 0) rel=\(isMouseRelativeActive() ? 1 : 0) manual=\(manualCursorMode ? 1 : 0)"
            telemetry.writeTag("CURSOR", body: body)
        }
    }

    func syncGameCursorFromInproc() {
        guard let owner, let applyBuf = cursorApplyBuf else { return }
        let snap: (UInt32, UInt32, UInt32, UInt32, UInt32, UInt32, Int)? = owner.state.withLock { st in
            guard st.cursorPendingSeq != st.cursorAppliedSeq else { return nil }
            let seq = st.cursorPendingSeq
            let mode = st.cursorPendingMode
            let w = st.cursorPendingW
            let h = st.cursorPendingH
            let hx = st.cursorPendingHx
            let hy = st.cursorPendingHy
            var copyBytes = 0
            if mode == BS_CURSOR_MODE_CUSTOM.rawValue && w > 0 && h > 0 &&
               w <= BS_CURSOR_MAX_DIM && h <= BS_CURSOR_MAX_DIM,
               let src = st.cursorPendingRgba {
                copyBytes = Int(w) * Int(h) * 4
                bs_mem_copy(nil, applyBuf, kCursorRgbaCapBytes, src, UInt64(copyBytes))
            }
            st.cursorAppliedSeq = seq
            return (seq, mode, w, h, hx, hy, copyBytes)
        }
        guard let (seq, mode, w, h, hx, hy, copyBytes) = snap else { return }
        let rgbaPtr: UnsafePointer<UInt8>? = copyBytes > 0
            ? UnsafeRawPointer(applyBuf).assumingMemoryBound(to: UInt8.self)
            : nil
        applyCursorMode(vis: mode, w: w, h: h, hx: hx, hy: hy, rgba: rgbaPtr, rgbaBytes: copyBytes, seq: seq)
    }

    func syncCursorHintsFromInproc() {
        guard let owner else { return }
        let curClip = cursorClipMode
        let curRel = sdlRelativeHint
        let updated: (UInt32, Int32)? = owner.state.withLock { st in
            var changed = false
            var newClip = curClip
            var newRel = curRel
            if st.clipPendingSeq != st.clipAppliedSeq {
                newClip = st.clipPendingMode
                st.clipAppliedSeq = st.clipPendingSeq
                changed = true
            }
            if st.relHintSeq != st.relHintAppliedSeq {
                newRel = st.relHintPending
                st.relHintAppliedSeq = st.relHintSeq
                changed = true
            }
            return changed ? (newClip, newRel) : nil
        }
        guard let (newClip, newRel) = updated else { return }
        cursorClipMode = newClip
        sdlRelativeHint = newRel
        if gameFocused && !manualCursorMode {
            mouseCaptured = wantsAutoRelativeCapture()
        }
        syncCursorPresentationAndDebug()
    }

    private func warpCursorToWindowCenter() {
        guard let w = window else { return }
        let content = w.contentLayoutRect
        guard content.size.width > 1.0 && content.size.height > 1.0 else { return }
        let winCenter = NSPoint(x: content.midX, y: content.midY)
        let scrRect = w.convertToScreen(NSRect(x: winCenter.x, y: winCenter.y, width: 1.0, height: 1.0))
        let screens = NSScreen.screens
        let primaryH: CGFloat = screens.first?.frame.size.height ?? (NSScreen.main?.frame.size.height ?? 0.0)
        guard primaryH > 0.0 else { return }
        let cgCenter = CGPoint(x: floor(scrRect.origin.x), y: floor(primaryH - scrRect.origin.y))
        CGWarpMouseCursorPosition(cgCenter)
        cursorWarpedCenter &+= 1
    }

    func recenterLockedCursorIfNeeded() {
        if let w = window, w.isKeyWindow && isMouseRelativeActive() {
            warpCursorToWindowCenter()
            CGAssociateMouseAndMouseCursorPosition(0)
            cgMouseDisassociated = true
            fracDX = 0.0; fracDY = 0.0
            let warps = cursorWarpedCenter
            owner?.state.withLock { $0.dbg.warps = warps }
        }
        applyWindowConfinement()
    }

    func wantsAutoRelativeCapture() -> Bool {
        gameCursorHidden || cursorClipMode == BS_CURSOR_CLIP_LOCK.rawValue || sdlRelativeHint > 0
    }

    func isMouseRelativeActive() -> Bool {
        if managedOverlayInteractive { return false }
        return manualCursorMode ? mouseCaptured : (mouseCaptured || (gameFocused && wantsAutoRelativeCapture()))
    }

    func syncCursorPresentationAndDebug() {
        syncMouseAssociation()
        applyWindowConfinement()
        applyGameCursorNow()
        updateWindowTitle()
        let snap = CursorDebugFields(
            mode: effCursorMode, w: effCursorW, h: effCursorH, hx: effCursorHotX, hy: effCursorHotY,
            cap: mouseCaptured ? 1 : 0, hid: osCursorHidden ? 1 : 0, nza: effCursorNza,
            clip: cursorClipMode, warps: cursorWarpedCenter
        )
        owner?.state.withLock { $0.dbg = snap }
    }

    private func syncMouseAssociation() {
        let keyWin = (window?.isKeyWindow == true)
        let wantRelative = isMouseRelativeActive() && keyWin
        if wantRelative != cgMouseDisassociated {
            if wantRelative {
                warpCursorToWindowCenter()
                CGAssociateMouseAndMouseCursorPosition(0)
            } else {
                CGAssociateMouseAndMouseCursorPosition(1)
            }
            cgMouseDisassociated = wantRelative
            hasLastAbsPos = false
            fracDX = 0.0
            fracDY = 0.0
        }
        if let rm = owner?.rawMouse {
            bs_raw_mouse_set_capture(rm, wantRelative ? 1 : 0)
        }
        if wantRelative != osCursorHidden {
            if wantRelative { NSCursor.hide() } else { NSCursor.unhide() }
            osCursorHidden = wantRelative
        }
    }

    private func releaseAllHeldButtons() {
        guard btnMask != 0 else { return }
        var held = btnMask
        btnMask = 0
        owner?.state.withLock { $0.btnMask = 0 }
        let capBit: UInt32 = isMouseRelativeActive() ? 0x8000_0000 : 0
        for b: UInt32 in 0..<8 {
            if held == 0 { break }
            let bit: UInt32 = 1 << b
            if (held & bit) != 0 {
                held &= ~bit
                _ = pushInput(type: 5, code: b | ((held & 0xFF) << 8) | capBit, x: 0, y: 0)
            }
        }
    }

    private func releaseHeldKeyMask(_ initialMask: UInt64, base: UInt32) {
        var mask = initialMask
        for kc: UInt32 in 0..<64 {
            if mask == 0 { break }
            let bit: UInt64 = 1 << UInt64(kc)
            if (mask & bit) != 0 {
                mask &= ~bit
                _ = pushInput(type: 2, code: base + kc, x: 0, y: 0)
            }
        }
    }

    private func releaseAllHeldKeys() {
        let lo = heldKeysLo, hi = heldKeysHi
        heldKeysLo = 0; heldKeysHi = 0
        releaseHeldKeyMask(lo, base: 0)
        releaseHeldKeyMask(hi, base: 64)
    }

    private func pushFocusEvent(_ gained: UInt32) {
        guard let owner else { return }
        let ptW = UInt32(max(bounds.size.width, 0.0))
        let ptH = UInt32(max(bounds.size.height, 0.0))
        owner.emitWindowEvent(type: BS_WINDOW_EVENT_FOCUS.rawValue, w: ptW, h: ptH, flags: gained != 0 ? 1 : 0)
        telemetry.noteFocus(gained: gained, ptW: ptW, ptH: ptH, captured: mouseCaptured, relative: isMouseRelativeActive())
    }

    func applyWindowConfinement() {
        guard let w = window else { return }
        var conf = NSRect.zero
        if gameFocused && w.isKeyWindow {
            let content = w.contentLayoutRect
            if content.size.width > 1.0 && content.size.height > 1.0 {
                if isMouseRelativeActive() {
                    conf = NSRect(x: floor(content.midX), y: floor(content.midY), width: 1.0, height: 1.0)
                } else {
                    conf = content
                    if let sc = w.screen ?? NSScreen.main, conf.size.height > 32.0 {
                        let scrContent = w.convertToScreen(conf)
                        let scrFrame = sc.frame
                        let margin: CGFloat = 4.0
                        if scrContent.origin.y < scrFrame.origin.y + margin {
                            let lift = (scrFrame.origin.y + margin) - scrContent.origin.y
                            conf.origin.y += lift
                            conf.size.height -= lift
                        }
                        if scrContent.maxY > scrFrame.maxY - margin {
                            let drop = scrContent.maxY - (scrFrame.maxY - margin)
                            conf.size.height -= drop
                        }
                        if conf.size.height < 1.0 { conf = content }
                    }
                }
            }
        }
        applyWindowMouseConfinement(w, rect: conf)
    }

    func updateWindowTitle() {
        guard let w = window else { return }
        if isMouseRelativeActive() {
            w.title = "\(baseTitle) [Mouse Captured — Ctrl+Cmd+R release | Ctrl+Cmd+C cursor | Ctrl+Cmd+F fullscreen]"
        } else if gameFocused {
            w.title = "\(baseTitle) [Cursor Mode — Ctrl+Cmd+R release | Ctrl+Cmd+C mouse lock | Ctrl+Cmd+F fullscreen]"
        } else {
            w.title = "\(baseTitle) [Click to capture mouse | Ctrl+Cmd+F fullscreen]"
        }
    }

    func setGameFocusedEnabled(_ enable: Bool) {
        if !enable {
            manualCursorMode = false
            if mouseCaptured { setMouseCaptureEnabled(false) }
        }
        if gameFocused == enable {
            syncCursorPresentationAndDebug()
            return
        }
        if !enable {
            releaseAllHeldButtons()
            releaseAllHeldKeys()
            swallowLeftUp = false
        }
        gameFocused = enable
        hasLastAbsPos = false
        if enable {
            syncGameCursorFromInproc()
            syncCursorHintsFromInproc()
            mouseCaptured = wantsAutoRelativeCapture()
            let curMods = NSEvent.modifierFlags.intersection(.deviceIndependentFlagsMask)
            lastModFlags = curMods
            pushFocusEvent(1)
            if curMods.contains(.shift) {
                heldKeysLo |= (1 << 56)
                _ = pushInput(type: 1, code: 56, x: 0, y: 0)
            }
        }
        syncGameCursorFromInproc()
        syncCursorPresentationAndDebug()
        telemetry.writeTag(
            "MODE(focus)",
            body: "foc=\(gameFocused ? 1 : 0) cap=\(mouseCaptured ? 1 : 0) rel=\(isMouseRelativeActive() ? 1 : 0) manual=\(manualCursorMode ? 1 : 0)"
        )
    }

    func setMouseCaptureEnabled(_ enable: Bool) {
        if mouseCaptured == enable {
            if !enable { releaseAllHeldButtons() }
            syncCursorPresentationAndDebug()
            return
        }
        if !enable { releaseAllHeldButtons() }
        fracDX = 0.0
        fracDY = 0.0
        mouseCaptured = enable
        if enable { gameFocused = true }
        syncCursorPresentationAndDebug()
        telemetry.writeTag(
            "MODE(capture)",
            body: "foc=\(gameFocused ? 1 : 0) cap=\(mouseCaptured ? 1 : 0) rel=\(isMouseRelativeActive() ? 1 : 0) manual=\(manualCursorMode ? 1 : 0)"
        )
    }

    func teardownForDestroy() {
        setGameFocusedEnabled(false)
        telemetry.close()
        if cgMouseDisassociated {
            CGAssociateMouseAndMouseCursorPosition(1)
            cgMouseDisassociated = false
        }
        NSEvent.isMouseCoalescingEnabled = true
        if osCursorHidden {
            NSCursor.unhide()
            osCursorHidden = false
        }
        gameCursor = nil
        invisibleCursor = nil
        if let cache = cursorCache {
            bs_win_cursor_cache_destroy(cache)
            cursorCache = nil
        }
    }

    private func pushInput(type: UInt32, code: UInt32, x: Int32, y: Int32) -> Int32 {
        owner?.emitInputEvent(type: type, code: code, x: x, y: y) ?? BS_WINDOW_OK.rawValue
    }

    func onOverlayInteractiveChanged(_ mask: UInt32) {
        managedOverlayInteractive = (mask & 2) != 0
        if (mask & 1) != 0 {
            wasFocusedBeforeOverlay = gameFocused
            setGameFocusedEnabled(false)
        } else if wasFocusedBeforeOverlay && !manuallyReleasedFocus {
            wasFocusedBeforeOverlay = false
            setGameFocusedEnabled(true)
        } else {
            wasFocusedBeforeOverlay = false
            syncCursorPresentationAndDebug()
        }
    }

    func toggleMetalOverlayInteractive(fromRawKb: Bool) {
        guard let ovl = owner?.overlayHost else { return }
        if fromRawKb {
            overlayToggledByRawKb = true
        } else if overlayToggledByRawKb {
            overlayToggledByRawKb = false
            return
        }
        let mid = bs_win_ovl_first_metal_id(ovl)
        if mid != 0 {
            let next: UInt32 = bs_win_ovl_any_interactive(ovl) != 0 ? 0 : 1
            bs_win_ovl_slot_set_interactive(ovl, mid, next)
        } else {
            directOverlayInteractive = !directOverlayInteractive
            onOverlayInteractiveChanged(directOverlayInteractive ? 1 : 0)
        }
    }

    func onWindowResignKey() {
        wasFocusedBeforeResign = gameFocused
        setGameFocusedEnabled(false)
    }

    func onWindowBecomeKey() {
        let ovlActive = directOverlayInteractive ||
            (owner?.overlayHost.map { (bs_win_ovl_any_interactive($0) & 1) != 0 } ?? false)
        let restore = wasFocusedBeforeResign && !manuallyReleasedFocus && !ovlActive
        wasFocusedBeforeResign = false
        if restore { setGameFocusedEnabled(true) }
    }

    func onAppResignActive() {
        manuallyReleasedFocus = true
        wasFocusedBeforeResign = false
        setGameFocusedEnabled(false)
    }

    private func handleCommandHotkey(_ event: NSEvent, mods: NSEvent.ModifierFlags) -> Bool {
        let kc = event.keyCode
        if mods.contains(.control) && !event.isARepeat {
            switch kc {
            case 15: manuallyReleasedFocus = true; setGameFocusedEnabled(false); return true
            case 8:  manuallyReleasedFocus = false; manualCursorMode = true; setMouseCaptureEnabled(!mouseCaptured); return true
            case 3:  window?.toggleFullScreen(nil); return true
            default: return false
            }
        }
        if kc == 12 { // Cmd+Q: close window cleanly
            setGameFocusedEnabled(false)
            window?.performClose(nil)
            return true
        }
        return false
    }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        let mods = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
        if !event.isARepeat, owner?.matchAndFireHotkey(event.keyCode, mods: mods) == true { return true }
        if mods.contains(.command), handleCommandHotkey(event, mods: mods) { return true }
        return super.performKeyEquivalent(with: event)
    }

    private func releaseHeldShiftKeys() {
        for kc: UInt32 in [56, 60] {
            let bit: UInt64 = 1 << UInt64(kc)
            if (heldKeysLo & bit) != 0 {
                heldKeysLo &= ~bit
                _ = pushInput(type: 2, code: kc, x: 0, y: 0)
            }
        }
    }

    private func syncShiftBeforeKeyDown(_ mods: NSEvent.ModifierFlags) {
        let shiftNow = mods.contains(.shift)
        let shiftHeld = (heldKeysLo & ((1 << 56) | (1 << 60))) != 0
        if shiftNow && !shiftHeld {
            heldKeysLo |= (1 << 56)
            lastModFlags.insert(.shift)
            _ = pushInput(type: 1, code: 56, x: 0, y: 0)
        } else if !shiftNow && shiftHeld {
            releaseHeldShiftKeys()
            lastModFlags.remove(.shift)
        }
    }

    override func keyDown(with event: NSEvent) {
        let mods = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
        if !event.isARepeat, owner?.matchAndFireHotkey(event.keyCode, mods: mods) == true { return }
        if mods.contains(.option) && mods.intersection([.command, .control]).isEmpty &&
           event.keyCode == 48 && !event.isARepeat {
            manuallyReleasedFocus = true
            wasFocusedBeforeResign = false
            setGameFocusedEnabled(false)
            return
        }
        if mods.contains(.command) {
            _ = handleCommandHotkey(event, mods: mods)
            return
        }
        guard gameFocused else { return }
        syncShiftBeforeKeyDown(mods)

        let kc = UInt32(event.keyCode)
        if event.isARepeat && isMouseRelativeActive() {
            let allowRepeat = (kc == 51 || kc == 117 || kc == 36 || kc == 76 || (kc >= 123 && kc <= 126))
            if !allowRepeat {
                telemetry.noteKeyRepeatDrop()
                return
            }
        }
        if kc < 64 { heldKeysLo |= (1 << UInt64(kc)) }
        else if kc < 128 { heldKeysHi |= (1 << UInt64(kc - 64)) }

        var ch: Int32 = 0
        if let chars = event.characters, let u = chars.utf16.first, u >= 0x20 && u < 0x7F {
            ch = Int32(u)
        }
        let rep: Int32 = event.isARepeat ? 1 : 0
        let rc = pushInput(type: 1, code: kc, x: rep, y: ch)
        telemetry.noteKeyDown(isRepeat: event.isARepeat)
        telemetry.recordEventLag(event: event, type: 1, code: kc, x: rep, y: ch, relative: isMouseRelativeActive(), rc: rc)
    }

    override func keyUp(with event: NSEvent) {
        let mods = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
        if mods.contains(.command) { return }
        let kc = UInt32(event.keyCode)
        let wasHeld = (kc < 64) ? ((heldKeysLo & (1 << UInt64(kc))) != 0)
                                : (kc < 128 && (heldKeysHi & (1 << UInt64(kc - 64))) != 0)
        if kc == 48 && !wasHeld && mods.union(lastModFlags).contains(.shift) && owner?.overlayHost != nil {
            toggleMetalOverlayInteractive(fromRawKb: false)
            return
        }
        if kc < 64 { heldKeysLo &= ~(1 << UInt64(kc)) }
        else if kc < 128 { heldKeysHi &= ~(1 << UInt64(kc - 64)) }
        let rc = pushInput(type: 2, code: kc, x: 0, y: 0)
        telemetry.noteKeyUp()
        telemetry.recordEventLag(event: event, type: 2, code: kc, x: 0, y: 0, relative: isMouseRelativeActive(), rc: rc)
    }

    override func flagsChanged(with event: NSEvent) {
        let cur = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
        let diff = cur.symmetricDifference(lastModFlags)
        lastModFlags = cur
        guard gameFocused else { return }

        if diff.contains(.shift) {
            if cur.contains(.shift) {
                let skc: UInt32 = (event.keyCode == 60) ? 60 : 56
                heldKeysLo |= (1 << UInt64(skc))
                _ = pushInput(type: 1, code: skc, x: 0, y: 0)
            } else {
                releaseHeldShiftKeys()
            }
        }
        if diff.contains(.control) {
            let down = cur.contains(.control)
            if down { heldKeysLo |= (1 << 59) } else { heldKeysLo &= ~(1 << 59) }
            _ = pushInput(type: down ? 1 : 2, code: 59, x: 0, y: 0)
        }
        if diff.contains(.option) {
            let down = cur.contains(.option)
            if down { heldKeysLo |= (1 << 58) } else { heldKeysLo &= ~(1 << 58) }
            _ = pushInput(type: down ? 1 : 2, code: 58, x: 0, y: 0)
        }
        if diff.contains(.capsLock) {
            _ = pushInput(type: cur.contains(.capsLock) ? 1 : 2, code: 57, x: 0, y: 0)
        }
    }

    private func emitMouseMotion(_ event: NSEvent) {
        guard gameFocused else { return }
        if isMouseRelativeActive() {
            if let rm = owner?.rawMouse, bs_raw_mouse_is_streaming(rm) != 0 {
                fracDX = 0.0
                fracDY = 0.0
                return
            }
            let evDx = Double(event.deltaX)
            let evDy = Double(event.deltaY)
            guard evDx.isFinite && evDy.isFinite else { return }
            fracDX += evDx
            fracDY += evDy
            let dx = clampInt32(fracDX)
            let dy = clampInt32(fracDY)
            fracDX = min(max(fracDX, Double(Int32.min)), Double(Int32.max)) - Double(dx)
            fracDY = min(max(fracDY, Double(Int32.min)), Double(Int32.max)) - Double(dy)
            let mask = btnMask | 0x8000_0000
            let isDrag = event.type == .leftMouseDragged || event.type == .rightMouseDragged ||
                event.type == .otherMouseDragged || btnMask != 0
            if dx != 0 || dy != 0 {
                let rc = pushInput(type: 6, code: mask, x: dx, y: dy)
                telemetry.recordRelMotion(event: event, code: mask, dx: dx, dy: dy, isDrag: isDrag, relative: true, rc: rc)
            } else {
                telemetry.noteRelZero(isDrag: isDrag)
            }
        } else {
            var cx: Int32 = 0
            var cy: Int32 = 0
            bs_win_client_pos_from_event(self, event, &cx, &cy)
            if hasLastAbsPos && cx == lastAbsX && cy == lastAbsY && btnMask == lastAbsBtnMask {
                return
            }
            hasLastAbsPos = true
            lastAbsX = cx
            lastAbsY = cy
            lastAbsBtnMask = btnMask
            let rc = pushInput(type: 3, code: btnMask, x: cx, y: cy)
            telemetry.noteMouseAbs()
            telemetry.recordEventLag(event: event, type: 3, code: btnMask, x: cx, y: cy, relative: false, rc: rc)
        }
    }

    private func emitMouseButton(_ event: NSEvent, button btn: UInt32, down: Bool) {
        guard btn < 8 else { return }
        let bit: UInt32 = 1 << btn
        if down {
            btnMask |= bit
        } else {
            guard (btnMask & bit) != 0 else { return }
            btnMask &= ~bit
        }
        let curMask = btnMask
        owner?.state.withLock { $0.btnMask = curMask }
        var cx: Int32 = 0
        var cy: Int32 = 0
        bs_win_client_pos_from_event(self, event, &cx, &cy)
        let capBit: UInt32 = isMouseRelativeActive() ? 0x8000_0000 : 0
        let code = btn | ((btnMask & 0xFF) << 8) | capBit
        let evType: UInt32 = down ? 4 : 5
        let rc = pushInput(type: evType, code: code, x: cx, y: cy)
        telemetry.noteBtn(down: down)
        telemetry.recordEventLag(event: event, type: evType, code: code, x: cx, y: cy, relative: isMouseRelativeActive(), rc: rc)
    }

    private func focusOnUnfocusedClick() {
        manuallyReleasedFocus = false
        directOverlayInteractive = false
        managedOverlayInteractive = false
        if let ovl = owner?.overlayHost {
            bs_win_ovl_clear_interactive_silent(ovl)
        }
        setGameFocusedEnabled(true)
    }

    override func mouseMoved(with event: NSEvent)        { emitMouseMotion(event) }
    override func mouseDragged(with event: NSEvent)      { emitMouseMotion(event) }
    override func rightMouseDragged(with event: NSEvent) { emitMouseMotion(event) }
    override func otherMouseDragged(with event: NSEvent) { emitMouseMotion(event) }

    override func mouseDown(with event: NSEvent) {
        if !gameFocused {
            focusOnUnfocusedClick()
            swallowLeftUp = true
            if !isMouseRelativeActive() {
                var cx: Int32 = 0
                var cy: Int32 = 0
                bs_win_client_pos_from_event(self, event, &cx, &cy)
                _ = pushInput(type: 3, code: btnMask, x: cx, y: cy)
            }
            return
        }
        emitMouseButton(event, button: 0, down: true)
    }

    override func mouseUp(with event: NSEvent) {
        if swallowLeftUp { swallowLeftUp = false; return }
        emitMouseButton(event, button: 0, down: false)
    }

    override func rightMouseDown(with event: NSEvent) {
        if !gameFocused { focusOnUnfocusedClick(); return }
        emitMouseButton(event, button: 1, down: true)
    }

    override func rightMouseUp(with event: NSEvent) { emitMouseButton(event, button: 1, down: false) }

    override func otherMouseDown(with event: NSEvent) {
        if !gameFocused { focusOnUnfocusedClick(); return }
        let bn = event.buttonNumber
        let btn: UInt32 = (bn >= 0 && bn < 8) ? UInt32(bn) : 2
        emitMouseButton(event, button: btn, down: true)
    }

    override func otherMouseUp(with event: NSEvent) {
        let bn = event.buttonNumber
        let btn: UInt32 = (bn >= 0 && bn < 8) ? UInt32(bn) : 2
        emitMouseButton(event, button: btn, down: false)
    }

    override func scrollWheel(with event: NSEvent) {
        guard gameFocused else { return }
        var dy = clampInt32(Double(event.deltaY) * 120.0)
        let dx = clampInt32(Double(event.deltaX) * 120.0)
        if dy == 0 && event.scrollingDeltaY.isFinite && event.scrollingDeltaY != 0.0 {
            dy = event.scrollingDeltaY > 0.0 ? 120 : -120
        }
        if dy != 0 || dx != 0 {
            let rc = pushInput(type: 7, code: 0, x: dx, y: dy)
            telemetry.noteWheel()
            telemetry.recordEventLag(event: event, type: 7, code: 0, x: dx, y: dy, relative: isMouseRelativeActive(), rc: rc)
        }
    }
}

// ============================================================================
// BSWindowDelegate — Thread-0 AppKit Window Lifecycle & Display Sync
// ============================================================================

private final class BSWindowDelegate: NSObject, NSWindowDelegate {
    weak var owner: WindowBox?
    weak var metalLayer: CAMetalLayer?
    weak var hostView: BSMetalHostView?
    var metrics: UnsafeMutablePointer<bs_display_metrics_t>?
    var appResignObs: NSObjectProtocol?

    func syncDisplay(for w: NSWindow) {
        guard let m = metrics else { return }
        let sc = w.screen ?? NSScreen.main
        var did: UInt32 = 0
        var dw: UInt32 = 0
        var dh: UInt32 = 0
        var hz: UInt32 = 0
        bs_win_query_display_for_screen(sc, &did, &dw, &dh, &hz)
        if dw > 0 && dh > 0 {
            m.pointee.display_id = did
            m.pointee.display_w = dw
            m.pointee.display_h = dh
        }
        if hz > 0 { m.pointee.refresh_hz = hz }
        let content = w.contentRect(forFrameRect: w.frame)
        let scale = w.backingScaleFactor > 0.0 ? w.backingScaleFactor : 1.0
        let pxW = UInt32(content.size.width * scale + 0.5)
        let pxH = UInt32(content.size.height * scale + 0.5)
        if pxW > 0 && pxH > 0 {
            m.pointee.window_w = pxW
            m.pointee.window_h = pxH
        }
        owner?.publishDisplayState(metrics: m)
    }

    private func pushViewSize(for w: NSWindow) {
        let content = w.contentRect(forFrameRect: w.frame)
        let ptW = UInt32(max(content.size.width, 0.0))
        let ptH = UInt32(max(content.size.height, 0.0))
        if ptW > 0 && ptH > 0 {
            if metrics != nil { syncDisplay(for: w) }
            owner?.emitWindowEvent(type: BS_WINDOW_EVENT_RESIZE.rawValue, w: ptW, h: ptH, flags: 0)
        }
    }

    private func syncLayoutAndCursor(for w: NSWindow) {
        hostView?.updateMetalLayerFrame()
        pushViewSize(for: w)
        hostView?.recenterLockedCursorIfNeeded()
    }

    func windowDidChangeScreen(_ note: Notification) {
        if let w = note.object as? NSWindow { syncDisplay(for: w) }
    }

    func windowDidChangeBackingProperties(_ note: Notification) {
        if let w = note.object as? NSWindow { syncDisplay(for: w) }
        hostView?.updateMetalLayerFrame()
    }

    func windowDidResize(_ note: Notification) {
        if let w = note.object as? NSWindow { syncLayoutAndCursor(for: w) }
    }

    func windowWillEnterFullScreen(_ note: Notification) {
        owner?.fullscreenEntering = true
    }

    func windowDidFailToEnterFullScreen(_ window: NSWindow) {
        owner?.fullscreenEntering = false
    }

    func windowDidEnterFullScreen(_ note: Notification) {
        owner?.fullscreenEntering = false
        metrics?.pointee.is_fullscreen = 1
        if let w = note.object as? NSWindow { syncLayoutAndCursor(for: w) }
    }

    func windowDidExitFullScreen(_ note: Notification) {
        metrics?.pointee.is_fullscreen = 0
        if let w = note.object as? NSWindow { syncLayoutAndCursor(for: w) }
    }

    func windowDidBecomeKey(_ note: Notification) {
        var ptW: UInt32 = 0
        var ptH: UInt32 = 0
        if let w = note.object as? NSWindow {
            if let hv = hostView { w.makeFirstResponder(hv) }
            let content = w.contentRect(forFrameRect: w.frame)
            ptW = UInt32(max(content.size.width, 0.0))
            ptH = UInt32(max(content.size.height, 0.0))
        }
        hostView?.onWindowBecomeKey()
        hostView?.syncGameCursorFromInproc()
        hostView?.syncCursorHintsFromInproc()
        hostView?.syncCursorPresentationAndDebug()
        owner?.emitWindowEvent(type: BS_WINDOW_EVENT_FOCUS.rawValue, w: ptW, h: ptH, flags: 1)
    }

    func windowDidResignKey(_ note: Notification) {
        hostView?.onWindowResignKey()
        owner?.emitWindowEvent(type: BS_WINDOW_EVENT_FOCUS.rawValue, w: 0, h: 0, flags: 0)
    }

    func windowWillClose(_ note: Notification) {
        hostView?.setGameFocusedEnabled(false)
        owner?.emitWindowEvent(type: BS_WINDOW_EVENT_CLOSE.rawValue, w: 0, h: 0, flags: 0)
        owner?.fireCloseRequested()
        let closingWin = note.object as? NSWindow
        let hasOtherVisible = NSApp.windows.contains { $0 !== closingWin && $0.isVisible && $0.contentView != nil }
        if owner?.ownsAppLoop == true && !hasOtherVisible {
            bs_win_post_app_stop()
        }
    }
}

// ============================================================================
// C Callbacks bridged from bs_raw_mouse / bs_gamepad / bs_window_overlay
// ============================================================================

private func onGamepadEventC(_ ctx: UnsafeMutableRawPointer?, _ ev: UnsafePointer<bs_gamepad_event_t>?) -> Int32 {
    guard let ctx, let ev else { return BS_WINDOW_OK.rawValue }
    return Unmanaged<WindowBox>.fromOpaque(ctx).takeUnretainedValue().handleGamepadEvent(ev)
}
private func onRawMouseDeltaC(_ ctx: UnsafeMutableRawPointer?, _ dx: Int32, _ dy: Int32) {
    if let ctx { Unmanaged<WindowBox>.fromOpaque(ctx).takeUnretainedValue().handleRawMouseDelta(dx: dx, dy: dy) }
}
private func onRawOverlayHotkeyC(_ ctx: UnsafeMutableRawPointer?) {
    if let ctx { Unmanaged<WindowBox>.fromOpaque(ctx).takeUnretainedValue().handleRawOverlayHotkey() }
}
private func onOverlayInteractiveC(_ ctx: UnsafeMutableRawPointer?, _ anyInteractive: UInt32) {
    if let ctx { Unmanaged<WindowBox>.fromOpaque(ctx).takeUnretainedValue().handleOverlayInteractive(anyInteractive) }
}

private func computeInitialFrame(width: UInt32, height: UInt32, targetDisplay: UInt32) -> NSRect {
    var sc = NSScreen.main
    if targetDisplay > 0 {
        let screens = NSScreen.screens
        let idx = Int(targetDisplay - 1)
        if idx < screens.count { sc = screens[idx] }
    }
    var initW = CGFloat(width)
    var initH = CGFloat(height)
    var originX: CGFloat = 120.0
    var originY: CGFloat = 120.0
    if let sc {
        let vis = sc.visibleFrame
        if initW <= 0.0 || initH <= 0.0 {
            initW = vis.size.width
            initH = vis.size.height
            originX = vis.origin.x
            originY = vis.origin.y
        } else {
            if initW > vis.size.width || initH > vis.size.height {
                let s = min(vis.size.width / initW, vis.size.height / initH)
                initW = floor(initW * s)
                initH = floor(initH * s)
            }
            originX = vis.origin.x + floor((vis.size.width - initW) * 0.5)
            originY = vis.origin.y + floor((vis.size.height - initH) * 0.5)
        }
    }
    if initW < 320.0 { initW = 1280.0 }
    if initH < 240.0 { initH = 720.0 }
    return NSRect(x: originX, y: originY, width: initW, height: initH)
}

// ============================================================================
// WindowBox — Top-Level Opaque bs_window_t Owner
// ============================================================================

private final class WindowBox: @unchecked Sendable {
    let state: BsLocked
    private let onWindowEvent: bs_window_event_cb_t?
    private let onInputEvent: bs_input_event_cb_t?
    private let onCloseRequested: bs_window_close_cb_t?
    private let onGamepadEvent: bs_gamepad_event_cb_t?
    private let userCtx: UnsafeMutableRawPointer?

    // Thread-0 AppKit-confined state & child subsystem handles
    var window: NSWindow?, view: BSMetalHostView?, delegate: BSWindowDelegate?, metalLayer: CAMetalLayer?
    var fsRetryTimer: Timer?, refrontTimer: Timer?
    let startFullscreen: Bool
    var ownsAppLoop = false, fullscreenRequested = false, fullscreenEntering = false
    var rawMouse: OpaquePointer?, gamepad: OpaquePointer?, overlayHost: OpaquePointer?

    init?(info: UnsafePointer<bs_window_create_info_t>?) {
        let initial = WindowLockedState()
        guard initial.cursorPendingRgba != nil, let locked = BsLocked(initialState: initial) else { return nil }
        state = locked
        onWindowEvent = info?.pointee.on_window_event
        onInputEvent = info?.pointee.on_input_event
        onCloseRequested = info?.pointee.on_close_requested
        onGamepadEvent = info?.pointee.on_gamepad_event
        userCtx = info?.pointee.user_ctx
        startFullscreen = (info?.pointee.start_fullscreen ?? 0) != 0
        let dispPath = cStringFrom(info?.pointee.display_state_path, fallback: "")
        state.withLock { $0.displayStatePath = dispPath }
    }

    private func onMainAsyncIfAlive(_ body: @escaping @MainActor (WindowBox) -> Void) {
        bs_win_run_main_async { [weak self] in
            MainActor.assumeIsolated {
                guard let self, self.state.withLock({ $0.alive }) else { return }
                body(self)
            }
        }
    }

    private func onMainDeferredIfAlive(_ body: @escaping @MainActor (WindowBox) -> Void) {
        bs_win_run_main_deferred { [weak self] in
            MainActor.assumeIsolated {
                guard let self, self.state.withLock({ $0.alive }) else { return }
                body(self)
            }
        }
    }

    func setBaseTitle(_ title: String) { onMainDeferredIfAlive { $0.view?.baseTitle = title; $0.view?.updateWindowTitle() } }

    func setupOnMain(width: UInt32, height: UInt32, targetDisplay: UInt32, title: String, disableRawMouse: Bool) -> Bool {
        _ = NSApplication.shared
        NSApp.setActivationPolicy(.regular)

        let frame = computeInitialFrame(width: width, height: height, targetDisplay: targetDisplay)
        let initTitle = "\(title) [Click to capture | Ctrl+Cmd+F fullscreen]"
        guard let win = bs_win_create_standard_nswindow(frame, initTitle) else { return false }
        win.collectionBehavior = .fullScreenPrimary
        NSEvent.isMouseCoalescingEnabled = true

        let v = BSMetalHostView(frame: NSRect(x: 0, y: 0, width: frame.size.width, height: frame.size.height))
        v.wantsLayer = true
        v.owner = self
        v.baseTitle = title
        win.contentView = v
        win.makeFirstResponder(v)

        let ml = v.metalSublayer
        let scale = win.backingScaleFactor > 0.0 ? win.backingScaleFactor : 1.0
        ml?.drawableSize = CGSize(width: frame.size.width * scale, height: frame.size.height * scale)

        self.window = win
        self.view = v
        self.metalLayer = ml

        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        if let rootLayer = v.layer {
            var odeps = bs_window_overlay_deps_t(
                root_layer: Unmanaged.passUnretained(rootLayer).toOpaque(),
                game_metal_layer: ml.map { Unmanaged.passUnretained($0).toOpaque() },
                on_interactive_changed: onOverlayInteractiveC,
                cb_ctx: selfPtr
            )
            overlayHost = bs_win_ovl_create(&odeps)
        }
        v.updateMetalLayerFrame()

        let del = BSWindowDelegate()
        del.owner = self
        del.metalLayer = ml
        del.hostView = v
        del.appResignObs = NotificationCenter.default.addObserver(
            forName: NSApplication.willResignActiveNotification,
            object: NSApp,
            queue: nil
        ) { [weak v] _ in
            v?.onAppResignActive()
        }
        win.delegate = del
        self.delegate = del

        if !disableRawMouse {
            var rmd = bs_raw_mouse_deps_t(
                on_delta: onRawMouseDeltaC,
                ctx: selfPtr,
                on_overlay_hotkey: onRawOverlayHotkeyC
            )
            rawMouse = bs_raw_mouse_create(&rmd)
        }
        var gpd = bs_gamepad_deps_t(on_event: onGamepadEventC, ctx: selfPtr)
        gamepad = bs_gamepad_create(&gpd)

        win.makeKeyAndOrderFront(nil)
        NSApp.finishLaunching()
        state.withLock { $0.hasWindow = true }
        return true
    }

    func emitWindowEvent(type: UInt32, w: UInt32, h: UInt32, flags: UInt32) {
        guard let cb = onWindowEvent else { return }
        var ev = bs_window_event_t(event_type: type, w: w, h: h, flags: flags)
        _ = cb(userCtx, &ev)
    }

    @discardableResult
    func emitInputEvent(type: UInt32, code: UInt32, x: Int32, y: Int32) -> Int32 {
        guard let cb = onInputEvent else { return BS_WINDOW_OK.rawValue }
        var ev = bs_input_event_t(event_type: type, code: code, x: x, y: y)
        return cb(userCtx, &ev)
    }

    func fireCloseRequested() { onCloseRequested?(userCtx) }

    func fireHotkey(_ hk: UInt32) {
        let pair = state.withLock { ($0.onHotkey, $0.hotkeyCtx) }
        if let cb = pair.0 { cb(pair.1, hk) }
    }

    func matchAndFireHotkey(_ kc: UInt16, mods: NSEvent.ModifierFlags) -> Bool {
        let bm = bs_win_mods_from_nsevent_flags(mods.rawValue)
        let hk = state.withLock { st -> UInt32 in var t = st.hotkeys; return bs_win_hotkeys_match(&t, kc, bm) }
        if hk != 0 { fireHotkey(hk); return true }
        guard let pevRaw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_patron_hotkey_event_t>.size)) else { return false }
        defer { bs_mem_host_free(nil, pevRaw) }
        let pev = pevRaw.assumingMemoryBound(to: bs_patron_hotkey_event_t.self)
        let hit = state.withLock { st -> (Int32, bs_window_patron_hotkey_cb_t?, UnsafeMutableRawPointer?) in
            (bs_win_patron_hotkeys_match(st.patronHotkeys, kc, bm, pev), st.onPatronHotkey, st.patronHotkeyCtx)
        }
        if hit.0 != 0 { hit.1?(hit.2, pev); return true }
        return false
    }

    func handleGamepadEvent(_ ev: UnsafePointer<bs_gamepad_event_t>) -> Int32 {
        guard let cb = onGamepadEvent, state.withLock({ $0.alive }) else { return BS_WINDOW_OK.rawValue }
        return cb(userCtx, ev)
    }

    func handleRawMouseDelta(dx: Int32, dy: Int32) {
        guard let cb = onInputEvent else { return }
        let snap = state.withLock { ($0.alive, $0.btnMask) }
        guard snap.0 else { return }
        var ev = bs_input_event_t(event_type: BS_INPUT_EVENT_RAW_MOUSEDELTA.rawValue, code: snap.1 | 0x8000_0000, x: dx, y: dy)
        _ = cb(userCtx, &ev)
    }

    func handleRawOverlayHotkey() {
        onMainAsyncIfAlive { box in
            if let v = box.view, let w = box.window, w.isKeyWindow { v.toggleMetalOverlayInteractive(fromRawKb: true) }
        }
    }

    func handleOverlayInteractive(_ mask: UInt32) {
        onMainAsyncIfAlive { $0.view?.onOverlayInteractiveChanged(mask) }
    }

    func setDisplayStatePath(_ path: String) { state.withLock { $0.displayStatePath = path } }
    func setGpuLabel(_ label: String) { state.withLock { $0.gpuLabel = label } }

    func publishDisplayState(metrics: UnsafePointer<bs_display_metrics_t>) {
        let (path, gpu) = state.withLock { ($0.displayStatePath, $0.gpuLabel) }
        guard !path.isEmpty else { return }
        path.withCString { p in gpu.withCString { g in bs_win_publish_display_state_labeled(p, metrics, gpu.isEmpty ? nil : g) } }
    }

    func setCursor(_ snap: UnsafePointer<bs_cursor_snapshot_t>) {
        let mode = snap.pointee.mode, w = snap.pointee.width, h = snap.pointee.height
        let hx = snap.pointee.hotspot_x, hy = snap.pointee.hotspot_y, rgba = snap.pointee.rgba
        state.withLock { st in
            st.cursorPendingMode = mode
            st.cursorPendingW = 0; st.cursorPendingH = 0; st.cursorPendingHx = 0; st.cursorPendingHy = 0
            if mode == BS_CURSOR_MODE_CUSTOM.rawValue, let rgba,
               w > 0 && h > 0 && w <= BS_CURSOR_MAX_DIM && h <= BS_CURSOR_MAX_DIM,
               let dst = st.cursorPendingRgba {
                st.cursorPendingW = w; st.cursorPendingH = h; st.cursorPendingHx = hx; st.cursorPendingHy = hy
                bs_mem_copy(nil, dst, kCursorRgbaCapBytes, rgba, UInt64(w) * UInt64(h) * 4)
            }
            st.cursorPendingSeq &+= 1
        }
        onMainAsyncIfAlive { $0.view?.syncGameCursorFromInproc() }
    }

    func setCursorClip(_ clipMode: UInt32) {
        let norm = clipMode > BS_CURSOR_CLIP_LOCK.rawValue ? BS_CURSOR_CLIP_NONE.rawValue : clipMode
        state.withLock { $0.clipPendingMode = norm; $0.clipPendingSeq &+= 1 }
        onMainAsyncIfAlive { $0.view?.syncCursorHintsFromInproc() }
    }

    func setRelativeHint(_ active: Int32) {
        let norm: Int32 = active > 0 ? 1 : (active == 0 ? 0 : -1)
        state.withLock { $0.relHintPending = norm; $0.relHintSeq &+= 1 }
        onMainAsyncIfAlive { $0.view?.syncCursorHintsFromInproc() }
    }

    func fillCursorDebugState(_ out: UnsafeMutablePointer<bs_cursor_debug_state_t>) {
        let (alive, dbg) = state.withLock { ($0.alive, $0.dbg) }
        out.pointee.effective_mode = dbg.mode
        out.pointee.width = dbg.w; out.pointee.height = dbg.h
        out.pointee.hotspot_x = dbg.hx; out.pointee.hotspot_y = dbg.hy
        out.pointee.mouse_captured = dbg.cap; out.pointee.os_cursor_hidden = dbg.hid
        out.pointee.non_zero_alpha_pixels = dbg.nza
        out.pointee.cursor_clip_mode = dbg.clip; out.pointee.cursor_warped_center = dbg.warps
        if alive, let rm = rawMouse {
            var rms = bs_raw_mouse_stats_t()
            bs_raw_mouse_get_stats(rm, &rms)
            out.pointee.raw_mouse_active = rms.capture_active
            out.pointee.raw_mouse_devices = rms.connected_devices
        }
    }

    func metalLayerPointer() -> UnsafeMutableRawPointer? {
        guard state.withLock({ $0.alive && $0.hasWindow }) else { return nil }
        return metalLayer.map { Unmanaged.passUnretained($0).toOpaque() }
    }

    func bindDisplayMetrics(_ metrics: UnsafeMutablePointer<bs_display_metrics_t>) {
        let addr = UInt(bitPattern: metrics)
        onMainAsyncIfAlive { box in
            guard let del = box.delegate, let raw = UnsafeMutableRawPointer(bitPattern: addr) else { return }
            del.metrics = raw.assumingMemoryBound(to: bs_display_metrics_t.self)
            if let w = box.window { del.syncDisplay(for: w) }
        }
    }

    func presentIosurface(_ iosurfaceRef: UnsafeMutableRawPointer?, w: UInt32, h: UInt32, isEdr: UInt32) {
        guard let ovl = overlayHost else { return }
        var prevW: UInt32 = 0, prevH: UInt32 = 0
        let had = bs_win_ovl_has_game_iosurface(ovl, &prevW, &prevH)
        bs_win_ovl_present_game_iosurface(ovl, iosurfaceRef, w, h, isEdr)
        if had == 0 || prevW != w || prevH != h {
            onMainAsyncIfAlive { $0.view?.updateMetalLayerFrame() }
        }
    }

    func invalidatePostFlipTimers() {
        fsRetryTimer?.invalidate(); fsRetryTimer = nil
        refrontTimer?.invalidate(); refrontTimer = nil
    }

    func notifyPresent(flipCount: UInt64) {
        guard flipCount > 0 else { return }
        let shouldRaise = state.withLock { st -> Bool in
            guard st.alive && st.hasWindow else { return false }
            st.presentedFlips = flipCount
            if st.firstFrameRaised { return false }
            st.firstFrameRaised = true
            return true
        }
        guard shouldRaise else { return }
        onMainDeferredIfAlive { box in
            guard let w = box.window else { return }
            NSApp.activate(ignoringOtherApps: true)
            w.makeKeyAndOrderFront(nil)
            let content = w.contentRect(forFrameRect: w.frame)
            box.emitWindowEvent(type: BS_WINDOW_EVENT_RESIZE.rawValue,
                                w: UInt32(max(content.size.width, 0.0)), h: UInt32(max(content.size.height, 0.0)), flags: 0)
            if box.startFullscreen && !box.fullscreenRequested && !box.fullscreenEntering && !w.styleMask.contains(.fullScreen) {
                box.fullscreenRequested = true
                w.toggleFullScreen(nil)
            }
            box.schedulePostFlipTimers()
        }
    }

    private func schedulePostFlipTimers() {
        invalidatePostFlipTimers()
        if startFullscreen {
            let t = Timer(timeInterval: 0.5, repeats: false) { [weak self] _ in
                guard let self, self.state.withLock({ $0.alive }), let w = self.window else { return }
                self.fsRetryTimer = nil
                if self.startFullscreen && !self.fullscreenEntering && !w.styleMask.contains(.fullScreen) &&
                   self.state.withLock({ $0.presentedFlips }) >= 2 {
                    NSApp.activate(ignoringOtherApps: true); w.makeKeyAndOrderFront(nil); w.toggleFullScreen(nil)
                }
            }
            fsRetryTimer = t; RunLoop.main.add(t, forMode: .common)
        }
        let rf = Timer(timeInterval: 1.5, repeats: false) { [weak self] _ in
            guard let self, self.state.withLock({ $0.alive }), let w = self.window else { return }
            self.refrontTimer = nil
            if !w.isKeyWindow && self.state.withLock({ $0.presentedFlips }) >= 2 {
                NSApp.activate(ignoringOtherApps: true); w.makeKeyAndOrderFront(nil)
            }
        }
        refrontTimer = rf; RunLoop.main.add(rf, forMode: .common)
    }

    func setFullscreen(_ want: Bool) {
        guard state.withLock({ $0.alive && $0.hasWindow }) else { return }
        onMainAsyncIfAlive { box in
            guard let w = box.window else { return }
            let isFs = w.styleMask.contains(.fullScreen)
            if want && !isFs && !box.fullscreenEntering {
                NSApp.activate(ignoringOtherApps: true); w.makeKeyAndOrderFront(nil)
                box.fullscreenRequested = true; w.toggleFullScreen(nil)
            } else if !want && isFs {
                w.toggleFullScreen(nil)
            }
        }
    }

    func ensureAppLoop() {
        let shouldSchedule = state.withLock { st -> Bool in
            guard st.alive && st.hasWindow && !st.appLoopPending else { return false }
            st.appLoopPending = true
            return true
        }
        guard shouldSchedule else { return }
        onMainDeferredIfAlive { box in
            guard let w = box.window else { return }
            NSApp.setActivationPolicy(.regular)
            NSApp.activate(ignoringOtherApps: true); w.makeKeyAndOrderFront(nil)
        }
        bs_win_run_main_loop_entry { [weak self] in
            guard let self else { return }
            let runNow = self.state.withLock { st -> Bool in
                let ok = st.alive && st.hasWindow && st.appLoopPending
                st.appLoopPending = false
                return ok
            }
            guard runNow, self.window != nil else { return }
            if !NSApp.isRunning { self.ownsAppLoop = true; NSApp.run() }
        }
    }

    func destroy() {
        state.withLock { st in st.alive = false; st.hasWindow = false; st.appLoopPending = false }
        bs_win_run_main_sync {
            autoreleasepool {
                self.invalidatePostFlipTimers()
                self.view?.teardownForDestroy()
                if let ovl = self.overlayHost { bs_win_ovl_destroy(ovl); self.overlayHost = nil }
                if let ml = self.metalLayer { ml.device = nil; ml.removeFromSuperlayer() }
                if let v = self.view { v.owner = nil; v.metalSublayer = nil; v.wantsLayer = false }
                if let del = self.delegate {
                    if let obs = del.appResignObs { NotificationCenter.default.removeObserver(obs); del.appResignObs = nil }
                    del.owner = nil; del.metrics = nil; del.metalLayer = nil; del.hostView = nil
                }
                self.delegate = nil; self.view = nil; self.metalLayer = nil
                bs_win_detach_and_close_nswindow(self.window)
                self.window = nil
            }
            bs_win_flush_windowserver()
            let hasLiveWindow = NSApp.windows.contains { $0.isVisible && $0.contentView != nil }
            if !hasLiveWindow {
                while NSApp.nextEvent(matching: .any, until: nil, inMode: .default, dequeue: true) != nil {}
            }
            if self.ownsAppLoop && !hasLiveWindow { self.ownsAppLoop = false; bs_win_post_app_stop() }
        }
        if let gp = gamepad { bs_gamepad_destroy(gp); gamepad = nil }
        if let rm = rawMouse { bs_raw_mouse_destroy(rm); rawMouse = nil }
    }
}

// ============================================================================
// Sealed Public C ABI Exports (bs_window.h + bs_window_overlay.h)
// ============================================================================

private func boxFrom(_ ptr: OpaquePointer?) -> WindowBox? {
    guard let ptr else { return nil }
    return Unmanaged<WindowBox>.fromOpaque(UnsafeMutableRawPointer(ptr)).takeUnretainedValue()
}

@_cdecl("bs_window_create")
public func bs_window_create(_ info: UnsafePointer<bs_window_create_info_t>?) -> OpaquePointer? {
    guard let box = WindowBox(info: info) else { return nil }
    let w = info?.pointee.width ?? 0
    let h = info?.pointee.height ?? 0
    let disp = info?.pointee.target_display ?? 0
    let title = cStringFrom(info?.pointee.title, fallback: "Blacksmith \(BS_VER_STRING)")
    let noRaw = (info?.pointee.disable_raw_mouse ?? 0) != 0
    var ok = false
    bs_win_run_main_sync { ok = box.setupOnMain(width: w, height: h, targetDisplay: disp, title: title, disableRawMouse: noRaw) }
    guard ok else { return nil }
    return OpaquePointer(Unmanaged.passRetained(box).toOpaque())
}

@_cdecl("bs_window_destroy")
public func bs_window_destroy(_ win: OpaquePointer?) {
    guard let win else { return }
    Unmanaged<WindowBox>.fromOpaque(UnsafeMutableRawPointer(win)).takeRetainedValue().destroy()
}

@_cdecl("bs_window_set_display_state_path")
public func bs_window_set_display_state_path(_ win: OpaquePointer?, _ path: UnsafePointer<CChar>?) { boxFrom(win)?.setDisplayStatePath(cStringFrom(path, fallback: "")) }
@_cdecl("bs_window_set_gpu_label")
public func bs_window_set_gpu_label(_ win: OpaquePointer?, _ label: UnsafePointer<CChar>?) { boxFrom(win)?.setGpuLabel(cStringFrom(label, fallback: "")) }
@_cdecl("bs_window_publish_display_state")
public func bs_window_publish_display_state(_ win: OpaquePointer?, _ metrics: UnsafePointer<bs_display_metrics_t>?) { if let box = boxFrom(win), let metrics { box.publishDisplayState(metrics: metrics) } }
@_cdecl("bs_window_set_cursor")
public func bs_window_set_cursor(_ win: OpaquePointer?, _ snap: UnsafePointer<bs_cursor_snapshot_t>?) { if let box = boxFrom(win), let snap { box.setCursor(snap) } }
@_cdecl("bs_window_set_cursor_clip")
public func bs_window_set_cursor_clip(_ win: OpaquePointer?, _ clipMode: UInt32) { boxFrom(win)?.setCursorClip(clipMode) }
@_cdecl("bs_window_set_relative_hint")
public func bs_window_set_relative_hint(_ win: OpaquePointer?, _ active: Int32) { boxFrom(win)?.setRelativeHint(active) }
@_cdecl("bs_window_get_cursor_debug_state")
public func bs_window_get_cursor_debug_state(_ win: OpaquePointer?, _ out: UnsafeMutablePointer<bs_cursor_debug_state_t>?) {
    guard let out else { return }
    bs_mem_zero(nil, out, UInt64(MemoryLayout<bs_cursor_debug_state_t>.size))
    boxFrom(win)?.fillCursorDebugState(out)
}
@_cdecl("bs_window_bind_display_metrics")
public func bs_window_bind_display_metrics(_ win: OpaquePointer?, _ metrics: UnsafeMutablePointer<bs_display_metrics_t>?) { if let box = boxFrom(win), let metrics { box.bindDisplayMetrics(metrics) } }
@_cdecl("bs_window_get_metal_layer")
public func bs_window_get_metal_layer(_ win: OpaquePointer?) -> UnsafeMutableRawPointer? { boxFrom(win)?.metalLayerPointer() }
@_cdecl("bs_window_present_iosurface")
public func bs_window_present_iosurface(_ win: OpaquePointer?, _ iosurfaceRef: UnsafeMutableRawPointer?, _ w: UInt32, _ h: UInt32, _ isEdr: UInt32) { boxFrom(win)?.presentIosurface(iosurfaceRef, w: w, h: h, isEdr: isEdr) }
@_cdecl("bs_window_set_hotkey_cb")
public func bs_window_set_hotkey_cb(_ win: OpaquePointer?, _ cb: bs_window_hotkey_cb_t?, _ ctx: UnsafeMutableRawPointer?) { boxFrom(win)?.state.withLock { $0.onHotkey = cb; $0.hotkeyCtx = ctx } }
@_cdecl("bs_window_set_hotkeys")
public func bs_window_set_hotkeys(_ win: OpaquePointer?, _ table: UnsafePointer<bs_window_hotkey_table_t>?) { boxFrom(win)?.state.withLock { bs_win_hotkeys_copy_validated(&$0.hotkeys, table) } }
@_cdecl("bs_window_get_hotkeys")
public func bs_window_get_hotkeys(_ win: OpaquePointer?, _ out: UnsafeMutablePointer<bs_window_hotkey_table_t>?) {
    guard let out else { return }
    if let box = boxFrom(win) { out.pointee = box.state.withLock { $0.hotkeys } } else { bs_win_hotkeys_init_defaults(out) }
}
@_cdecl("bs_window_set_patron_hotkey_cb")
public func bs_window_set_patron_hotkey_cb(_ win: OpaquePointer?, _ cb: bs_window_patron_hotkey_cb_t?, _ ctx: UnsafeMutableRawPointer?) { boxFrom(win)?.state.withLock { $0.onPatronHotkey = cb; $0.patronHotkeyCtx = ctx } }
@_cdecl("bs_window_set_patron_hotkeys")
public func bs_window_set_patron_hotkeys(_ win: OpaquePointer?, _ table: UnsafePointer<bs_window_patron_hotkey_table_t>?) { boxFrom(win)?.state.withLock { bs_win_patron_hotkeys_copy_validated($0.patronHotkeys, table) } }
@_cdecl("bs_window_get_patron_hotkeys")
public func bs_window_get_patron_hotkeys(_ win: OpaquePointer?, _ out: UnsafeMutablePointer<bs_window_patron_hotkey_table_t>?) { guard let out else { return }; if let box = boxFrom(win) { box.state.withLock { bs_win_patron_hotkeys_copy_validated(out, $0.patronHotkeys) } } else { bs_win_patron_hotkeys_init(out) } }

@_cdecl("bs_window_overlay_create")
public func bs_window_overlay_create(_ w: OpaquePointer?, _ d: UnsafePointer<bs_overlay_desc_t>?) -> bs_overlay_id_t { boxFrom(w)?.overlayHost.map { bs_win_ovl_slot_create($0, d) } ?? 0 }
@_cdecl("bs_window_overlay_destroy")
public func bs_window_overlay_destroy(_ w: OpaquePointer?, _ id: bs_overlay_id_t) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_destroy(ovl, id) } }
@_cdecl("bs_window_overlay_get_metal_layer")
public func bs_window_overlay_get_metal_layer(_ w: OpaquePointer?, _ id: bs_overlay_id_t) -> UnsafeMutableRawPointer? { boxFrom(w)?.overlayHost.flatMap { bs_win_ovl_slot_get_metal_layer($0, id) } }
@_cdecl("bs_window_overlay_present_iosurface")
public func bs_window_overlay_present_iosurface(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ s: UnsafeMutableRawPointer?, _ tw: UInt32, _ th: UInt32) -> Int32 { boxFrom(w)?.overlayHost.map { bs_win_ovl_slot_present_iosurface($0, id, s, tw, th) } ?? BS_WINDOW_ERR_INVALID.rawValue }
@_cdecl("bs_window_overlay_update_hud")
public func bs_window_overlay_update_hud(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ sn: UnsafePointer<bs_window_hud_snapshot_t>?) -> Int32 { boxFrom(w)?.overlayHost.map { bs_win_ovl_slot_update_hud($0, id, sn) } ?? BS_WINDOW_ERR_INVALID.rawValue }
@_cdecl("bs_window_overlay_set_visible")
public func bs_window_overlay_set_visible(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ vis: UInt32) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_set_visible(ovl, id, vis) } }
@_cdecl("bs_window_overlay_set_anchor")
public func bs_window_overlay_set_anchor(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ a: UInt32) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_set_anchor(ovl, id, a) } }
@_cdecl("bs_window_overlay_set_custom_rect")
public func bs_window_overlay_set_custom_rect(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ x: Float, _ y: Float, _ rw: Float, _ rh: Float) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_set_custom_rect(ovl, id, x, y, rw, rh) } }
@_cdecl("bs_window_overlay_set_opacity")
public func bs_window_overlay_set_opacity(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ op: Float) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_set_opacity(ovl, id, op) } }
@_cdecl("bs_window_overlay_set_interactive")
public func bs_window_overlay_set_interactive(_ w: OpaquePointer?, _ id: bs_overlay_id_t, _ i: UInt32) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_slot_set_interactive(ovl, id, i) } }
@_cdecl("bs_window_overlay_any_interactive")
public func bs_window_overlay_any_interactive(_ w: OpaquePointer?) -> UInt32 { boxFrom(w)?.overlayHost.map { bs_win_ovl_any_interactive($0) } ?? 0 }
@_cdecl("bs_window_get_picture_rect")
public func bs_window_get_picture_rect(_ w: OpaquePointer?, _ r: UnsafeMutablePointer<bs_window_rect_t>?) { if let ovl = boxFrom(w)?.overlayHost { bs_win_ovl_get_picture_rect(ovl, r) } else if let r { bs_mem_zero(nil, r, UInt64(MemoryLayout<bs_window_rect_t>.size)) } }

@_cdecl("bs_window_notify_present")
public func bs_window_notify_present(_ win: OpaquePointer?, _ flipCount: UInt64) { boxFrom(win)?.notifyPresent(flipCount: flipCount) }
@_cdecl("bs_window_set_fullscreen")
public func bs_window_set_fullscreen(_ win: OpaquePointer?, _ enable: UInt32) { boxFrom(win)?.setFullscreen(enable != 0) }
@_cdecl("bs_window_set_title")
public func bs_window_set_title(_ win: OpaquePointer?, _ title: UnsafePointer<CChar>?) { if let t = title, t[0] != 0 { boxFrom(win)?.setBaseTitle(String(cString: t)) } }
@_cdecl("bs_window_ensure_app_loop")
public func bs_window_ensure_app_loop(_ win: OpaquePointer?) { boxFrom(win)?.ensureAppLoop() }
@_cdecl("bs_window_run_loop")
public func bs_window_run_loop(_ win: OpaquePointer?) {
    autoreleasepool {
        weak let weakBox = boxFrom(win)
        let prevOwns = weakBox?.ownsAppLoop ?? false
        weakBox?.ownsAppLoop = true
        NSApp.run()
        if let b = weakBox { b.ownsAppLoop = prevOwns; b.invalidatePostFlipTimers() }
    }
}

@_cdecl("bs_window_post_quit")
public func bs_window_post_quit(_ win: OpaquePointer?) {
    _ = win
    bs_win_run_main_deferred { bs_win_post_app_stop() }
}

@_cdecl("bs_window_get_gamepad_state")
public func bs_window_get_gamepad_state(_ win: OpaquePointer?, _ playerIndex: UInt32, _ outState: UnsafeMutablePointer<bs_gamepad_state_t>?) -> Int32 {
    boxFrom(win)?.gamepad.map { bs_gamepad_get_state($0, playerIndex, outState) } ?? BS_WINDOW_ERR_INVALID.rawValue
}

@_cdecl("bs_window_set_gamepad_rumble")
public func bs_window_set_gamepad_rumble(_ win: OpaquePointer?, _ playerIndex: UInt32, _ lowFreq: Float, _ highFreq: Float, _ durationMs: UInt32) -> Int32 {
    boxFrom(win)?.gamepad.map { bs_gamepad_set_rumble($0, playerIndex, lowFreq, highFreq, durationMs) } ?? BS_WINDOW_ERR_INVALID.rawValue
}
