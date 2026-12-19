/*
 * Blacksmith/window/src/bs_window_overlay.swift
 * Sealed, table-driven CoreAnimation Overlay Host & IOSurface Game Scanout Compositor.
 *
 * ZERO <Metal/Metal.h>, ZERO bs_core/forge/Steam headers, ZERO mutable globals (Gate A6a),
 * ZERO raw libc memory primitives (Gate A21), Thread-0 CFRunLoop marshaling via bs_window_common.
 */
import BsWindowC
import CoreGraphics
import Dispatch
import Foundation
import IOSurface
import QuartzCore

private final class BsLocked: @unchecked Sendable {
    private var value: OverlayLockedState
    private let lk: UnsafeMutablePointer<bs_lock_t>
    init(initialState: OverlayLockedState) {
        value = initialState
        lk = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size))!
            .assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout OverlayLockedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
    func withLockUnchecked<R>(_ body: (inout OverlayLockedState) -> R) -> R { withLock(body) }
}

private let kOverlayMaxSlots: Int = Int(BS_WINDOW_MAX_OVERLAYS)
private let kOverlayHudMargin: CGFloat = 10.0

private func anchorWeight(_ anchor: UInt32) -> (fx: CGFloat, fy: CGFloat) {
    switch anchor {
    case BS_OVERLAY_ANCHOR_TOP_LEFT.rawValue:     return (0.0, 1.0)
    case BS_OVERLAY_ANCHOR_TOP_RIGHT.rawValue:    return (1.0, 1.0)
    case BS_OVERLAY_ANCHOR_BOTTOM_LEFT.rawValue:  return (0.0, 0.0)
    case BS_OVERLAY_ANCHOR_BOTTOM_RIGHT.rawValue: return (1.0, 0.0)
    case BS_OVERLAY_ANCHOR_TOP_CENTER.rawValue:   return (0.5, 1.0)
    case BS_OVERLAY_ANCHOR_CENTER_RIGHT.rawValue: return (1.0, 0.5)
    case BS_OVERLAY_ANCHOR_CENTER_LEFT.rawValue:  return (0.0, 0.5)
    default:                                      return (0.0, 0.0)
    }
}

private final class OverlaySlot {
    var used: Bool = false
    var gen: UInt32 = 0
    var kind: UInt32 = 0
    var anchor: UInt32 = 0
    var zOrder: Int32 = 0
    var visible: Bool = false
    var interactive: Bool = false
    var reqW: UInt32 = 0
    var reqH: UInt32 = 0
    var opacity: Float = 1.0
    var hasCustomRect: Bool = false
    var customRect: CGRect = .zero
    var hudPtW: CGFloat = 0.0
    var hudPtH: CGFloat = 0.0
    var layer: CALayer?

    func resolveRect(pic: CGRect, bounds: CGSize, w: CGFloat, h: CGFloat) -> CGRect {
        if anchor == BS_OVERLAY_ANCHOR_CUSTOM_RECT.rawValue && hasCustomRect {
            let x = pic.origin.x + customRect.origin.x
            let y = pic.origin.y + pic.size.height - (customRect.origin.y + customRect.size.height)
            return CGRect(x: floor(x), y: floor(y), width: customRect.size.width, height: customRect.size.height)
        }
        if anchor == BS_OVERLAY_ANCHOR_FULL_PICTURE.rawValue || anchor >= BS_OVERLAY_ANCHOR_COUNT.rawValue {
            return pic
        }
        let bw = bounds.width > 0.0 ? bounds.width : pic.size.width
        let bh = bounds.height > 0.0 ? bounds.height : pic.size.height
        let availX = max(bw - w - 2.0 * kOverlayHudMargin, 0.0)
        let availY = max(bh - h - 2.0 * kOverlayHudMargin, 0.0)
        let wt = anchorWeight(anchor)
        let x = kOverlayHudMargin + wt.fx * availX
        let y = kOverlayHudMargin + wt.fy * availY
        return CGRect(x: floor(x), y: floor(y), width: w, height: h)
    }

    func applyLayout(pic: CGRect, bounds: CGSize, scale: CGFloat) {
        guard let layer else { return }
        switch kind {
        case BS_OVERLAY_KIND_METAL_LAYER.rawValue:
            let sc = scale > 0.0 ? scale : 1.0
            let w = reqW != 0 ? CGFloat(reqW) : pic.size.width
            let h = reqH != 0 ? CGFloat(reqH) : pic.size.height
            let fr = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            layer.frame = fr
            layer.contentsScale = sc
            if let ml = layer as? CAMetalLayer {
                let dw = reqW > 0 ? CGFloat(reqW) : (fr.size.width * sc)
                let dh = reqH > 0 ? CGFloat(reqH) : (fr.size.height * sc)
                if dw >= 1.0 && dh >= 1.0 {
                    ml.drawableSize = CGSize(width: dw, height: dh)
                }
            }
        case BS_OVERLAY_KIND_IOSURFACE.rawValue:
            let w = reqW != 0 ? CGFloat(reqW) : pic.size.width
            let h = reqH != 0 ? CGFloat(reqH) : pic.size.height
            layer.frame = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            layer.contentsScale = scale > 0.0 ? scale : 1.0
        case BS_OVERLAY_KIND_HUD.rawValue:
            let w = hudPtW > 0.0 ? hudPtW : 356.0
            let h = hudPtH > 0.0 ? hudPtH : 196.0
            layer.frame = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            layer.contentsScale = scale > 0.0 ? scale : 2.0
        default:
            break
        }
    }

    func detachLayer() {
        guard let l = layer else { return }
        if kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue, let ml = l as? CAMetalLayer {
            ml.device = nil
        }
        l.contents = nil
        l.removeFromSuperlayer()
        layer = nil
    }
}

private func makeOverlayLayer(kind: UInt32, width: UInt32, height: UInt32, scale: CGFloat) -> CALayer? {
    switch kind {
    case BS_OVERLAY_KIND_METAL_LAYER.rawValue:
        let ml = CAMetalLayer()
        ml.isOpaque = false
        ml.backgroundColor = CGColor.clear
        ml.contentsScale = scale > 0.0 ? scale : 1.0
        ml.contentsGravity = .resize
        ml.maximumDrawableCount = 3
        ml.displaySyncEnabled = true
        if width > 0 && height > 0 {
            ml.drawableSize = CGSize(width: CGFloat(width), height: CGFloat(height))
        }
        return ml
    case BS_OVERLAY_KIND_IOSURFACE.rawValue:
        let l = CALayer()
        l.isOpaque = false
        l.backgroundColor = CGColor.clear
        l.contentsScale = scale > 0.0 ? scale : 1.0
        l.contentsGravity = .resizeAspect
        return l
    case BS_OVERLAY_KIND_HUD.rawValue:
        let l = CALayer()
        l.isOpaque = false
        l.backgroundColor = CGColor.clear
        l.contentsScale = scale > 0.0 ? scale : 2.0
        l.contentsGravity = .resize
        return l
    default:
        return nil
    }
}

private final class OverlayLockedState {
    var hostAlive: Bool = true
    weak var rootLayer: CALayer?
    weak var gameMetalLayer: CALayer?
    var gameIosurfaceLayer: CALayer?

    var hudDestroying: Bool = false
    var hudPending: Bool = false
    var hudScheduled: Bool = false
    var hudPendSlot: bs_overlay_id_t = 0
    var hudPendGen: UInt32 = 0
    var hudPendScale: CGFloat = 2.0
    var hudPendSnapBuf: UnsafeMutableRawPointer?

    var picRect: CGRect = .zero
    var viewBounds: CGSize = .zero
    var backingScale: CGFloat = 2.0

    var hasGameIosurface: Bool = false
    var gameIoW: UInt32 = 0
    var gameIoH: UInt32 = 0
    var gameIoEdr: UInt32 = 0
    var gameIoPendingSurf: IOSurfaceRef?
    var gameIoScheduled: Bool = false
    var gameIoDestroying: Bool = false
    var anyInteractive: UInt32 = 0

    let s0 = OverlaySlot();  let s1 = OverlaySlot();  let s2 = OverlaySlot();  let s3 = OverlaySlot()
    let s4 = OverlaySlot();  let s5 = OverlaySlot();  let s6 = OverlaySlot();  let s7 = OverlaySlot()
    let s8 = OverlaySlot();  let s9 = OverlaySlot();  let s10 = OverlaySlot(); let s11 = OverlaySlot()
    let s12 = OverlaySlot(); let s13 = OverlaySlot(); let s14 = OverlaySlot(); let s15 = OverlaySlot()

    init(rootLayer: CALayer, gameMetalLayer: CALayer?) {
        self.rootLayer = rootLayer
        self.gameMetalLayer = gameMetalLayer
        let sz = UInt64(MemoryLayout<bs_window_hud_snapshot_t>.size)
        self.hudPendSnapBuf = bs_mem_host_calloc(nil, 1, sz)
    }

    deinit {
        if let p = hudPendSnapBuf {
            bs_mem_host_free(nil, p)
            hudPendSnapBuf = nil
        }
    }

    func slot(_ idx: Int) -> OverlaySlot {
        switch idx {
        case 0: return s0;   case 1: return s1;   case 2: return s2;   case 3: return s3
        case 4: return s4;   case 5: return s5;   case 6: return s6;   case 7: return s7
        case 8: return s8;   case 9: return s9;   case 10: return s10; case 11: return s11
        case 12: return s12; case 13: return s13; case 14: return s14; default: return s15
        }
    }

    func recomputeInteractive() -> (changed: Bool, any: UInt32) {
        var mask: UInt32 = 0
        for i in 0..<kOverlayMaxSlots {
            let sl = slot(i)
            if sl.used && sl.visible && sl.interactive {
                mask |= (sl.kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue) ? 1 : 2
            }
        }
        let changed = (mask != anyInteractive)
        anyInteractive = mask
        return (changed, mask)
    }
}

private final class OverlayHost: @unchecked Sendable {
    private let onInteractiveChanged: bs_overlay_interactive_cb_t?
    private let cbCtx: UnsafeMutableRawPointer?
    private let hudQueue: DispatchQueue
    private let state: BsLocked

    // Serial hudQueue-confined state (drained via hudQueue.sync before destroy)
    private var hudRenderer: OpaquePointer?
    private var hudWorkSnapBuf: UnsafeMutableRawPointer?

    init?(rootLayer: CALayer, gameMetalLayer: CALayer?, onInteractive: bs_overlay_interactive_cb_t?, cbCtx: UnsafeMutableRawPointer?) {
        let locked = OverlayLockedState(rootLayer: rootLayer, gameMetalLayer: gameMetalLayer)
        guard locked.hudPendSnapBuf != nil else { return nil }
        let snapBytes = UInt64(MemoryLayout<bs_window_hud_snapshot_t>.size)
        guard let workBuf = bs_mem_host_calloc(nil, 1, snapBytes) else { return nil }
        self.hudWorkSnapBuf = workBuf
        self.onInteractiveChanged = onInteractive
        self.cbCtx = cbCtx
        self.hudQueue = DispatchQueue(label: "com.blacksmith.window.hud", qos: .utility)
        self.state = BsLocked(initialState: locked)
    }

    deinit {
        if let r = hudRenderer {
            bs_window_hud_renderer_destroy(r)
            hudRenderer = nil
        }
        if let p = hudWorkSnapBuf {
            bs_mem_host_free(nil, p)
            hudWorkSnapBuf = nil
        }
    }

    func destroy() {
        state.withLock { st in
            st.hostAlive = false
            st.hudDestroying = true
            st.hudPending = false
            st.gameIoDestroying = true
            st.gameIoScheduled = false
            st.gameIoPendingSurf = nil
        }
        // Drain any in-flight background HUD raster job cleanly (never waits on Thread 0).
        hudQueue.sync {}
        bs_win_run_main_sync {
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            self.state.withLock { st in
                for i in 0..<kOverlayMaxSlots {
                    let sl = st.slot(i)
                    sl.detachLayer()
                    sl.used = false
                    sl.gen &+= 1
                }
                if let gl = st.gameIosurfaceLayer {
                    gl.contents = nil
                    gl.removeFromSuperlayer()
                    st.gameIosurfaceLayer = nil
                }
                if let gml = st.gameMetalLayer {
                    gml.isHidden = false
                    st.gameMetalLayer = nil
                }
                st.rootLayer = nil
            }
            CATransaction.commit()
            CATransaction.flush()
        }
        if let r = hudRenderer {
            bs_window_hud_renderer_destroy(r)
            hudRenderer = nil
        }
    }

    func updateLayout(picRect: CGRect, viewBounds: CGSize, backingScale: CGFloat) {
        let sc = backingScale > 0.0 ? backingScale : 1.0
        state.withLock { st in
            st.picRect = picRect
            st.viewBounds = viewBounds
            st.backingScale = sc
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            if let gl = st.gameIosurfaceLayer {
                gl.frame = picRect
                gl.contentsScale = sc
            }
            for i in 0..<kOverlayMaxSlots {
                let sl = st.slot(i)
                if sl.used && sl.layer != nil && sl.kind < BS_OVERLAY_KIND_COUNT.rawValue {
                    sl.applyLayout(pic: picRect, bounds: viewBounds, scale: sc)
                }
            }
            CATransaction.commit()
        }
    }

    private func drainGameIosurfaceOnMain() {
        let commit: (CALayer, IOSurfaceRef, CALayer?, CALayer?, Bool)? = state.withLockUnchecked { st in
            let surf = st.gameIoPendingSurf
            st.gameIoPendingSurf = nil
            st.gameIoScheduled = false
            guard st.hostAlive, !st.gameIoDestroying, let surf, let root = st.rootLayer else {
                return nil
            }
            var needAttach = false
            let gl: CALayer
            if let existing = st.gameIosurfaceLayer {
                gl = existing
            } else {
                let created = CALayer()
                created.isOpaque = true
                created.backgroundColor = CGColor.black
                created.contentsGravity = .resize
                created.zPosition = 1.0 // Above hidden CAMetalLayer (z=0), below overlays (z>=2)
                created.frame = st.picRect
                created.contentsScale = st.backingScale
                st.gameIosurfaceLayer = created
                gl = created
                needAttach = true
            }
            return (gl, surf, root, st.gameMetalLayer, needAttach)
        }
        guard let (gl, surf, root, gml, needAttach) = commit else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        if needAttach, let root {
            root.addSublayer(gl)
        }
        if let gml, !gml.isHidden {
            gml.isHidden = true
        }
        gl.contents = surf
        CATransaction.commit()
    }

    func presentGameIosurface(_ surf: IOSurfaceRef, w: UInt32, h: UInt32, isEdr: UInt32) {
        let needSched: Bool = state.withLock { st in
            guard !st.gameIoDestroying else { return false }
            st.hasGameIosurface = true
            st.gameIoW = w
            st.gameIoH = h
            st.gameIoEdr = isEdr != 0 ? 1 : 0
            st.gameIoPendingSurf = surf
            if !st.gameIoScheduled {
                st.gameIoScheduled = true
                return true
            }
            return false
        }
        guard needSched else { return }
        bs_win_run_main_async { [weak self] in
            self?.drainGameIosurfaceOnMain()
        }
    }

    func hasGameIosurface() -> (has: Bool, w: UInt32, h: UInt32) {
        state.withLock { ($0.hasGameIosurface, $0.gameIoW, $0.gameIoH) }
    }

    func slotCreate(kind: UInt32, anchor: UInt32, zOrder: Int32, width: UInt32, height: UInt32) -> bs_overlay_id_t {
        guard kind < BS_OVERLAY_KIND_COUNT.rawValue else { return 0 }
        var outId: bs_overlay_id_t = 0
        bs_win_run_main_sync {
            outId = self.state.withLock { st -> bs_overlay_id_t in
                guard let root = st.rootLayer else { return 0 }
                var freeIdx: Int?
                for i in 0..<kOverlayMaxSlots {
                    if !st.slot(i).used { freeIdx = i; break }
                }
                guard let idx = freeIdx,
                      let layer = makeOverlayLayer(kind: kind, width: width, height: height, scale: st.backingScale)
                else { return 0 }

                let sl = st.slot(idx)
                sl.gen &+= 1
                sl.used = true
                sl.kind = kind
                sl.anchor = anchor
                sl.zOrder = zOrder
                sl.visible = true
                sl.interactive = false
                sl.reqW = width
                sl.reqH = height
                sl.opacity = 1.0
                sl.hasCustomRect = false
                sl.customRect = .zero
                sl.hudPtW = 0.0
                sl.hudPtH = 0.0
                sl.layer = layer

                CATransaction.begin()
                CATransaction.setDisableActions(true)
                layer.zPosition = CGFloat(zOrder > 0 ? zOrder + 2 : 2)
                layer.isHidden = false
                sl.applyLayout(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
                root.addSublayer(layer)
                CATransaction.commit()
                return bs_overlay_id_t(idx + 1)
            }
        }
        return outId
    }

    func slotDestroy(id: bs_overlay_id_t) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        var changed = false
        var any: UInt32 = 0
        bs_win_run_main_sync {
            let r: (didClear: Bool, changed: Bool, any: UInt32) = self.state.withLock { st in
                let sl = st.slot(Int(id - 1))
                guard sl.used else { return (false, false, 0) }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                sl.detachLayer()
                CATransaction.commit()
                sl.used = false
                sl.gen &+= 1
                sl.interactive = false
                sl.visible = false
                let res = st.recomputeInteractive()
                return (true, res.changed, res.any)
            }
            changed = r.changed
            any = r.any
            if r.didClear { CATransaction.flush() }
        }
        if changed, let cb = onInteractiveChanged {
            cb(cbCtx, any)
        }
    }

    func slotMetalLayerPointer(id: bs_overlay_id_t) -> UnsafeMutableRawPointer? {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return nil }
        return state.withLockUnchecked { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used, sl.kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue, let l = sl.layer else {
                return nil
            }
            return Unmanaged.passUnretained(l).toOpaque()
        }
    }

    func slotPresentIosurface(id: bs_overlay_id_t, surf: IOSurfaceRef, w: UInt32, h: UInt32) -> Int32 {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return BS_WINDOW_ERR_INVALID.rawValue }
        let cap: (gen: UInt32, kind: UInt32)? = state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used, sl.kind == BS_OVERLAY_KIND_IOSURFACE.rawValue else { return nil }
            if w > 0 { sl.reqW = w }
            if h > 0 { sl.reqH = h }
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return BS_WINDOW_ERR_INVALID.rawValue }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            self.state.withLock { st in
                guard st.hostAlive else { return }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, let layer = sl.layer else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                layer.contents = surf
                sl.applyLayout(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
                CATransaction.commit()
            }
        }
        return BS_WINDOW_OK.rawValue
    }

    private func commitHudSurfaceOnMain(slotId: bs_overlay_id_t, capGen: UInt32, surf: IOSurfaceRef, ptW: CGFloat, ptH: CGFloat) {
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let work: (CALayer, Bool, CGRect, CGFloat)? = self.state.withLockUnchecked { st in
                guard st.hostAlive, !st.hudDestroying else { return nil }
                let sl = st.slot(Int(slotId - 1))
                guard sl.used, sl.gen == capGen, sl.kind == BS_OVERLAY_KIND_HUD.rawValue, let layer = sl.layer else {
                    return nil
                }
                var needLayout = false
                var newFrame = CGRect.zero
                var newScale: CGFloat = 2.0
                if sl.hudPtW != ptW || sl.hudPtH != ptH {
                    sl.hudPtW = ptW
                    sl.hudPtH = ptH
                    newFrame = sl.resolveRect(pic: st.picRect, bounds: st.viewBounds, w: ptW, h: ptH)
                    newScale = st.backingScale > 0.0 ? st.backingScale : 2.0
                    needLayout = true
                }
                return (layer, needLayout, newFrame, newScale)
            }
            guard let (layer, needLayout, newFrame, newScale) = work else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer.contents = surf
            if needLayout {
                layer.frame = newFrame
                layer.contentsScale = newScale
            }
            CATransaction.commit()
        }
    }

    private func drainHudWorker() {
        guard let workBuf = hudWorkSnapBuf else { return }
        let snapBytes = UInt64(MemoryLayout<bs_window_hud_snapshot_t>.size)
        while true {
            let job: (bs_overlay_id_t, UInt32, CGFloat)? = state.withLockUnchecked { st in
                guard st.hostAlive, !st.hudDestroying, st.hudPending, let pendBuf = st.hudPendSnapBuf else {
                    st.hudPending = false
                    st.hudScheduled = false
                    return nil
                }
                bs_mem_copy(nil, workBuf, snapBytes, pendBuf, snapBytes)
                let slotId = st.hudPendSlot
                let capGen = st.hudPendGen
                let scale = st.hudPendScale
                st.hudPending = false
                if slotId >= 1 && slotId <= BS_WINDOW_MAX_OVERLAYS {
                    let sl = st.slot(Int(slotId - 1))
                    if sl.used && sl.gen == capGen && sl.kind == BS_OVERLAY_KIND_HUD.rawValue {
                        return (slotId, capGen, scale)
                    }
                }
                return (0, 0, scale)
            }
            guard let (slotId, capGen, scale) = job else { return }
            if slotId == 0 { continue }

            if hudRenderer == nil {
                hudRenderer = bs_window_hud_renderer_create()
                if hudRenderer == nil { continue }
            }
            var ptW: CGFloat = 0.0
            var ptH: CGFloat = 0.0
            let snapPtr = workBuf.assumingMemoryBound(to: bs_window_hud_snapshot_t.self)
            guard let unmanagedSurf = bs_window_hud_renderer_draw(hudRenderer, snapPtr, scale, &ptW, &ptH) else {
                continue
            }
            let surf = unmanagedSurf.takeRetainedValue()
            if state.withLock({ $0.hostAlive && !$0.hudDestroying }) {
                commitHudSurfaceOnMain(slotId: slotId, capGen: capGen, surf: surf, ptW: ptW, ptH: ptH)
            }
        }
    }

    func slotUpdateHud(id: bs_overlay_id_t, snap: UnsafePointer<bs_window_hud_snapshot_t>) -> Int32 {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return BS_WINDOW_ERR_INVALID.rawValue }
        let snapBytes = UInt64(MemoryLayout<bs_window_hud_snapshot_t>.size)
        let result: (ok: Bool, needSched: Bool) = state.withLockUnchecked { st in
            let sl = st.slot(Int(id - 1))
            guard st.hostAlive, !st.hudDestroying, sl.used, sl.kind == BS_OVERLAY_KIND_HUD.rawValue,
                  let pendBuf = st.hudPendSnapBuf
            else { return (false, false) }
            bs_mem_copy(nil, pendBuf, snapBytes, snap, snapBytes)
            st.hudPendSlot = id
            st.hudPendGen = sl.gen
            st.hudPendScale = st.backingScale
            st.hudPending = true
            if !st.hudScheduled {
                st.hudScheduled = true
                return (true, true)
            }
            return (true, false)
        }
        guard result.ok else { return BS_WINDOW_ERR_INVALID.rawValue }
        if result.needSched {
            hudQueue.async { [weak self] in
                self?.drainHudWorker()
            }
        }
        return BS_WINDOW_OK.rawValue
    }

    func slotSetVisible(id: bs_overlay_id_t, visible: Bool) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        let res: (capGen: UInt32, capKind: UInt32, changed: Bool, any: UInt32)? = state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.visible = visible
            let inter = st.recomputeInteractive()
            return (sl.gen, sl.kind, inter.changed, inter.any)
        }
        guard let (capGen, capKind, changed, any) = res else { return }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            self.state.withLock { st in
                guard st.hostAlive else { return }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, let layer = sl.layer else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                layer.isHidden = !sl.visible
                CATransaction.commit()
            }
        }
        if changed, let cb = onInteractiveChanged {
            cb(cbCtx, any)
        }
    }

    func slotSetAnchor(id: bs_overlay_id_t, anchor: UInt32) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS, anchor < BS_OVERLAY_ANCHOR_COUNT.rawValue else { return }
        let cap: (UInt32, UInt32)? = state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.anchor = anchor
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return }
        scheduleSlotRelayout(id: id, capGen: capGen, capKind: capKind)
    }

    func slotSetCustomRect(id: bs_overlay_id_t, x: Float, y: Float, w: Float, h: Float) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS, w > 0.0, h > 0.0 else { return }
        let cap: (UInt32, UInt32)? = state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.anchor = BS_OVERLAY_ANCHOR_CUSTOM_RECT.rawValue
            sl.hasCustomRect = true
            sl.customRect = CGRect(x: CGFloat(x), y: CGFloat(y), width: CGFloat(w), height: CGFloat(h))
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return }
        scheduleSlotRelayout(id: id, capGen: capGen, capKind: capKind)
    }

    private func scheduleSlotRelayout(id: bs_overlay_id_t, capGen: UInt32, capKind: UInt32) {
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            self.state.withLock { st in
                guard st.hostAlive else { return }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, sl.layer != nil else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                sl.applyLayout(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
                CATransaction.commit()
            }
        }
    }

    func slotSetOpacity(id: bs_overlay_id_t, opacity raw: Float) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        let op = min(max(raw, 0.0), 1.0)
        let cap: (UInt32, UInt32)? = state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.opacity = op
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            self.state.withLock { st in
                guard st.hostAlive else { return }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, let layer = sl.layer else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                layer.opacity = sl.opacity
                CATransaction.commit()
            }
        }
    }

    func fillPictureRect(_ out: UnsafeMutablePointer<bs_window_rect_t>) {
        let snap = state.withLock { ($0.picRect, $0.viewBounds, $0.backingScale) }
        let pic = snap.0
        let vb = snap.1
        let sc = snap.2
        let vh = vb.height
        out.pointee.x = Float(pic.origin.x)
        out.pointee.y = Float(vh > 0.0 ? (vh - (pic.origin.y + pic.size.height)) : 0.0)
        out.pointee.w = Float(pic.size.width)
        out.pointee.h = Float(pic.size.height)
        out.pointee.backing_scale = Float(sc)
        out.pointee.view_w = UInt32(vb.width > 0.0 ? vb.width : 0.0)
        out.pointee.view_h = UInt32(vh > 0.0 ? vh : 0.0)
    }

    func slotSetInteractive(id: bs_overlay_id_t, interactive: Bool) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        let res = state.withLock { st -> (changed: Bool, any: UInt32, unhide: (UInt32, UInt32)?) in
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return (false, 0, nil) }
            sl.interactive = interactive
            var unhide: (UInt32, UInt32)?
            if sl.interactive && sl.kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue && !sl.visible {
                sl.visible = true
                unhide = (sl.gen, sl.kind)
            }
            let inter = st.recomputeInteractive()
            return (inter.changed, inter.any, unhide)
        }
        if let (capGen, capKind) = res.unhide {
            bs_win_run_main_async { [weak self] in
                guard let self else { return }
                self.state.withLock { st in
                    guard st.hostAlive else { return }
                    let sl = st.slot(Int(id - 1))
                    guard sl.used, sl.gen == capGen, sl.kind == capKind, sl.visible, let layer = sl.layer else {
                        return
                    }
                    CATransaction.begin()
                    CATransaction.setDisableActions(true)
                    layer.isHidden = false
                    CATransaction.commit()
                }
            }
        }
        if res.changed, let cb = onInteractiveChanged {
            cb(cbCtx, res.any)
        }
    }

    func anyInteractive() -> UInt32 {
        state.withLock { $0.anyInteractive }
    }

    func firstMetalId() -> bs_overlay_id_t {
        state.withLock { st in
            for i in 0..<kOverlayMaxSlots {
                let sl = st.slot(i)
                if sl.used && sl.kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue {
                    return bs_overlay_id_t(i + 1)
                }
            }
            return 0
        }
    }

    func clearInteractiveSilent() {
        state.withLock { st in
            for i in 0..<kOverlayMaxSlots {
                st.slot(i).interactive = false
            }
            st.anyInteractive = 0
        }
    }
}

@_cdecl("bs_win_ovl_create")
public func bs_win_ovl_create(_ deps: UnsafePointer<bs_window_overlay_deps_t>?) -> OpaquePointer? {
    guard let deps, let rootRaw = deps.pointee.root_layer else { return nil }
    let rootLayer = Unmanaged<CALayer>.fromOpaque(rootRaw).takeUnretainedValue()
    let gameMetalLayer: CALayer? = deps.pointee.game_metal_layer.map {
        Unmanaged<CALayer>.fromOpaque($0).takeUnretainedValue()
    }
    guard let host = OverlayHost(
        rootLayer: rootLayer,
        gameMetalLayer: gameMetalLayer,
        onInteractive: deps.pointee.on_interactive_changed,
        cbCtx: deps.pointee.cb_ctx
    ) else { return nil }
    return OpaquePointer(Unmanaged.passRetained(host).toOpaque())
}

@_cdecl("bs_win_ovl_destroy")
public func bs_win_ovl_destroy(_ host: OpaquePointer?) {
    guard let host else { return }
    let h = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeRetainedValue()
    h.destroy()
}

@_cdecl("bs_win_ovl_update_layout")
public func bs_win_ovl_update_layout(
    _ host: OpaquePointer?,
    _ picRect: CGRect,
    _ viewBounds: CGSize,
    _ backingScale: CGFloat
) {
    guard let host else { return }
    let h = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    h.updateLayout(picRect: picRect, viewBounds: viewBounds, backingScale: backingScale)
}

@_cdecl("bs_win_ovl_present_game_iosurface")
public func bs_win_ovl_present_game_iosurface(
    _ host: OpaquePointer?,
    _ iosurfaceRef: UnsafeMutableRawPointer?,
    _ w: UInt32,
    _ h: UInt32,
    _ isEdr: UInt32
) {
    guard let host, let iosurfaceRef, w > 0, h > 0 else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    let surf = Unmanaged<IOSurfaceRef>.fromOpaque(iosurfaceRef).takeUnretainedValue()
    obj.presentGameIosurface(surf, w: w, h: h, isEdr: isEdr)
}

@_cdecl("bs_win_ovl_has_game_iosurface")
public func bs_win_ovl_has_game_iosurface(
    _ host: OpaquePointer?,
    _ outW: UnsafeMutablePointer<UInt32>?,
    _ outH: UnsafeMutablePointer<UInt32>?
) -> Int32 {
    guard let host else { return 0 }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    let res = obj.hasGameIosurface()
    if res.has {
        outW?.pointee = res.w
        outH?.pointee = res.h
    }
    return res.has ? 1 : 0
}

@_cdecl("bs_win_ovl_slot_create")
public func bs_win_ovl_slot_create(
    _ host: OpaquePointer?,
    _ desc: UnsafePointer<bs_overlay_desc_t>?
) -> bs_overlay_id_t {
    guard let host, let desc else { return 0 }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    return obj.slotCreate(
        kind: desc.pointee.kind,
        anchor: desc.pointee.anchor,
        zOrder: desc.pointee.z_order,
        width: desc.pointee.width,
        height: desc.pointee.height
    )
}

@_cdecl("bs_win_ovl_slot_destroy")
public func bs_win_ovl_slot_destroy(_ host: OpaquePointer?, _ id: bs_overlay_id_t) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotDestroy(id: id)
}

@_cdecl("bs_win_ovl_slot_get_metal_layer")
public func bs_win_ovl_slot_get_metal_layer(
    _ host: OpaquePointer?,
    _ id: bs_overlay_id_t
) -> UnsafeMutableRawPointer? {
    guard let host else { return nil }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    return obj.slotMetalLayerPointer(id: id)
}

@_cdecl("bs_win_ovl_slot_present_iosurface")
public func bs_win_ovl_slot_present_iosurface(
    _ host: OpaquePointer?,
    _ slotId: bs_overlay_id_t,
    _ iosurfaceRef: UnsafeMutableRawPointer?,
    _ w: UInt32,
    _ h: UInt32
) -> Int32 {
    guard let host, let iosurfaceRef else { return BS_WINDOW_ERR_INVALID.rawValue }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    let surf = Unmanaged<IOSurfaceRef>.fromOpaque(iosurfaceRef).takeUnretainedValue()
    return obj.slotPresentIosurface(id: slotId, surf: surf, w: w, h: h)
}

@_cdecl("bs_win_ovl_slot_update_hud")
public func bs_win_ovl_slot_update_hud(
    _ host: OpaquePointer?,
    _ slotId: bs_overlay_id_t,
    _ snap: UnsafePointer<bs_window_hud_snapshot_t>?
) -> Int32 {
    guard let host, let snap else { return BS_WINDOW_ERR_INVALID.rawValue }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    return obj.slotUpdateHud(id: slotId, snap: snap)
}

@_cdecl("bs_win_ovl_slot_set_visible")
public func bs_win_ovl_slot_set_visible(_ host: OpaquePointer?, _ id: bs_overlay_id_t, _ visible: UInt32) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotSetVisible(id: id, visible: visible != 0)
}

@_cdecl("bs_win_ovl_slot_set_anchor")
public func bs_win_ovl_slot_set_anchor(_ host: OpaquePointer?, _ slotId: bs_overlay_id_t, _ anchor: UInt32) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotSetAnchor(id: slotId, anchor: anchor)
}

@_cdecl("bs_win_ovl_slot_set_custom_rect")
public func bs_win_ovl_slot_set_custom_rect(
    _ host: OpaquePointer?,
    _ slotId: bs_overlay_id_t,
    _ x: Float,
    _ y: Float,
    _ w: Float,
    _ h: Float
) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotSetCustomRect(id: slotId, x: x, y: y, w: w, h: h)
}

@_cdecl("bs_win_ovl_slot_set_opacity")
public func bs_win_ovl_slot_set_opacity(_ host: OpaquePointer?, _ slotId: bs_overlay_id_t, _ opacity: Float) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotSetOpacity(id: slotId, opacity: opacity)
}

@_cdecl("bs_win_ovl_slot_set_interactive")
public func bs_win_ovl_slot_set_interactive(_ host: OpaquePointer?, _ id: bs_overlay_id_t, _ interactive: UInt32) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.slotSetInteractive(id: id, interactive: interactive != 0)
}

@_cdecl("bs_win_ovl_any_interactive")
public func bs_win_ovl_any_interactive(_ host: OpaquePointer?) -> UInt32 {
    guard let host else { return 0 }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    return obj.anyInteractive()
}

@_cdecl("bs_win_ovl_get_picture_rect")
public func bs_win_ovl_get_picture_rect(
    _ host: OpaquePointer?,
    _ outRect: UnsafeMutablePointer<bs_window_rect_t>?
) {
    guard let outRect else { return }
    bs_mem_zero(nil, outRect, UInt64(MemoryLayout<bs_window_rect_t>.size))
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.fillPictureRect(outRect)
}

@_cdecl("bs_win_ovl_first_metal_id")
public func bs_win_ovl_first_metal_id(_ host: OpaquePointer?) -> bs_overlay_id_t {
    guard let host else { return 0 }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    return obj.firstMetalId()
}

@_cdecl("bs_win_ovl_clear_interactive_silent")
public func bs_win_ovl_clear_interactive_silent(_ host: OpaquePointer?) {
    guard let host else { return }
    let obj = Unmanaged<OverlayHost>.fromOpaque(UnsafeMutableRawPointer(host)).takeUnretainedValue()
    obj.clearInteractiveSilent()
}
