import Foundation

/// One value is frozen for the lifetime of a live localization run.
enum AreaTargetProfile: String, Codable, CaseIterable, Sendable {
    case acquire = "A", balanced = "B", frequent = "P"

    static let preference = "areaTarget.live.profile.v1"
    static func stored(_ value: String?) -> Self { value.flatMap(Self.init(rawValue:)) ?? .balanced }

    var title: String {
        switch self {
        case .acquire: return "A 节能"
        case .balanced: return "B 均衡"
        case .frequent: return "P 高频"
        }
    }

    var detail: String {
        switch self {
        case .acquire: return "刚识别到空间时补测一次，平稳移动时减少计算。"
        case .balanced: return "首次定位、失去匹配或重新识别时补测一次。"
        case .frequent: return "每轮都尝试补测一次，持续使用会增加耗电。"
        }
    }
}

/// Capture timestamps drive both the main and supplementary attempts. The
/// delegate can preview a decision without consuming it before copying pixels.
struct AreaTargetSchedule {
    enum Pick: String {
        case invalid = "i", busy = "b", throttled = "t", primary = "p", extra = "e"
        var shouldRun: Bool { self == .primary || self == .extra }
    }
    let profile: AreaTargetProfile
    private var last: UInt64?
    private var pending: (capture: UInt64, main: Bool)?
    private var nextPrimary: UInt64 = 0
    private var ready: UInt64 = 0
    private var previousHit: Bool?
    private(set) var eligible: UInt64 = 0
    init(profile: AreaTargetProfile = .balanced) { self.profile = profile }

    static func stamp(_ seconds: Double) -> UInt64? {
        let ns = (seconds * 1e9).rounded()
        guard ns.isFinite, ns >= 0, ns < Double(UInt64.max) else { return nil }
        return UInt64(ns)
    }

    func decision(ns: UInt64) -> Pick {
        guard ns <= UInt64.max - 3_000_000_000, last.map({ ns > $0 }) ?? true else { return .invalid }
        guard pending == nil, ns >= ready else { return .busy }
        guard ns >= eligible else { return .throttled }
        if ns >= nextPrimary { return .primary }
        return nextPrimary - ns >= 450_000_000 ? .extra : .throttled
    }

    mutating func consider(ns: UInt64) -> Pick {
        let pick = decision(ns: ns)
        if pick != .invalid { last = ns }
        if pick.shouldRun { pending = (ns, pick == .primary) }
        return pick
    }

    mutating func finish(ns: UInt64, duration: UInt64, hit: Bool) -> Bool {
        guard let pending, ns == pending.capture, duration > 0, duration < 3_000_000_000 else { return false }
        let retry: Bool
        switch profile {
        case .acquire: retry = hit && previousHit != true
        case .balanced: retry = previousHit != hit
        case .frequent: retry = true
        }
        if pending.main { nextPrimary = ns + 1_500_000_000 }
        eligible = pending.main && retry ? ns + 500_000_000 : nextPrimary
        previousHit = hit
        ready = ns + duration
        self.pending = nil
        return true
    }
}
