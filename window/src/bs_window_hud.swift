/*
 * Blacksmith/window/src/bs_window_hud.swift
 * MSI Afterburner / RTSS-style native Profiler HUD renderer (CoreGraphics + CoreText).
 *
 * Renders directly into a triple-buffered sRGB BGRA8 IOSurfaceRef ring on the dedicated
 * off-thread overlay worker queue — ZERO Metal draw calls, ZERO CGImageRef copies,
 * ZERO DeviceRGB->sRGB vImage conversions on Thread 0, ZERO mutable globals (Gate A6a),
 * and ZERO raw libc memory primitives (Gate A21).
 */
import BsWindowC
import CoreFoundation
import CoreGraphics
import CoreText
import Foundation
import IOSurface

private let kHudRingSlots: Int = 4
private let kHudPadX: CGFloat = 12.0
private let kHudPadY: CGFloat = 10.0
private let kHudWidthPt: CGFloat = 448.0
private let kHudRowH: CGFloat = 26.0
private let kHudSubRowH: CGFloat = 18.5
private let kHudGraphH: CGFloat = 70.0
private let kHudGraphGap: CGFloat = 8.0

private func makeMonoFont(_ ptSize: CGFloat) -> CTFont {
    CTFontCreateWithName("Menlo-Bold" as CFString, ptSize, nil)
}

private func makeSrgbColor(_ cs: CGColorSpace, _ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat) -> CGColor? {
    var comps: (CGFloat, CGFloat, CGFloat, CGFloat) = (r, g, b, a)
    return withUnsafePointer(to: &comps) { ptr in
        ptr.withMemoryRebound(to: CGFloat.self, capacity: 4) { CGColor(colorSpace: cs, components: $0) }
    }
}

private func makeTextAttrs(_ font: CTFont, _ fg: CGColor) -> CFDictionary {
    let dict: [CFString: Any] = [
        kCTFontAttributeName: font,
        kCTForegroundColorAttributeName: fg,
    ]
    return dict as CFDictionary
}

private func readBoundedCString(_ raw: UnsafeRawPointer, maxLen: Int) -> String {
    let bytes = raw.assumingMemoryBound(to: UInt8.self)
    var len = 0
    while len < maxLen && bytes[len] != 0 {
        len += 1
    }
    guard len > 0 else { return "" }
    return String(decoding: UnsafeBufferPointer(start: bytes, count: len), as: UTF8.self)
}

private func clipText(_ s: String, maxChars: Int) -> String {
    s.count <= maxChars ? s : String(s.prefix(maxChars))
}

private func padLeft(_ s: String, width: Int) -> String {
    let pad = width - s.count
    return pad > 0 ? String(repeating: " ", count: pad) + s : s
}

private func fmtUInt(_ v: UInt32, width: Int) -> String {
    padLeft(String(v), width: width)
}

private func fmtFixed0(_ v: Float, width: Int) -> String {
    let clamped = v.isFinite ? min(max(Double(v), -1e12), 1e12) : 0.0
    let rounded = Int64(clamped.rounded())
    return padLeft(String(rounded), width: width)
}

private func fmtFixed1(_ v: Float, width: Int) -> String {
    let clamped = v.isFinite ? min(max(Double(v), -1e11), 1e11) : 0.0
    let tenths = Int64((clamped * 10.0).rounded())
    let sign = tenths < 0 ? "-" : ""
    let mag = tenths < 0 ? -tenths : tenths
    return padLeft("\(sign)\(mag / 10).\(mag % 10)", width: width)
}

private func drawSpan(_ ctx: CGContext, x: CGFloat, y: CGFloat, text: String, attrs: CFDictionary) -> CGFloat {
    guard !text.isEmpty else { return 0.0 }
    guard let asRef = CFAttributedStringCreate(kCFAllocatorDefault, text as CFString, attrs) else { return 0.0 }
    let line = CTLineCreateWithAttributedString(asRef)
    ctx.textMatrix = .identity
    ctx.textPosition = CGPoint(x: x, y: y)
    CTLineDraw(line, ctx)
    return CGFloat(CTLineGetTypographicBounds(line, nil, nil, nil))
}

private func drawValUnit(
    _ ctx: CGContext,
    x: CGFloat,
    y: CGFloat,
    val: String,
    unit: String,
    valAttrs: CFDictionary,
    unitAttrs: CFDictionary
) {
    let w = drawSpan(ctx, x: x, y: y, text: val, attrs: valAttrs)
    if !unit.isEmpty {
        _ = drawSpan(ctx, x: x + w + 3.0, y: y + 4.0, text: unit, attrs: unitAttrs)
    }
}

private final class HudRenderer {
    private let srgbCs: CGColorSpace
    private let colVal: CGColor
    private let attrBigGpu: CFDictionary
    private let attrBigCpu: CFDictionary
    private let attrBigVal: CFDictionary
    private let attrBigApi: CFDictionary
    private let attrBigWhite: CFDictionary
    private let attrUnitVal: CFDictionary
    private let attrUnitWhite: CFDictionary
    private let attrSubMuted: CFDictionary
    private let attrSubWarn: CFDictionary
    private let attrSubApi: CFDictionary
    private let attrTinyMuted: CFDictionary

    private let ringBuf: UnsafeMutablePointer<OpaquePointer?>
    private var ringIdx: Int = 0
    private var ringPxW: Int = 0
    private var ringPxH: Int = 0
    private var ringBpr: Int = 0

    private var bgBuf: UnsafeMutableRawPointer?
    private var bgBytes: Int = 0
    private var bgScale: CGFloat = 0.0
    private var bgUiScale: CGFloat = 0.0

    init?() {
        guard let cs = CGColorSpace(name: CGColorSpace.sRGB) else { return nil }
        let fBig  = makeMonoFont(19.0)
        let fUnit = makeMonoFont(12.5)
        let fSub  = makeMonoFont(13.0)
        let fTiny = makeMonoFont(11.5)
        guard
            let cGpu   = makeSrgbColor(cs, 0.30, 0.90, 0.32, 1.00),
            let cCpu   = makeSrgbColor(cs, 0.24, 0.78, 1.00, 1.00),
            let cVal   = makeSrgbColor(cs, 1.00, 0.62, 0.16, 1.00),
            let cApi   = makeSrgbColor(cs, 1.00, 0.64, 0.68, 1.00),
            let cWhite = makeSrgbColor(cs, 1.00, 1.00, 1.00, 1.00),
            let cMuted = makeSrgbColor(cs, 0.86, 0.88, 0.92, 0.95)
        else { return nil }

        guard let rawRing = bs_mem_host_calloc(nil, UInt64(kHudRingSlots), UInt64(MemoryLayout<OpaquePointer?>.stride)) else {
            return nil
        }
        self.ringBuf       = rawRing.assumingMemoryBound(to: OpaquePointer?.self)
        self.srgbCs        = cs
        self.colVal        = cVal
        self.attrBigGpu    = makeTextAttrs(fBig,  cGpu)
        self.attrBigCpu    = makeTextAttrs(fBig,  cCpu)
        self.attrBigVal    = makeTextAttrs(fBig,  cVal)
        self.attrBigApi    = makeTextAttrs(fBig,  cApi)
        self.attrBigWhite  = makeTextAttrs(fBig,  cWhite)
        self.attrUnitVal   = makeTextAttrs(fUnit, cVal)
        self.attrUnitWhite = makeTextAttrs(fUnit, cWhite)
        self.attrSubMuted  = makeTextAttrs(fSub,  cMuted)
        self.attrSubWarn   = makeTextAttrs(fSub,  cVal)
        self.attrSubApi    = makeTextAttrs(fSub,  cApi)
        self.attrTinyMuted = makeTextAttrs(fTiny, cMuted)
    }

    deinit {
        releaseRing()
        bs_mem_host_free(nil, ringBuf)
    }

    private func releaseBg() {
        if let buf = bgBuf {
            bs_mem_host_free(nil, buf)
            bgBuf = nil
            bgBytes = 0
        }
        bgScale = 0.0
        bgUiScale = 0.0
    }

    private func releaseRing() {
        for i in 0..<kHudRingSlots {
            if let s = ringBuf[i] { bs_mem_iosurface_destroy(s); ringBuf[i] = nil }
        }
        ringPxW = 0
        ringPxH = 0
        ringBpr = 0
        ringIdx = 0
        releaseBg()
    }

    private func ensureRing(pxW: Int, pxH: Int) -> Bool {
        if ringPxW == pxW && ringPxH == pxH && ringBuf[0] != nil { return true }
        releaseRing()
        guard pxW > 0, pxH > 0, pxW <= 4096, pxH <= 4096 else { return false }

        let minBpr = UInt32(pxW * 4)
        var pitch: UInt32 = 0
        for i in 0..<kHudRingSlots {
            guard let surf = bs_mem_iosurface_create(
                nil, UInt32(pxW), UInt32(pxH), UInt32(BS_IOSURF_FMT_BGRA8)
            ) else {
                releaseRing()
                return false
            }
            var slotPitch: UInt32 = 0
            bs_mem_iosurface_get_info(surf, nil, nil, &slotPitch)
            if i == 0 {
                pitch = slotPitch
            }
            if slotPitch < minBpr || slotPitch != pitch {
                bs_mem_iosurface_destroy(surf)
                releaseRing()
                return false
            }
            ringBuf[i] = surf
        }
        guard pitch >= minBpr else {
            releaseRing()
            return false
        }
        ringPxW = pxW
        ringPxH = pxH
        ringBpr = Int(pitch)
        ringIdx = 0
        return true
    }

    private func ensureBg(pxW: Int, pxH: Int, scale: CGFloat, uiScale: CGFloat, baseW: CGFloat, baseH: CGFloat) -> Bool {
        let need = ringBpr * pxH
        if bgBuf != nil && bgBytes == need && bgScale == scale && bgUiScale == uiScale {
            return true
        }
        releaseBg()
        guard let buf = bs_mem_host_calloc(nil, 1, UInt64(need)) else { return false }

        let bitmapInfo = CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.premultipliedFirst.rawValue
        guard let ctx = CGContext(
            data: buf,
            width: pxW,
            height: pxH,
            bitsPerComponent: 8,
            bytesPerRow: ringBpr,
            space: srgbCs,
            bitmapInfo: bitmapInfo
        ) else {
            bs_mem_host_free(nil, buf)
            return false
        }
        ctx.scaleBy(x: scale * uiScale, y: scale * uiScale)
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setAllowsFontSmoothing(false)

        let card = CGRect(x: 0.5, y: 0.5, width: baseW - 1.0, height: baseH - 1.0)
        let cardPath = CGPath(roundedRect: card, cornerWidth: 8.0, cornerHeight: 8.0, transform: nil)
        ctx.addPath(cardPath)
        ctx.setFillColor(red: 0.04, green: 0.05, blue: 0.07, alpha: 0.72)
        ctx.fillPath()
        ctx.addPath(cardPath)
        ctx.setStrokeColor(red: 1.0, green: 1.0, blue: 1.0, alpha: 0.16)
        ctx.setLineWidth(1.0)
        ctx.strokePath()

        let yHdr = baseH - kHudPadY - 15.0
        let yRows = yHdr - kHudSubRowH * 3.0 - 6.0
        _ = drawSpan(ctx, x: kHudPadX, y: yRows, text: "GPU", attrs: attrBigGpu)
        _ = drawSpan(ctx, x: kHudPadX, y: yRows - kHudRowH, text: "CPU", attrs: attrBigCpu)
        _ = drawSpan(ctx, x: kHudPadX, y: yRows - kHudRowH * 2.0, text: "FPS", attrs: attrBigApi)
        let yStat = yRows - kHudRowH * 3.0
        _ = drawSpan(ctx, x: kHudPadX,         y: yStat, text: "AVG", attrs: attrBigWhite)
        _ = drawSpan(ctx, x: kHudPadX + 138.0, y: yStat, text: "1%",  attrs: attrBigCpu)
        _ = drawSpan(ctx, x: kHudPadX + 266.0, y: yStat, text: "MIN", attrs: attrBigApi)

        let gRect = CGRect(x: kHudPadX, y: kHudPadY, width: baseW - kHudPadX * 2.0, height: kHudGraphH)
        ctx.setFillColor(red: 0.0, green: 0.0, blue: 0.0, alpha: 0.64)
        ctx.fill(gRect)
        ctx.setStrokeColor(red: 1.0, green: 1.0, blue: 1.0, alpha: 0.24)
        ctx.setLineWidth(1.0)
        ctx.stroke(gRect)

        bgBuf = buf
        bgBytes = need
        bgScale = scale
        bgUiScale = uiScale
        return true
    }

    private func drawHwHeader(_ ctx: CGContext, snap: UnsafePointer<bs_window_hud_snapshot_t>, yTop: CGFloat) {
        let temperRaw = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.temper_tag)!), maxLen: 64)
        if !temperRaw.isEmpty {
            let attrs = (snap.pointee.temper_overridden != 0) ? attrSubWarn : attrSubMuted
            _ = drawSpan(ctx, x: kHudPadX, y: yTop, text: clipText(temperRaw, maxChars: 54), attrs: attrs)
        } else {
            let gpuRaw = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.gpu_name)!), maxLen: 64)
            let cpuRaw = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.cpu_name)!), maxLen: 64)
            let gpu = gpuRaw.isEmpty ? "Apple GPU" : gpuRaw
            let cpu = cpuRaw.isEmpty ? "Apple Silicon" : cpuRaw
            let hwLine = (gpu == cpu)
                ? clipText(gpu, maxChars: 54)
                : "\(clipText(gpu, maxChars: 25))  |  \(clipText(cpu, maxChars: 25))"
            _ = drawSpan(ctx, x: kHudPadX, y: yTop, text: hwLine, attrs: attrSubMuted)
        }

        let drvRaw = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.driver_tag)!), maxLen: 48)
        let renRaw = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.renderer_tag)!), maxLen: 32)
        let upRaw  = readBoundedCString(UnsafeRawPointer(snap.pointer(to: \.upscaler_tag)!), maxLen: 24)
        let drv = drvRaw.isEmpty ? "Blacksmith \(BS_VER_STRING)" : drvRaw
        let ren = renRaw.isEmpty ? "Blacksmith Core \(BS_VER_STRING)" : renRaw
        let up  = upRaw.isEmpty  ? "Native" : upRaw
        _ = drawSpan(ctx, x: kHudPadX, y: yTop - kHudSubRowH, text: clipText(drv, maxChars: 54), attrs: attrSubApi)
        let rw = snap.pointee.render_w
        let rh = snap.pointee.render_h
        let patronLine = (rw > 0 && rh > 0)
            ? "Running on \(clipText(ren, maxChars: 24))  \(rw)x\(rh)  \(clipText(up, maxChars: 12))"
            : "Running on \(clipText(ren, maxChars: 32))  \(clipText(up, maxChars: 14))"
        _ = drawSpan(ctx, x: kHudPadX, y: yTop - kHudSubRowH * 2.0, text: patronLine, attrs: attrSubMuted)
    }

    private func drawMetricRows(_ ctx: CGContext, snap: UnsafePointer<bs_window_hud_snapshot_t>, yStart: CGFloat) {
        let col1 = kHudPadX + 116.0
        let col2 = kHudPadX + 266.0
        var y = yStart

        let gpuMs = snap.pointee.gpu_ms
        let gpuStr = gpuMs > 0.0 ? fmtFixed1(gpuMs, width: 5) : "  ---"
        drawValUnit(ctx, x: col1, y: y, val: gpuStr, unit: "MS", valAttrs: attrBigVal, unitAttrs: attrUnitVal)
        drawValUnit(ctx, x: col2, y: y, val: fmtUInt(snap.pointee.vram_mb, width: 5), unit: "MB", valAttrs: attrBigVal, unitAttrs: attrUnitVal)
        y -= kHudRowH

        drawValUnit(ctx, x: col1, y: y, val: fmtFixed0(snap.pointee.cpu_pct, width: 5), unit: "%", valAttrs: attrBigVal, unitAttrs: attrUnitVal)
        drawValUnit(ctx, x: col2, y: y, val: fmtUInt(snap.pointee.ram_mb, width: 5), unit: "MB", valAttrs: attrBigVal, unitAttrs: attrUnitVal)
        y -= kHudRowH

        drawValUnit(ctx, x: col1, y: y, val: fmtFixed0(snap.pointee.fps_active, width: 5), unit: "FPS", valAttrs: attrBigWhite, unitAttrs: attrUnitWhite)
        drawValUnit(ctx, x: col2, y: y, val: fmtFixed1(snap.pointee.frame_ms, width: 5), unit: "MS", valAttrs: attrBigVal, unitAttrs: attrUnitVal)
        y -= kHudRowH

        _ = drawSpan(ctx, x: kHudPadX + 54.0,  y: y, text: fmtFixed0(snap.pointee.fps_avg, width: 4),      attrs: attrBigVal)
        _ = drawSpan(ctx, x: kHudPadX + 176.0, y: y, text: fmtFixed0(snap.pointee.fps_1pct_low, width: 4), attrs: attrBigVal)
        _ = drawSpan(ctx, x: kHudPadX + 320.0, y: y, text: fmtFixed0(snap.pointee.fps_min, width: 4),      attrs: attrBigVal)
    }

    private func drawFrametimeGraph(_ ctx: CGContext, snap: UnsafePointer<bs_window_hud_snapshot_t>, rect: CGRect) {
        let maxSamples = Int(BS_HUD_GRAPH_SAMPLES)
        let n = min(Int(snap.pointee.graph_count), maxSamples)
        let graphPtr = UnsafeRawPointer(snap.pointer(to: \.graph_ms)!).assumingMemoryBound(to: Float.self)

        var peak: Float = 16.7
        for i in 0..<n {
            let v = graphPtr[i]
            if v.isFinite && v > peak { peak = v }
        }
        let maxMs: Float = (peak <= 16.7) ? 16.7 : ((peak <= 33.4) ? 33.4 : ((peak <= 50.0) ? 50.0 : 66.7))

        ctx.setStrokeColor(red: 1.0, green: 1.0, blue: 1.0, alpha: 0.16)
        ctx.setLineWidth(0.75)
        ctx.beginPath()
        let ref0: Float = 4.167, ref1: Float = 8.333, ref2: Float = 16.667
        for k in 0..<3 {
            let refVal = (k == 0) ? ref0 : ((k == 1) ? ref1 : ref2)
            if refVal < maxMs * 0.96 {
                let gy = rect.origin.y + CGFloat(refVal / maxMs) * rect.size.height
                ctx.move(to: CGPoint(x: rect.origin.x, y: gy))
                ctx.addLine(to: CGPoint(x: rect.origin.x + rect.size.width, y: gy))
            }
        }
        ctx.strokePath()

        if n >= 2 {
            let step = rect.size.width / CGFloat(maxSamples - 1)
            let x0 = rect.origin.x + CGFloat(maxSamples - n) * step
            ctx.beginPath()
            for i in 0..<n {
                let rawV = graphPtr[i]
                let v = rawV.isFinite ? min(max(rawV, 0.0), maxMs) : 0.0
                let px = x0 + CGFloat(i) * step
                let py = rect.origin.y + 2.0 + CGFloat(v / maxMs) * (rect.size.height - 4.0)
                if i == 0 { ctx.move(to: CGPoint(x: px, y: py)) }
                else      { ctx.addLine(to: CGPoint(x: px, y: py)) }
            }
            ctx.setStrokeColor(colVal)
            ctx.setLineWidth(2.0)
            ctx.setLineJoin(.bevel)
            ctx.setLineCap(.butt)
            ctx.strokePath()
        }

        let scaleLbl = "FRAMETIME \(fmtFixed1(snap.pointee.frame_ms, width: 0))ms (\(fmtFixed0(maxMs, width: 0))ms max)"
        _ = drawSpan(ctx, x: rect.origin.x + 6.0, y: rect.origin.y + rect.size.height - 15.0, text: scaleLbl, attrs: attrTinyMuted)
    }

    func draw(
        snap: UnsafePointer<bs_window_hud_snapshot_t>,
        backingScale: CGFloat,
        outPtW: UnsafeMutablePointer<CGFloat>?,
        outPtH: UnsafeMutablePointer<CGFloat>?
    ) -> IOSurfaceRef? {
        return autoreleasepool {
            let scale: CGFloat = (backingScale >= 1.0 && backingScale <= 4.0) ? backingScale : 2.0
            var uiScale: CGFloat = 1.0
            if scale <= 1.25 && snap.pointee.render_h >= 1300 {
                uiScale = min(max(CGFloat(snap.pointee.render_h) / 1280.0, 1.12), 1.50)
            }
            let baseW = kHudWidthPt
            let baseH = kHudPadY * 2.0 + kHudSubRowH * 3.0 + 6.0 + kHudRowH * 4.0 + kHudGraphGap + kHudGraphH
            let ptW = ceil(baseW * uiScale)
            let ptH = ceil(baseH * uiScale)
            let pxW = Int(ceil(ptW * scale))
            let pxH = Int(ceil(ptH * scale))

            guard ensureRing(pxW: pxW, pxH: pxH),
                  ensureBg(pxW: pxW, pxH: pxH, scale: scale, uiScale: uiScale, baseW: baseW, baseH: baseH),
                  let surf = ringBuf[ringIdx],
                  let bg = bgBuf
            else { return nil }
            ringIdx = (ringIdx + 1) % kHudRingSlots

            var lockPitch: UInt32 = 0
            guard let base = bs_mem_iosurface_lock(surf, 0, &lockPitch) else { return nil }
            defer { bs_mem_iosurface_unlock(surf, 0) }
            guard Int(lockPitch) == ringBpr else { return nil }
            bs_mem_copy(nil, base, UInt64(bgBytes), bg, UInt64(bgBytes))

            let bitmapInfo = CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.premultipliedFirst.rawValue
            guard let ctx = CGContext(
                data: base,
                width: pxW,
                height: pxH,
                bitsPerComponent: 8,
                bytesPerRow: Int(lockPitch),
                space: srgbCs,
                bitmapInfo: bitmapInfo
            ) else { return nil }

            ctx.scaleBy(x: scale * uiScale, y: scale * uiScale)
            ctx.setAllowsAntialiasing(true)
            ctx.setShouldAntialias(true)
            ctx.setAllowsFontSmoothing(false)

            let yHdr = baseH - kHudPadY - 15.0
            drawHwHeader(ctx, snap: snap, yTop: yHdr)
            let yRows = yHdr - kHudSubRowH * 3.0 - 6.0
            drawMetricRows(ctx, snap: snap, yStart: yRows)
            let gRect = CGRect(x: kHudPadX, y: kHudPadY, width: baseW - kHudPadX * 2.0, height: kHudGraphH)
            drawFrametimeGraph(ctx, snap: snap, rect: gRect)

            outPtW?.pointee = ptW
            outPtH?.pointee = ptH
            guard let rawRef = bs_mem_iosurface_ref(surf) else { return nil }
            return Unmanaged<IOSurfaceRef>.fromOpaque(rawRef).takeUnretainedValue()
        }
    }
}

@_cdecl("bs_window_hud_renderer_create")
public func bs_window_hud_renderer_create() -> OpaquePointer? {
    guard let renderer = HudRenderer() else { return nil }
    return OpaquePointer(Unmanaged.passRetained(renderer).toOpaque())
}

@_cdecl("bs_window_hud_renderer_destroy")
public func bs_window_hud_renderer_destroy(_ renderer: OpaquePointer?) {
    guard let renderer else { return }
    Unmanaged<HudRenderer>.fromOpaque(UnsafeMutableRawPointer(renderer)).release()
}

@_cdecl("bs_window_hud_renderer_draw")
public func bs_window_hud_renderer_draw(
    _ renderer: OpaquePointer?,
    _ snap: UnsafePointer<bs_window_hud_snapshot_t>?,
    _ backingScale: CGFloat,
    _ outPtW: UnsafeMutablePointer<CGFloat>?,
    _ outPtH: UnsafeMutablePointer<CGFloat>?
) -> Unmanaged<IOSurfaceRef>? {
    guard let renderer, let snap else { return nil }
    let r = Unmanaged<HudRenderer>.fromOpaque(UnsafeMutableRawPointer(renderer)).takeUnretainedValue()
    guard let surf = r.draw(snap: snap, backingScale: backingScale, outPtW: outPtW, outPtH: outPtH) else {
        return nil
    }
    return Unmanaged.passRetained(surf)
}
