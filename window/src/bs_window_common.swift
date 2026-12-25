/*
 * Blacksmith/window/src/bs_window_common.swift
 * Single-owner AppKit / CFRunLoop marshaling, coordinate conversion, standard
 * NSWindow create/teardown primitives, display-state publisher, and calibrated
 * custom RGBA NSCursor LRU cache shared across window/.
 *
 * ZERO <Metal/Metal.h>, ZERO core/ or forge/ headers, ZERO mutable globals (Gate A6a),
 * ZERO raw libc memory primitives (Gate A21).
 */
import AppKit
import BsWindowC
import CoreFoundation
import CoreGraphics
import Foundation
import QuartzCore

private let kVirtCapW: UInt32 = 7680
private let kVirtCapH: UInt32 = 4320
private let kCursorCacheCap: Int = 8

@_cdecl("bs_win_run_main_deferred")
public func bs_win_run_main_deferred(_ block: (@convention(block) () -> Void)?) {
    guard let block else { return }
    let rl = CFRunLoopGetMain()
    CFRunLoopPerformBlock(rl, CFRunLoopMode.commonModes.rawValue) {
        autoreleasepool {
            block()
        }
    }
    CFRunLoopWakeUp(rl)
}

@_cdecl("bs_win_run_main_loop_entry")
public func bs_win_run_main_loop_entry(_ block: (@convention(block) () -> Void)?) {
    guard let block else { return }
    let rl = CFRunLoopGetMain()
    let timer = CFRunLoopTimerCreateWithHandler(
        kCFAllocatorDefault,
        0.0,
        0.0,
        0,
        CFIndex.max
    ) { _ in
        autoreleasepool {
            block()
        }
    }
    if let timer {
        CFRunLoopAddTimer(rl, timer, CFRunLoopMode.commonModes)
        CFRunLoopWakeUp(rl)
    }
}

@_cdecl("bs_win_run_main_async")
public func bs_win_run_main_async(_ block: (@convention(block) () -> Void)?) {
    guard let block else { return }
    if bs_os_is_main_thread() != 0 {
        autoreleasepool {
            block()
        }
        return
    }
    bs_win_run_main_deferred(block)
}

private struct MainSyncNode {
    var lk: bs_lock_t
    var ww: bs_waitword_t
    var done: Int32
}

private func mainSyncPred(_ raw: UnsafeMutableRawPointer?) -> Int32 {
    guard let raw else { return 1 }
    let lk = raw.advanced(by: MemoryLayout<MainSyncNode>.offset(of: \.lk)!)
        .assumingMemoryBound(to: bs_lock_t.self)
    let donePtr = raw.advanced(by: MemoryLayout<MainSyncNode>.offset(of: \.done)!)
        .assumingMemoryBound(to: Int32.self)
    bs_lock_lock(lk)
    let v = donePtr.pointee
    bs_lock_unlock(lk)
    return v
}

@_cdecl("bs_win_run_main_sync")
public func bs_win_run_main_sync(_ block: (@convention(block) () -> Void)?) {
    guard let block else { return }
    if bs_os_is_main_thread() != 0 {
        autoreleasepool {
            block()
        }
        return
    }
    let rl = CFRunLoopGetMain()
    guard let raw = bs_mem_host_calloc(nil, 1, UInt64(MemoryLayout<MainSyncNode>.size)) else { return }
    let lkOff = MemoryLayout<MainSyncNode>.offset(of: \.lk)!
    let wwOff = MemoryLayout<MainSyncNode>.offset(of: \.ww)!
    let doneOff = MemoryLayout<MainSyncNode>.offset(of: \.done)!
    let lkPtr = raw.advanced(by: lkOff).assumingMemoryBound(to: bs_lock_t.self)
    let wwPtr = raw.advanced(by: wwOff).assumingMemoryBound(to: bs_waitword_t.self)
    let rawAddr = UInt(bitPattern: raw)
    CFRunLoopPerformBlock(rl, CFRunLoopMode.commonModes.rawValue) {
        autoreleasepool {
            block()
        }
        if let p = UnsafeMutableRawPointer(bitPattern: rawAddr) {
            let blkLk = p.advanced(by: lkOff).assumingMemoryBound(to: bs_lock_t.self)
            let blkWw = p.advanced(by: wwOff).assumingMemoryBound(to: bs_waitword_t.self)
            let blkDone = p.advanced(by: doneOff).assumingMemoryBound(to: Int32.self)
            bs_lock_lock(blkLk)
            blkDone.pointee = 1
            bs_waitword_wake_one(blkWw)
            bs_lock_unlock(blkLk)
        }
    }
    CFRunLoopWakeUp(rl)
    let waitRc = bs_waitword_wait(wwPtr, mainSyncPred, raw, UInt32.max)
    bs_lock_lock(lkPtr)
    let finished = raw.advanced(by: doneOff).assumingMemoryBound(to: Int32.self).pointee != 0
    bs_lock_unlock(lkPtr)
    if waitRc == Int32(BS_FUTEX_OK) && finished {
        bs_mem_host_free(nil, raw)
    }
}

@_cdecl("bs_win_post_app_stop")
public func bs_win_post_app_stop() {
    NSApp.stop(nil)
    if let ev = NSEvent.otherEvent(
        with: .applicationDefined,
        location: .zero,
        modifierFlags: [],
        timestamp: 0,
        windowNumber: 0,
        context: nil,
        subtype: 0,
        data1: 0,
        data2: 0
    ) {
        NSApp.postEvent(ev, atStart: true)
    }
}

private func loadBestAppIconImage(atPath path: String) -> NSImage? {
    guard let src = NSImage(contentsOfFile: path) else { return nil }
    var bestRep: NSBitmapImageRep?
    var bestArea = 0
    var bestBpp = 0
    for rep in src.representations {
        guard let bmp = rep as? NSBitmapImageRep else { continue }
        let area = bmp.pixelsWide * bmp.pixelsHigh
        if area > bestArea || (area == bestArea && bmp.bitsPerPixel > bestBpp) {
            bestArea = area
            bestBpp = bmp.bitsPerPixel
            bestRep = bmp
        }
    }
    if let bestRep, bestRep.pixelsWide > 0, bestRep.pixelsHigh > 0 {
        let img = NSImage(size: NSSize(width: CGFloat(bestRep.pixelsWide),
                                       height: CGFloat(bestRep.pixelsHigh)))
        img.addRepresentation(bestRep)
        return img
    }
    return src.representations.isEmpty ? nil : src
}

private func resolveDefaultGameIconPath() -> String? {
    if let env = bs_os_getenv("BLACKSMITH_GAME_ICON_PATH"), env[0] != 0 {
        return String(cString: env)
    }
    if let bid = Bundle.main.bundleIdentifier, bid.hasPrefix("com.blacksmith.game.") {
        if let icns = Bundle.main.path(forResource: "AppIcon", ofType: "icns") { return icns }
        if let ico = Bundle.main.path(forResource: "AppIcon", ofType: "ico") { return ico }
    }
    return nil
}

private func applyAppIconOnMain(_ path: String, force: Bool) -> Bool {
    let app = NSApplication.shared
    let assocKey = UnsafeRawPointer(bitPattern: 0x4253_4943)!
    if !force && objc_getAssociatedObject(app, assocKey) != nil {
        return true
    }
    guard let img = loadBestAppIconImage(atPath: path) else { return false }
    app.applicationIconImage = img
    app.dockTile.display()
    objc_setAssociatedObject(app, assocKey, path as NSString, .OBJC_ASSOCIATION_COPY_NONATOMIC)
    return true
}

@_cdecl("bs_win_activate_regular_app")
public func bs_win_activate_regular_app() {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    if let path = resolveDefaultGameIconPath() {
        _ = applyAppIconOnMain(path, force: false)
    }
}

@_cdecl("bs_window_set_app_icon_path")
public func bs_window_set_app_icon_path(_ iconPath: UnsafePointer<CChar>?) -> Int32 {
    guard let iconPath, iconPath[0] != 0 else { return -1 }
    if bs_os_path_exists(iconPath) == 0 { return -1 }
    let path = String(cString: iconPath)
    if bs_os_is_main_thread() != 0 {
        var ok = false
        autoreleasepool { ok = applyAppIconOnMain(path, force: true) }
        return ok ? 0 : -1
    }
    bs_win_run_main_async {
        _ = applyAppIconOnMain(path, force: true)
    }
    return 0
}

private func clampNonNegInt32(_ v: CGFloat) -> Int32 {
    guard v.isFinite && v > 0.0 else { return 0 }
    return v >= CGFloat(Int32.max) ? Int32.max : Int32(v)
}

@_cdecl("bs_win_client_pos_from_event")
public func bs_win_client_pos_from_event(
    _ view: NSView?,
    _ event: NSEvent?,
    _ ox: UnsafeMutablePointer<Int32>?,
    _ oy: UnsafeMutablePointer<Int32>?
) {
    guard let view, let event else {
        ox?.pointee = 0
        oy?.pointee = 0
        return
    }
    let p = view.convert(event.locationInWindow, from: nil)
    let h = view.bounds.size.height
    ox?.pointee = clampNonNegInt32(p.x)
    oy?.pointee = clampNonNegInt32(h - p.y)
}

@_cdecl("bs_win_create_standard_nswindow")
public func bs_win_create_standard_nswindow(
    _ contentRect: NSRect,
    _ title: NSString?
) -> Unmanaged<NSWindow> {
    let style: NSWindow.StyleMask = [.titled, .closable, .miniaturizable, .resizable]
    let win = NSWindow(contentRect: contentRect, styleMask: style, backing: .buffered, defer: false)
    win.isReleasedWhenClosed = false
    win.acceptsMouseMovedEvents = true
    if let title {
        win.title = title as String
    }
    return Unmanaged.passRetained(win)
}

@_cdecl("bs_win_detach_and_close_nswindow")
public func bs_win_detach_and_close_nswindow(_ window: NSWindow?) {
    guard let window else { return }
    autoreleasepool {
        window.delegate = nil
        window.contentView = nil
        window.orderOut(nil)
        window.close()
    }
}

@_cdecl("bs_win_flush_windowserver")
public func bs_win_flush_windowserver() {
    CATransaction.flush()
    CFRunLoopRunInMode(.defaultMode, 0.01, false)
    CATransaction.flush()
}

@_cdecl("bs_win_query_display_for_screen")
public func bs_win_query_display_for_screen(
    _ sc: NSScreen?,
    _ outId: UnsafeMutablePointer<UInt32>?,
    _ outW: UnsafeMutablePointer<UInt32>?,
    _ outH: UnsafeMutablePointer<UInt32>?,
    _ outHz: UnsafeMutablePointer<UInt32>?
) {
    var did = CGMainDisplayID()
    if let sc, let num = sc.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber {
        did = CGDirectDisplayID(num.uint32Value)
    }
    var w: UInt32 = 1920
    var h: UInt32 = 1080
    var hz: UInt32 = 60
    var gotModeSize = false
    if let mode = CGDisplayCopyDisplayMode(did) {
        let pw = mode.pixelWidth
        let ph = mode.pixelHeight
        let rr = mode.refreshRate
        if pw >= 320 && ph >= 240 {
            w = UInt32(pw)
            h = UInt32(ph)
            gotModeSize = true
        }
        if rr >= 24.0 && rr <= 1000.0 {
            hz = UInt32(rr + 0.5)
        }
    }
    if let sc {
        if hz <= 60 {
            let fps = sc.maximumFramesPerSecond
            if fps >= 24 && fps <= 1000 { hz = UInt32(fps) }
        }
        if !gotModeSize {
            let scale = sc.backingScaleFactor > 0.0 ? sc.backingScaleFactor : 1.0
            let sw = UInt32(max(sc.frame.size.width * scale + 0.5, 0.0))
            let sh = UInt32(max(sc.frame.size.height * scale + 0.5, 0.0))
            if sw >= 320 && sh >= 240 {
                w = sw
                h = sh
            }
        }
    }
    outId?.pointee = UInt32(did)
    outW?.pointee = w
    outH?.pointee = h
    outHz?.pointee = hz
}

@_cdecl("bs_window_query_main_display")
public func bs_window_query_main_display(
    _ outW: UnsafeMutablePointer<UInt32>?,
    _ outH: UnsafeMutablePointer<UInt32>?,
    _ outHz: UnsafeMutablePointer<UInt32>?
) {
    autoreleasepool {
        bs_win_query_display_for_screen(nil, nil, outW, outH, outHz)
    }
}

private func addUniqueMode(
    _ modes: UnsafeMutablePointer<bs_display_mode_desc_t>,
    count: inout UInt32,
    w: UInt32,
    h: UInt32,
    hz rawHz: UInt32,
    maxW: UInt32,
    maxH: UInt32
) {
    guard count < BS_DISPLAY_MAX_MODES else { return }
    guard w >= 640, h >= 480, w <= maxW, h <= maxH else { return }
    let hz = (rawHz >= 24 && rawHz <= 1000) ? rawHz : 60
    let n = Int(count)
    for i in 0..<n {
        if modes[i].w == w && modes[i].h == h && modes[i].hz == hz { return }
    }
    modes[n].w = w
    modes[n].h = h
    modes[n].hz = hz
    count += 1
}

private func modeLess(_ a: bs_display_mode_desc_t, _ b: bs_display_mode_desc_t) -> Bool {
    if a.w != b.w { return a.w < b.w }
    if a.h != b.h { return a.h < b.h }
    return a.hz < b.hz
}

private func sortModes(_ modes: UnsafeMutablePointer<bs_display_mode_desc_t>, count: Int) {
    guard count > 1 else { return }
    for i in 1..<count {
        let key = modes[i]
        var j = i - 1
        while j >= 0 && modeLess(key, modes[j]) {
            modes[j + 1] = modes[j]
            j -= 1
        }
        modes[j + 1] = key
    }
}

private func addStandardModePair(
    _ modes: UnsafeMutablePointer<bs_display_mode_desc_t>,
    count: inout UInt32,
    w: UInt32,
    h: UInt32,
    curHz: UInt32
) {
    addUniqueMode(modes, count: &count, w: w, h: h, hz: curHz, maxW: kVirtCapW, maxH: kVirtCapH)
    if curHz != 60 {
        addUniqueMode(modes, count: &count, w: w, h: h, hz: 60, maxW: kVirtCapW, maxH: kVirtCapH)
    }
}

private func addStandardModes(
    _ modes: UnsafeMutablePointer<bs_display_mode_desc_t>,
    count: inout UInt32,
    curHz: UInt32
) {
    let std: [(UInt32, UInt32)] = [
        (640, 480),   (800, 600),   (1024, 768),  (1280, 720),  (1280, 800),
        (1280, 960),  (1280, 1024), (1366, 768),  (1440, 900),  (1600, 900),
        (1600, 1200), (1680, 1050), (1920, 1080), (1920, 1200), (2560, 1080),
        (2560, 1440), (2560, 1600), (3440, 1440), (3840, 2160),
    ]
    for (w, h) in std {
        addStandardModePair(modes, count: &count, w: w, h: h, curHz: curHz)
    }
}

private func populateGpuName(
    _ filePtr: UnsafeMutablePointer<bs_display_state_file_t>,
    gpuLabel: UnsafePointer<CChar>?
) {
    let gpuRaw = UnsafeMutableRawPointer(filePtr.pointer(to: \.gpu_name)!)
    let bytes = gpuRaw.assumingMemoryBound(to: UInt8.self)
    if let gpuLabel, gpuLabel[0] != 0 {
        var i = 0
        while i < 127 && gpuLabel[i] != 0 {
            bytes[i] = UInt8(bitPattern: gpuLabel[i])
            i += 1
        }
        bytes[i] = 0
        return
    }
    let rc = bs_os_cpu_brand(gpuRaw.assumingMemoryBound(to: CChar.self), 128)
    if rc != 0 || bytes[0] == 0 {
        let fallback = "Apple Silicon"
        var i = 0
        for b in fallback.utf8 {
            bytes[i] = b
            i += 1
        }
        bytes[i] = 0
    }
}

private func writeDisplayStateFileAtomically(
    _ path: UnsafePointer<CChar>,
    raw: UnsafeRawPointer,
    size: Int
) {
    _ = bs_os_write_file_atomic(path, raw, size)
}

@_cdecl("bs_win_publish_display_state_labeled")
public func bs_win_publish_display_state_labeled(
    _ path: UnsafePointer<CChar>?,
    _ metrics: UnsafePointer<bs_display_metrics_t>?,
    _ gpuLabel: UnsafePointer<CChar>?
) {
    guard let path, path[0] != 0, let metrics else { return }
    let fileSize = MemoryLayout<bs_display_state_file_t>.size
    guard let raw = bs_mem_host_calloc(nil, 1, UInt64(fileSize)) else { return }
    defer { bs_mem_host_free(nil, raw) }

    let f = raw.assumingMemoryBound(to: bs_display_state_file_t.self)
    f.pointee.magic = BS_DISPLAY_STATE_MAGIC
    f.pointee.version = BS_DISPLAY_STATE_VER
    let inDid = metrics.pointee.display_id
    let inW = metrics.pointee.display_w
    let inH = metrics.pointee.display_h
    let inHz = metrics.pointee.refresh_hz
    f.pointee.display_w = inW
    f.pointee.display_h = inH
    f.pointee.refresh_hz = inHz
    f.pointee.window_w = metrics.pointee.window_w
    f.pointee.window_h = metrics.pointee.window_h
    f.pointee.vendor_id = 0x106B
    f.pointee.device_id = 0xA010
    populateGpuName(f, gpuLabel: gpuLabel)

    let did: CGDirectDisplayID = (inDid != 0) ? CGDirectDisplayID(inDid) : CGMainDisplayID()
    f.pointee.display_id = UInt32(did)
    let curW: UInt32 = (inW != 0) ? inW : 1920
    let curH: UInt32 = (inH != 0) ? inH : 1080
    let curHz: UInt32 = (inHz != 0) ? inHz : 60

    let opts: [CFString: Any] = [kCGDisplayShowDuplicateLowResolutionModes: kCFBooleanTrue as Any]
    let cgModes = CGDisplayCopyAllDisplayModes(did, opts as CFDictionary)
    var maxW = curW
    var maxH = curH
    if let cgModes {
        let n = CFArrayGetCount(cgModes)
        for i in 0..<n {
            guard let ptr = CFArrayGetValueAtIndex(cgModes, i) else { continue }
            let m = Unmanaged<CGDisplayMode>.fromOpaque(ptr).takeUnretainedValue()
            let pw = UInt32(m.pixelWidth)
            let ph = UInt32(m.pixelHeight)
            if pw > maxW { maxW = pw }
            if ph > maxH { maxH = ph }
        }
    }

    let modesPtr = UnsafeMutableRawPointer(f.pointer(to: \.modes)!)
        .assumingMemoryBound(to: bs_display_mode_desc_t.self)
    var modeCount: UInt32 = 0
    addUniqueMode(modesPtr, count: &modeCount, w: curW, h: curH, hz: curHz, maxW: kVirtCapW, maxH: kVirtCapH)
    addUniqueMode(modesPtr, count: &modeCount, w: maxW, h: maxH, hz: curHz, maxW: kVirtCapW, maxH: kVirtCapH)
    addStandardModes(modesPtr, count: &modeCount, curHz: curHz)

    if let cgModes {
        let n = CFArrayGetCount(cgModes)
        for i in 0..<n {
            guard let ptr = CFArrayGetValueAtIndex(cgModes, i) else { continue }
            let m = Unmanaged<CGDisplayMode>.fromOpaque(ptr).takeUnretainedValue()
            let pw = UInt32(m.pixelWidth)
            let ph = UInt32(m.pixelHeight)
            let lw = UInt32(m.width)
            let lh = UInt32(m.height)
            let rr = m.refreshRate
            let hz: UInt32 = (rr >= 24.0 && rr <= 1000.0) ? UInt32(rr + 0.5) : curHz
            addUniqueMode(modesPtr, count: &modeCount, w: pw, h: ph, hz: hz, maxW: kVirtCapW, maxH: kVirtCapH)
            if lw != pw || lh != ph {
                addUniqueMode(modesPtr, count: &modeCount, w: lw, h: lh, hz: hz, maxW: kVirtCapW, maxH: kVirtCapH)
            }
        }
    }

    sortModes(modesPtr, count: Int(modeCount))
    f.pointee.mode_count = modeCount
    writeDisplayStateFileAtomically(path, raw: raw, size: fileSize)
}

@_cdecl("bs_window_publish_display_state_to_path")
public func bs_window_publish_display_state_to_path(
    _ path: UnsafePointer<CChar>?,
    _ metrics: UnsafePointer<bs_display_metrics_t>?
) {
    bs_win_publish_display_state_labeled(path, metrics, nil)
}

private final class CursorCacheEntry {
    var w: UInt32 = 0
    var h: UInt32 = 0
    var hotX: UInt32 = 0
    var hotY: UInt32 = 0
    var nza: UInt32 = 0
    var lruStamp: UInt64 = 0
    var rgbaBuf: UnsafeMutableRawPointer?
    var rgbaBytes: Int = 0
    var cursor: NSCursor?

    func clearBuffer() {
        if let p = rgbaBuf {
            bs_mem_host_free(nil, p)
            rgbaBuf = nil
            rgbaBytes = 0
        }
    }

    func setBuffer(_ src: UnsafePointer<UInt8>, bytes: Int) -> Bool {
        if rgbaBytes != bytes || rgbaBuf == nil {
            clearBuffer()
            guard let fresh = bs_mem_host_alloc(nil, UInt64(bytes), 16) else { return false }
            rgbaBuf = fresh
            rgbaBytes = bytes
        }
        guard let dst = rgbaBuf else { return false }
        bs_mem_copy(nil, dst, UInt64(bytes), src, UInt64(bytes))
        return true
    }

    deinit {
        cursor = nil
        clearBuffer()
    }
}

private final class CursorCache {
    private let entries: [CursorCacheEntry] = (0..<kCursorCacheCap).map { _ in CursorCacheEntry() }
    private var clock: UInt64 = 0

    private func entry(_ idx: Int) -> CursorCacheEntry { entries[idx] }

    func clearAll() {
        autoreleasepool {
            for i in 0..<kCursorCacheCap {
                let e = entry(i)
                e.cursor = nil
                e.clearBuffer()
            }
        }
    }

    func acquire(
        w: UInt32,
        h: UInt32,
        hotX: UInt32,
        hotY: UInt32,
        nza: UInt32,
        rgba: UnsafePointer<UInt8>,
        need: Int
    ) -> NSCursor? {
        var victim = 0
        var oldest = UInt64.max
        for i in 0..<kCursorCacheCap {
            let e = entry(i)
            if let cur = e.cursor,
               e.w == w, e.h == h, e.hotX == hotX, e.hotY == hotY, e.nza == nza,
               e.rgbaBytes == need, let buf = e.rgbaBuf,
               bs_mem_cmp(buf, rgba, UInt64(need)) == 0
            {
                clock &+= 1
                e.lruStamp = clock
                return cur
            }
            if e.cursor == nil {
                victim = i
                oldest = 0
            } else if e.lruStamp < oldest {
                oldest = e.lruStamp
                victim = i
            }
        }
        guard let built = buildCalibratedCursor(w: w, h: h, hotX: hotX, hotY: hotY, rgba: rgba) else {
            return nil
        }
        let slot = entry(victim)
        if slot.setBuffer(rgba, bytes: need) {
            slot.w = w
            slot.h = h
            slot.hotX = hotX
            slot.hotY = hotY
            slot.nza = nza
            clock &+= 1
            slot.lruStamp = clock
            slot.cursor = built
        }
        return built
    }
}

private func buildCalibratedCursor(
    w: UInt32,
    h: UInt32,
    hotX: UInt32,
    hotY: UInt32,
    rgba: UnsafePointer<UInt8>
) -> NSCursor? {
    guard let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: Int(w),
        pixelsHigh: Int(h),
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .calibratedRGB,
        bytesPerRow: Int(w) * 4,
        bitsPerPixel: 32
    ), let dst = rep.bitmapData else {
        return nil
    }
    let npix = Int(w) * Int(h)
    for i in 0..<npix {
        let base = i * 4
        let a = UInt32(rgba[base + 3])
        dst[base + 0] = UInt8((UInt32(rgba[base + 0]) * a + 127) / 255)
        dst[base + 1] = UInt8((UInt32(rgba[base + 1]) * a + 127) / 255)
        dst[base + 2] = UInt8((UInt32(rgba[base + 2]) * a + 127) / 255)
        dst[base + 3] = UInt8(a)
    }
    let img = NSImage(size: NSSize(width: CGFloat(w), height: CGFloat(h)))
    img.addRepresentation(rep)
    return NSCursor(image: img, hotSpot: NSPoint(x: CGFloat(hotX), y: CGFloat(hotY)))
}

@_cdecl("bs_win_cursor_cache_create")
public func bs_win_cursor_cache_create() -> OpaquePointer? {
    let cache = CursorCache()
    return OpaquePointer(Unmanaged.passRetained(cache).toOpaque())
}

@_cdecl("bs_win_cursor_cache_destroy")
public func bs_win_cursor_cache_destroy(_ cache: OpaquePointer?) {
    guard let cache else { return }
    let c = Unmanaged<CursorCache>.fromOpaque(UnsafeMutableRawPointer(cache)).takeRetainedValue()
    c.clearAll()
}

@_cdecl("bs_win_cursor_cache_acquire")
public func bs_win_cursor_cache_acquire(
    _ cache: OpaquePointer?,
    _ w: UInt32,
    _ h: UInt32,
    _ hotX: UInt32,
    _ hotY: UInt32,
    _ rgba: UnsafePointer<UInt8>?,
    _ rgbaBytes: Int,
    _ outNza: UnsafeMutablePointer<UInt32>?
) -> Unmanaged<NSCursor>? {
    outNza?.pointee = 0
    let need = Int(w) * Int(h) * 4
    guard let rgba, w > 0, h > 0, w <= BS_CURSOR_MAX_DIM, h <= BS_CURSOR_MAX_DIM, rgbaBytes >= need else {
        return nil
    }
    var nza: UInt32 = 0
    let npix = Int(w) * Int(h)
    for i in 0..<npix {
        if rgba[i * 4 + 3] != 0 { nza += 1 }
    }
    outNza?.pointee = nza
    // Shot 77 Invariant 1: Never render a 100%-transparent custom cursor when visible.
    guard nza > 0 else { return nil }

    let effHx = hotX < w ? hotX : (w - 1)
    let effHy = hotY < h ? hotY : (h - 1)
    let cursor: NSCursor?
    if let cache {
        let c = Unmanaged<CursorCache>.fromOpaque(UnsafeMutableRawPointer(cache)).takeUnretainedValue()
        cursor = c.acquire(w: w, h: h, hotX: effHx, hotY: effHy, nza: nza, rgba: rgba, need: need)
    } else {
        cursor = buildCalibratedCursor(w: w, h: h, hotX: effHx, hotY: effHy, rgba: rgba)
    }
    guard let cursor else { return nil }
    return Unmanaged.passRetained(cursor)
}

@_cdecl("bs_win_hotkeys_init_defaults")
public func bs_win_hotkeys_init_defaults(_ out: UnsafeMutablePointer<bs_window_hotkey_table_t>?) {
    guard let out else { return }
    bs_mem_zero(nil, out, UInt64(MemoryLayout<bs_window_hotkey_table_t>.size))
    out.pointee.size = UInt32(MemoryLayout<bs_window_hotkey_table_t>.size)
    let cc = UInt16(BS_WINDOW_MOD_CTRL.rawValue | BS_WINDOW_MOD_CMD.rawValue)
    let ccs = UInt16(BS_WINDOW_MOD_CTRL.rawValue | BS_WINDOW_MOD_CMD.rawValue | BS_WINDOW_MOD_SHIFT.rawValue)
    out.pointee.bindings = (
        bs_window_hotkey_bind_t(keycode: 4, modifiers: cc),
        bs_window_hotkey_bind_t(keycode: 4, modifiers: ccs),
        bs_window_hotkey_bind_t(keycode: 35, modifiers: cc),
        bs_window_hotkey_bind_t(keycode: 37, modifiers: cc),
        bs_window_hotkey_bind_t(keycode: 40, modifiers: cc)
    )
}

@_cdecl("bs_win_hotkeys_copy_validated")
public func bs_win_hotkeys_copy_validated(
    _ dst: UnsafeMutablePointer<bs_window_hotkey_table_t>?,
    _ src: UnsafePointer<bs_window_hotkey_table_t>?
) {
    guard let dst else { return }
    if let src, src.pointee.size == UInt32(MemoryLayout<bs_window_hotkey_table_t>.size) {
        dst.pointee = src.pointee
    } else {
        bs_win_hotkeys_init_defaults(dst)
    }
}

@_cdecl("bs_win_mods_from_nsevent_flags")
public func bs_win_mods_from_nsevent_flags(_ rawFlags: UInt) -> UInt16 {
    let f = NSEvent.ModifierFlags(rawValue: rawFlags)
    var m: UInt16 = 0
    if f.contains(.command) { m |= UInt16(BS_WINDOW_MOD_CMD.rawValue) }
    if f.contains(.control) { m |= UInt16(BS_WINDOW_MOD_CTRL.rawValue) }
    if f.contains(.option) { m |= UInt16(BS_WINDOW_MOD_OPT.rawValue) }
    if f.contains(.shift) { m |= UInt16(BS_WINDOW_MOD_SHIFT.rawValue) }
    return m
}

@_cdecl("bs_win_hotkeys_match")
public func bs_win_hotkeys_match(
    _ table: UnsafePointer<bs_window_hotkey_table_t>?,
    _ keycode: UInt16,
    _ mods: UInt16
) -> UInt32 {
    guard let table, keycode != UInt16(BS_WINDOW_KEYCODE_UNBOUND) else { return 0 }
    let modMask = UInt16(
        BS_WINDOW_MOD_CMD.rawValue | BS_WINDOW_MOD_CTRL.rawValue |
        BS_WINDOW_MOD_OPT.rawValue | BS_WINDOW_MOD_SHIFT.rawValue
    )
    let normMods = mods & modMask
    var tbl = table.pointee
    return withUnsafeBytes(of: &tbl.bindings) { raw -> UInt32 in
        let binds = raw.bindMemory(to: bs_window_hotkey_bind_t.self)
        let n = min(binds.count, Int(BS_WINDOW_HOTKEY_COUNT))
        for i in 0..<n {
            let b = binds[i]
            if b.keycode == UInt16(BS_WINDOW_KEYCODE_UNBOUND) { continue }
            if b.keycode == keycode && (b.modifiers & modMask) == normMods {
                return UInt32(i + 1)
            }
        }
        return 0
    }
}

@_cdecl("bs_win_patron_hotkeys_alloc")
public func bs_win_patron_hotkeys_alloc() -> UnsafeMutableRawPointer? {
    let sz = UInt64(MemoryLayout<bs_window_patron_hotkey_table_t>.size)
    let p = bs_mem_host_calloc(nil, 1, sz)
    bs_win_patron_hotkeys_init(p)
    return p
}

@_cdecl("bs_win_patron_hotkeys_free")
public func bs_win_patron_hotkeys_free(_ table: UnsafeMutableRawPointer?) {
    if let table { bs_mem_host_free(nil, table) }
}

@_cdecl("bs_win_patron_hotkeys_init")
public func bs_win_patron_hotkeys_init(_ out: UnsafeMutableRawPointer?) {
    guard let out else { return }
    let sz = UInt64(MemoryLayout<bs_window_patron_hotkey_table_t>.size)
    bs_mem_zero(nil, out, sz)
    out.storeBytes(of: UInt32(sz), toByteOffset: 0, as: UInt32.self)
}

@_cdecl("bs_win_patron_hotkeys_copy_validated")
public func bs_win_patron_hotkeys_copy_validated(
    _ dst: UnsafeMutableRawPointer?,
    _ src: UnsafeRawPointer?
) {
    guard let dst else { return }
    let sz = UInt64(MemoryLayout<bs_window_patron_hotkey_table_t>.size)
    if let src, src.load(fromByteOffset: 0, as: UInt32.self) == UInt32(sz) {
        _ = bs_mem_copy(nil, dst, sz, src, sz)
        let cnt = dst.load(fromByteOffset: 4, as: UInt32.self)
        if cnt > UInt32(BS_PATRON_HOTKEY_TABLE_MAX) {
            dst.storeBytes(of: UInt32(BS_PATRON_HOTKEY_TABLE_MAX), toByteOffset: 4, as: UInt32.self)
        }
    } else {
        bs_win_patron_hotkeys_init(dst)
    }
}

@_cdecl("bs_win_patron_hotkeys_match")
public func bs_win_patron_hotkeys_match(
    _ table: UnsafeRawPointer?,
    _ keycode: UInt16,
    _ mods: UInt16,
    _ outEv: UnsafeMutablePointer<bs_patron_hotkey_event_t>?
) -> Int32 {
    guard let table, let outEv, keycode != UInt16(BS_WINDOW_KEYCODE_UNBOUND) else { return 0 }
    let modMask = UInt16(
        BS_WINDOW_MOD_CMD.rawValue | BS_WINDOW_MOD_CTRL.rawValue |
        BS_WINDOW_MOD_OPT.rawValue | BS_WINDOW_MOD_SHIFT.rawValue
    )
    let normMods = mods & modMask
    let cntRaw = table.load(fromByteOffset: 4, as: UInt32.self)
    let n = Int(min(cntRaw, UInt32(BS_PATRON_HOTKEY_TABLE_MAX)))
    if n == 0 { return 0 }
    guard let entriesOff = MemoryLayout<bs_window_patron_hotkey_table_t>.offset(of: \.entries) else { return 0 }
    let entriesPtr = table.advanced(by: entriesOff)
        .assumingMemoryBound(to: bs_patron_hotkey_entry_t.self)
    let stemOff = MemoryLayout<bs_patron_hotkey_entry_t>.offset(of: \.patron_stem) ?? 0
    let actOff = MemoryLayout<bs_patron_hotkey_entry_t>.offset(of: \.action_id) ?? 0
    let evStemOff = MemoryLayout<bs_patron_hotkey_event_t>.offset(of: \.patron_stem) ?? 0
    let evActOff = MemoryLayout<bs_patron_hotkey_event_t>.offset(of: \.action_id) ?? 0
    for i in 0..<n {
        let ep = entriesPtr.advanced(by: i)
        let b = ep.pointee.bind
        if b.keycode == UInt16(BS_WINDOW_KEYCODE_UNBOUND) { continue }
        if b.keycode == keycode && (b.modifiers & modMask) == normMods {
            let evSz = UInt64(MemoryLayout<bs_patron_hotkey_event_t>.size)
            bs_mem_zero(nil, outEv, evSz)
            outEv.pointee.size = UInt32(evSz)
            let rawE = UnsafeRawPointer(ep)
            let rawEv = UnsafeMutableRawPointer(outEv)
            _ = bs_mem_copy(nil, rawEv.advanced(by: evStemOff), UInt64(BS_PATRON_HOTKEY_STEM_MAX),
                            rawE.advanced(by: stemOff), UInt64(BS_PATRON_HOTKEY_STEM_MAX))
            _ = bs_mem_copy(nil, rawEv.advanced(by: evActOff), UInt64(BS_PATRON_HOTKEY_ACTION_MAX),
                            rawE.advanced(by: actOff), UInt64(BS_PATRON_HOTKEY_ACTION_MAX))
            return 1
        }
    }
    return 0
}
