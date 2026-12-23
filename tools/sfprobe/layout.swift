// layout.swift - macbox/sf_layout.h seen from Swift: how a file picker
// written in Swift reads an application's customised dialog, and the test
// that it can. Run on macOS: make -C desktop test-swift
//
// (C) 2026 apple-linux project, GPL v2 or later.

import CoreGraphics
import Foundation

/// One of the application's own items, as a picker's view code wants it
struct Item {
    enum Kind: Equatable {
        case check(on: Bool), radio(on: Bool), text, line
        case popup(items: [MenuItem], selected: Int)    // selected: from 1, 0 none
    }
    struct MenuItem: Equatable { var title: String, enabled: Bool, divider: Bool }
    var number: Int             // what a hit names
    var frame: CGRect
    var title: String
    var enabled: Bool
    var kind: Kind
}

/// The application's items, or nothing if the Mac's layout holds none that
/// can be drawn
func items(of raw: sfl_layout) -> [Item] {
    var layout = raw
    sfl_clean(&layout)          // it comes from the Mac: never use it before this
    return withUnsafePointer(to: &layout) { l in
        (0..<Int32(l.pointee.nitems)).compactMap { i in
            guard let x = sfl_item_at(l, i) else { return nil }
            let r = x.pointee.r
            let kind: Item.Kind
            switch Int(x.pointee.kind) {
            case SFL_CHECK: kind = .check(on: x.pointee.value != 0)
            case SFL_RADIO: kind = .radio(on: x.pointee.value != 0)
            case SFL_TEXT: kind = .text
            case SFL_LINE: kind = .line
            case SFL_POPUP:
                let menu = (0..<Int32(x.pointee.nmenu)).map { k in
                    Item.MenuItem(title: String(cString: sfl_menu_text(l, x, k + 1)),
                                  enabled: sfl_menu_enabled(l, x, k + 1) != 0,
                                  divider: sfl_menu_divider(l, x, k + 1) != 0)
                }
                kind = .popup(items: menu, selected: Int(x.pointee.value))
            default: return nil
            }
            let frame = CGRect(x: Double(r.left), y: Double(r.top),
                               width: Double(r.right) - Double(r.left), height: Double(r.bottom) - Double(r.top))
            let on = Int(x.pointee.flags) & SFL_DISABLED == 0
            return Item(number: Int(x.pointee.number), frame: frame,
                        title: String(cString: sfl_item_text(x)), enabled: on, kind: kind)
        }
    }
}

// ---------------------------------------------------------------- the test

func set<T>(_ field: inout T, _ bytes: [UInt8]) {
    withUnsafeMutableBytes(of: &field) { $0.copyBytes(from: bytes.prefix($0.count)) }
}

func check(_ ok: Bool, _ what: String) {
    print(ok ? "PASS:" : "FAIL:", what)
    if !ok { exit(1) }
}

func item(_ kind: Int, _ number: UInt16, _ r: (Int16, Int16, Int16, Int16), _ text: String) -> sfl_item {
    var x = sfl_item()
    x.kind = UInt8(kind)
    x.number = number
    x.r = sfl_rect(top: r.0, left: r.1, bottom: r.2, right: r.3)
    set(&x.text, Array(text.utf8))
    return x
}

var l = sfl_layout()
l.width = 384
l.height = 235
let names = ["Photoshop 3.0", "Fancy", "-", "Größe…"]
set(&l.menu, names.flatMap { Array($0.utf8) + [0] })
l.items.0 = item(SFL_POPUP, 13, (182, 14, 204, 275), "Format:")
l.items.0.nmenu = 4
l.items.0.value = 4
l.items.0.dim = 1 << 2
l.items.1 = item(SFL_CHECK, 14, (212, 142, 228, 260), "Thumbnail")
l.items.1.value = 1
l.items.1.flags = UInt8(SFL_DISABLED)
l.items.2 = item(SFL_TEXT, 15, (500, 0, 520, 60), "Outside")
l.items.3 = item(SFL_LINE, 16, (209, 11, 210, 372), "")
l.nitems = 4

var got = items(of: l)
check(got.map(\.number) == [13, 14, 16], "the items, without the one outside the dialog")
check(got[0].title == "Format:" && got[0].frame == CGRect(x: 14, y: 182, width: 261, height: 22), "title and frame")
check(got[0].kind == .popup(items: [.init(title: "Photoshop 3.0", enabled: true, divider: false),
                                    .init(title: "Fancy", enabled: false, divider: false),
                                    .init(title: "-", enabled: false, divider: true),
                                    .init(title: "Größe…", enabled: true, divider: false)], selected: 4),
      "the menu, with a dimmed item, a divider and UTF-8 text")
check(got[1].kind == .check(on: true) && !got[1].enabled, "a disabled checkbox that is on")

// What a hostile Mac could send: no string ends, every number too big
withUnsafeMutableBytes(of: &l) { b in for i in b.indices { b[i] = 0xff } }
check(items(of: l).isEmpty, "a layout of 0xff bytes has no items")
withUnsafeMutableBytes(of: &l) { b in for i in b.indices { b[i] = 0x01 } }
got = items(of: l)
check(sfl_ok(&l, 0) == 0, "a layout of 0x01 bytes cannot be laid out")
var seed: UInt64 = 1
for _ in 0..<20000 {
    withUnsafeMutableBytes(of: &l) { b in
        for i in b.indices { seed = seed &* 6364136223846793005 &+ 1442695040888963407; b[i] = UInt8(seed >> 56) & 0x3f }
    }
    l.width = 400; l.height = 400
    l.nitems = 12
    withUnsafeMutablePointer(to: &l.items) {
        $0.withMemoryRebound(to: sfl_item.self, capacity: 12) { p in
            for i in 0..<12 {
                p[i].kind = UInt8(1 + i % 5)
                p[i].r = sfl_rect(top: 10, left: 10, bottom: 30, right: 200)
                p[i].menu = UInt16(truncatingIfNeeded: seed >> 40) & 2047
            }
        }
    }
    for x in items(of: l) {
        if case .popup(let m, let sel) = x.kind { precondition(sel <= m.count && m.count <= 64) }
    }
}
check(true, "20000 random layouts read without a bad index")
