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
    init?(initialState: OverlayLockedState) {
        guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<bs_lock_t>.size)) else { return nil }
        value = initialState
        lk = raw.assumingMemoryBound(to: bs_lock_t.self)
    }
    deinit { bs_mem_host_free(nil, lk) }
    func withLock<R>(_ body: (inout OverlayLockedState) -> R) -> R {
        bs_lock_lock(lk); defer { bs_lock_unlock(lk) }; return body(&value)
    }
}

private let kOverlayMaxSlots: Int = Int(BS_WINDOW_MAX_OVERLAYS)
private let kOverlayHudMargin: CGFloat = 10.0

private func anchorWeight(_ anchor: UInt32) -> (fx: CGFloat, fy: CGFloat) {
    let weights: [(UInt32, CGFloat, CGFloat)] = [
        (BS_OVERLAY_ANCHOR_TOP_LEFT.rawValue,     0.0, 1.0),
        (BS_OVERLAY_ANCHOR_TOP_RIGHT.rawValue,    1.0, 1.0),
        (BS_OVERLAY_ANCHOR_BOTTOM_LEFT.rawValue,  0.0, 0.0),
        (BS_OVERLAY_ANCHOR_BOTTOM_RIGHT.rawValue, 1.0, 0.0),
        (BS_OVERLAY_ANCHOR_TOP_CENTER.rawValue,   0.5, 1.0),
        (BS_OVERLAY_ANCHOR_CENTER_RIGHT.rawValue, 1.0, 0.5),
        (BS_OVERLAY_ANCHOR_CENTER_LEFT.rawValue,  0.0, 0.5),
    ]
    for (k, fx, fy) in weights where k == anchor { return (fx, fy) }
    return (0.0, 0.0)
}

private struct SlotLayoutPlan {
    let layer: CALayer
    let frame: CGRect
    let scale: CGFloat
    let drawableSize: CGSize?

    func apply() {
        layer.frame = frame
        layer.contentsScale = scale
        if let ds = drawableSize, let ml = layer as? CAMetalLayer {
            ml.drawableSize = ds
        }
    }
}

private func detachOverlayLayer(_ l: CALayer, kind: UInt32) {
    if kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue, let ml = l as? CAMetalLayer {
        ml.device = nil
    }
    l.contents = nil
    l.removeFromSuperlayer()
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
    var pendingSurf: IOSurfaceRef?
    var presentScheduled: Bool = false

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

    func buildLayoutPlan(pic: CGRect, bounds: CGSize, scale: CGFloat) -> SlotLayoutPlan? {
        guard let layer else { return nil }
        switch kind {
        case BS_OVERLAY_KIND_METAL_LAYER.rawValue:
            let sc = scale > 0.0 ? scale : 1.0
            let w = reqW != 0 ? CGFloat(reqW) : pic.size.width
            let h = reqH != 0 ? CGFloat(reqH) : pic.size.height
            let fr = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            let dw = reqW > 0 ? CGFloat(reqW) : (fr.size.width * sc)
            let dh = reqH > 0 ? CGFloat(reqH) : (fr.size.height * sc)
            let ds: CGSize? = (dw >= 1.0 && dh >= 1.0) ? CGSize(width: dw, height: dh) : nil
            return SlotLayoutPlan(layer: layer, frame: fr, scale: sc, drawableSize: ds)
        case BS_OVERLAY_KIND_IOSURFACE.rawValue:
            let w = reqW != 0 ? CGFloat(reqW) : pic.size.width
            let h = reqH != 0 ? CGFloat(reqH) : pic.size.height
            let fr = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            return SlotLayoutPlan(layer: layer, frame: fr, scale: scale > 0.0 ? scale : 1.0, drawableSize: nil)
        case BS_OVERLAY_KIND_HUD.rawValue:
            let w = hudPtW > 0.0 ? hudPtW : 356.0
            let h = hudPtH > 0.0 ? hudPtH : 196.0
            let fr = resolveRect(pic: pic, bounds: bounds, w: w, h: h)
            return SlotLayoutPlan(layer: layer, frame: fr, scale: scale > 0.0 ? scale : 2.0, drawableSize: nil)
        default:
            return nil
        }
    }

    func takeLayerForDetach() -> (CALayer, UInt32)? {
        guard let l = layer else { return nil }
        layer = nil
        pendingSurf = nil
        presentScheduled = false
        return (l, kind)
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
    var hudCommitScheduled: Bool = false
    var hudCommitSlot: bs_overlay_id_t = 0
    var hudCommitGen: UInt32 = 0
    var hudCommitSurf: IOSurfaceRef?
    var hudCommitPtW: CGFloat = 0.0
    var hudCommitPtH: CGFloat = 0.0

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

    let slots: [OverlaySlot] = (0..<kOverlayMaxSlots).map { _ in OverlaySlot() }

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

    func slot(_ idx: Int) -> OverlaySlot { slots[idx] }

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
        guard let boxLock = BsLocked(initialState: locked) else { return nil }
        let snapBytes = UInt64(MemoryLayout<bs_window_hud_snapshot_t>.size)
        guard let workBuf = bs_mem_host_calloc(nil, 1, snapBytes) else { return nil }
        self.hudWorkSnapBuf = workBuf
        self.onInteractiveChanged = onInteractive
        self.cbCtx = cbCtx
        self.hudQueue = DispatchQueue(label: "com.blacksmith.window.hud", qos: .utility)
        self.state = boxLock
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
            st.hudCommitScheduled = false
            st.hudCommitSurf = nil
            st.gameIoDestroying = true
            st.gameIoScheduled = false
            st.gameIoPendingSurf = nil
            for i in 0..<kOverlayMaxSlots {
                let sl = st.slot(i)
                sl.pendingSurf = nil
                sl.presentScheduled = false
            }
        }
        // Drain any in-flight background HUD raster job cleanly (never waits on Thread 0).
        hudQueue.sync {}
        bs_win_run_main_sync {
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            for i in 0..<kOverlayMaxSlots {
                let pair: (CALayer, UInt32)? = self.state.withLock { st in
                    let sl = st.slot(i)
                    let p = sl.takeLayerForDetach()
                    sl.used = false
                    sl.gen &+= 1
                    return p
                }
                if let (l, k) = pair { detachOverlayLayer(l, kind: k) }
            }
            let gameLayers: (CALayer?, CALayer?) = self.state.withLock { st in
                let gl = st.gameIosurfaceLayer
                st.gameIosurfaceLayer = nil
                let gml = st.gameMetalLayer
                st.gameMetalLayer = nil
                st.rootLayer = nil
                return (gl, gml)
            }
            if let gl = gameLayers.0 {
                gl.contents = nil
                gl.removeFromSuperlayer()
            }
            if let gml = gameLayers.1 { gml.isHidden = false }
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
        let gameLayer: CALayer? = state.withLock { st in
            st.picRect = picRect
            st.viewBounds = viewBounds
            st.backingScale = sc
            return st.gameIosurfaceLayer
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        if let gl = gameLayer {
            gl.frame = picRect
            gl.contentsScale = sc
        }
        for i in 0..<kOverlayMaxSlots {
            let plan: SlotLayoutPlan? = state.withLock { st in
                let sl = st.slot(i)
                guard sl.used && sl.kind < BS_OVERLAY_KIND_COUNT.rawValue else { return nil }
                return sl.buildLayoutPlan(pic: picRect, bounds: viewBounds, scale: sc)
            }
            plan?.apply()
        }
        CATransaction.commit()
    }

    private func drainGameIosurfaceOnMain() {
        let commit: (CALayer, IOSurfaceRef, CALayer?, CALayer?, Bool, Bool)? = state.withLock { st in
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
            return (gl, surf, root, st.gameMetalLayer, needAttach, st.gameIoEdr != 0)
        }
        guard let (gl, surf, root, gml, needAttach, isEdr) = commit else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        if needAttach, let root {
            root.addSublayer(gl)
        }
        if let gml, !gml.isHidden {
            gml.isHidden = true
        }
        let wantRange: CALayer.DynamicRange = isEdr ? .high : .standard
        if gl.preferredDynamicRange != wantRange { gl.preferredDynamicRange = wantRange }
        let wantHeadroom: CGFloat = isEdr ? 2.0 : 0.0
        if gl.contentsHeadroom != wantHeadroom { gl.contentsHeadroom = wantHeadroom }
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

    func slotCreate(kind: UInt32, anchor: UInt32, zOrder: Int32, width: UInt32, height: UInt32, name: String?) -> bs_overlay_id_t {
        guard kind < BS_OVERLAY_KIND_COUNT.rawValue else { return 0 }
        var outId: bs_overlay_id_t = 0
        bs_win_run_main_sync {
            let created: (bs_overlay_id_t, CALayer, CALayer, SlotLayoutPlan?)? = self.state.withLock { st in
                guard st.hostAlive, let root = st.rootLayer else { return nil }
                var freeIdx: Int?
                for i in 0..<kOverlayMaxSlots {
                    if !st.slot(i).used { freeIdx = i; break }
                }
                guard let idx = freeIdx,
                      let layer = makeOverlayLayer(kind: kind, width: width, height: height, scale: st.backingScale)
                else { return nil }

                if let name, !name.isEmpty { layer.name = name }
                layer.zPosition = CGFloat(zOrder > 0 ? zOrder + 2 : 2)
                layer.isHidden = false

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
                sl.pendingSurf = nil
                sl.presentScheduled = false
                sl.layer = layer
                let plan = sl.buildLayoutPlan(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
                return (bs_overlay_id_t(idx + 1), root, layer, plan)
            }
            guard let (slotId, root, layer, plan) = created else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            plan?.apply()
            root.addSublayer(layer)
            CATransaction.commit()
            outId = slotId
        }
        return outId
    }

    func slotDestroy(id: bs_overlay_id_t) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        var fireCb = false
        var any: UInt32 = 0
        bs_win_run_main_sync {
            let r: ((CALayer, UInt32)?, Bool, UInt32) = self.state.withLock { st in
                let sl = st.slot(Int(id - 1))
                guard sl.used else { return (nil, false, 0) }
                let pair = sl.takeLayerForDetach()
                sl.used = false
                sl.gen &+= 1
                sl.interactive = false
                sl.visible = false
                let res = st.recomputeInteractive()
                return (pair, st.hostAlive && res.changed, res.any)
            }
            if let (layer, kind) = r.0 {
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                detachOverlayLayer(layer, kind: kind)
                CATransaction.commit()
                CATransaction.flush()
            }
            fireCb = r.1
            any = r.2
        }
        if fireCb, let cb = onInteractiveChanged {
            cb(cbCtx, any)
        }
    }

    func slotMetalLayerPointer(id: bs_overlay_id_t) -> UnsafeMutableRawPointer? {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return nil }
        return state.withLock { st in
            let sl = st.slot(Int(id - 1))
            guard st.hostAlive, sl.used, sl.kind == BS_OVERLAY_KIND_METAL_LAYER.rawValue, let l = sl.layer else {
                return nil
            }
            return Unmanaged.passUnretained(l).toOpaque()
        }
    }

    func slotPresentIosurface(id: bs_overlay_id_t, surf: IOSurfaceRef, w: UInt32, h: UInt32) -> Int32 {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return BS_WINDOW_ERR_INVALID.rawValue }
        let cap: (gen: UInt32, needSched: Bool)? = state.withLock { st in
            guard st.hostAlive else { return nil }
            let sl = st.slot(Int(id - 1))
            guard sl.used, sl.kind == BS_OVERLAY_KIND_IOSURFACE.rawValue else { return nil }
            if w > 0 { sl.reqW = w }
            if h > 0 { sl.reqH = h }
            sl.pendingSurf = surf
            let needSched = !sl.presentScheduled
            if needSched { sl.presentScheduled = true }
            return (sl.gen, needSched)
        }
        guard let (capGen, needSched) = cap else { return BS_WINDOW_ERR_INVALID.rawValue }
        guard needSched else { return BS_WINDOW_OK.rawValue }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let work: (IOSurfaceRef, SlotLayoutPlan)? = self.state.withLock { st in
                let sl = st.slot(Int(id - 1))
                let s = sl.pendingSurf
                sl.pendingSurf = nil
                sl.presentScheduled = false
                guard st.hostAlive, sl.used, sl.gen == capGen, sl.kind == BS_OVERLAY_KIND_IOSURFACE.rawValue,
                      let s, let plan = sl.buildLayoutPlan(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
                else { return nil }
                return (s, plan)
            }
            guard let (s, plan) = work else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            plan.layer.contents = s
            plan.apply()
            CATransaction.commit()
        }
        return BS_WINDOW_OK.rawValue
    }

    private func commitHudSurfaceOnMain(slotId: bs_overlay_id_t, capGen: UInt32, surf: IOSurfaceRef, ptW: CGFloat, ptH: CGFloat) {
        let needSched: Bool = state.withLock { st in
            guard st.hostAlive, !st.hudDestroying else { return false }
            st.hudCommitSlot = slotId
            st.hudCommitGen = capGen
            st.hudCommitSurf = surf
            st.hudCommitPtW = ptW
            st.hudCommitPtH = ptH
            if !st.hudCommitScheduled {
                st.hudCommitScheduled = true
                return true
            }
            return false
        }
        guard needSched else { return }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let work: (CALayer, IOSurfaceRef, Bool, CGRect, CGFloat)? = self.state.withLock { st in
                let surf = st.hudCommitSurf
                let sid = st.hudCommitSlot
                let cgen = st.hudCommitGen
                let pw = st.hudCommitPtW
                let ph = st.hudCommitPtH
                st.hudCommitSurf = nil
                st.hudCommitScheduled = false
                guard st.hostAlive, !st.hudDestroying, let surf, sid >= 1 && sid <= BS_WINDOW_MAX_OVERLAYS else {
                    return nil
                }
                let sl = st.slot(Int(sid - 1))
                guard sl.used, sl.gen == cgen, sl.kind == BS_OVERLAY_KIND_HUD.rawValue, let layer = sl.layer else {
                    return nil
                }
                var needLayout = false
                var newFrame = CGRect.zero
                var newScale: CGFloat = 2.0
                if sl.hudPtW != pw || sl.hudPtH != ph {
                    sl.hudPtW = pw
                    sl.hudPtH = ph
                    newFrame = sl.resolveRect(pic: st.picRect, bounds: st.viewBounds, w: pw, h: ph)
                    newScale = st.backingScale > 0.0 ? st.backingScale : 2.0
                    needLayout = true
                }
                return (layer, surf, needLayout, newFrame, newScale)
            }
            guard let (layer, surf, needLayout, newFrame, newScale) = work else { return }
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
            let job: (bs_overlay_id_t, UInt32, CGFloat)? = state.withLock { st in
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
        let result: (ok: Bool, needSched: Bool) = state.withLock { st in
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
            guard st.hostAlive else { return nil }
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.visible = visible
            let inter = st.recomputeInteractive()
            return (sl.gen, sl.kind, inter.changed, inter.any)
        }
        guard let (capGen, capKind, changed, any) = res else { return }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let work: (CALayer, Bool)? = self.state.withLock { st in
                guard st.hostAlive else { return nil }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, let layer = sl.layer else { return nil }
                return (layer, !sl.visible)
            }
            guard let (layer, hidden) = work else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer.isHidden = hidden
            CATransaction.commit()
        }
        if changed, let cb = onInteractiveChanged {
            cb(cbCtx, any)
        }
    }

    func slotSetAnchor(id: bs_overlay_id_t, anchor: UInt32) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS, anchor < BS_OVERLAY_ANCHOR_COUNT.rawValue else { return }
        let cap: (UInt32, UInt32)? = state.withLock { st in
            guard st.hostAlive else { return nil }
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.anchor = anchor
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return }
        scheduleSlotRelayout(id: id, capGen: capGen, capKind: capKind)
    }

    func slotSetCustomRect(id: bs_overlay_id_t, x: Float, y: Float, w: Float, h: Float) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS,
              x.isFinite, y.isFinite, w.isFinite, h.isFinite, w > 0.0, h > 0.0
        else { return }
        let cap: (UInt32, UInt32)? = state.withLock { st in
            guard st.hostAlive else { return nil }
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
            let plan: SlotLayoutPlan? = self.state.withLock { st in
                guard st.hostAlive else { return nil }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind else { return nil }
                return sl.buildLayoutPlan(pic: st.picRect, bounds: st.viewBounds, scale: st.backingScale)
            }
            guard let plan else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            plan.apply()
            CATransaction.commit()
        }
    }

    func slotSetOpacity(id: bs_overlay_id_t, opacity raw: Float) {
        guard id >= 1 && id <= BS_WINDOW_MAX_OVERLAYS else { return }
        let op: Float = raw.isFinite ? min(max(raw, 0.0), 1.0) : 1.0
        let cap: (UInt32, UInt32)? = state.withLock { st in
            guard st.hostAlive else { return nil }
            let sl = st.slot(Int(id - 1))
            guard sl.used else { return nil }
            sl.opacity = op
            return (sl.gen, sl.kind)
        }
        guard let (capGen, capKind) = cap else { return }
        bs_win_run_main_async { [weak self] in
            guard let self else { return }
            let work: (CALayer, Float)? = self.state.withLock { st in
                guard st.hostAlive else { return nil }
                let sl = st.slot(Int(id - 1))
                guard sl.used, sl.gen == capGen, sl.kind == capKind, let layer = sl.layer else { return nil }
                return (layer, sl.opacity)
            }
            guard let (layer, opacity) = work else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer.opacity = opacity
            CATransaction.commit()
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
            guard st.hostAlive else { return (false, 0, nil) }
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
                let layer: CALayer? = self.state.withLock { st in
                    guard st.hostAlive else { return nil }
                    let sl = st.slot(Int(id - 1))
                    guard sl.used, sl.gen == capGen, sl.kind == capKind, sl.visible else { return nil }
                    return sl.layer
                }
                guard let layer else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                layer.isHidden = false
                CATransaction.commit()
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
    let nameStr: String? = desc.pointee.name.flatMap { $0[0] != 0 ? String(cString: $0) : nil }
    return obj.slotCreate(
        kind: desc.pointee.kind,
        anchor: desc.pointee.anchor,
        zOrder: desc.pointee.z_order,
        width: desc.pointee.width,
        height: desc.pointee.height,
        name: nameStr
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
