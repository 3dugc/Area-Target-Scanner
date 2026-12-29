import AreaTargetV7
import Foundation
import SceneKit
import simd

final class AreaTargetV7Stop: @unchecked Sendable {
    private let lock = NSLock()
    private var stopped = false
    var cancelled: Bool { lock.lock(); defer { lock.unlock() }; return stopped }
    func cancel() { lock.lock(); stopped = true; lock.unlock() }
    func check() throws { if cancelled { throw CancellationError() } }
}

/// One object per run. Closing cancels the build immediately; the serial
/// worker releases resources after any active native call has returned.
final class AreaTargetV7Engine: @unchecked Sendable {
    static let version = "v7/xfeat640fp32-orb/w09a-w10/optical-v1"
    struct Loaded { let points: Int; let rebuilt: Bool }
    struct Observation {
        let raw: AreaTargetLocalizationResult
        let display: simd_float4x4
    }
    private static let queue = DispatchQueue(label: "com.areatarget.v7.worker", qos: .userInitiated)
    private let stop = AreaTargetV7Stop()
    private let cache: URL
    private var context: OpaquePointer?
    private let failure = AreaTargetOfflineError.nativeFailure

    init(cache: URL? = nil) {
        self.cache = cache ?? FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("AreaTargetV7", isDirectory: true)
    }
    deinit { if let context { atv7_destroy(context) } }

    private func perform<T>(_ operation: @escaping () throws -> T) async throws -> T {
        try await withTaskCancellationHandler(operation: {
            try await withCheckedThrowingContinuation { continuation in
                Self.queue.async { [self] in
                    do {
                        try stop.check()
                        let result = try autoreleasepool(invoking: operation)
                        try stop.check()
                        continuation.resume(returning: result)
                    } catch { continuation.resume(throwing: error) }
                }
            }
        }, onCancel: { self.close() })
    }

    func open(database: URL, source: String, directory: URL?, mesh: SCNNode?) async throws -> Loaded {
        try await perform { [self] in
            guard context == nil, let root = Bundle.main.privateFrameworksURL,
                  let ctx = atv7_create(root.appendingPathComponent("AreaTargetV7.framework/XFeat640FP32.mlmodelc").path)
            else { throw failure }
            defer { if context == nil { atv7_destroy(ctx) } }
            let index = try AreaTargetV7Index.prepare(context: ctx, cache: cache, database: database,
                source: source, directory: directory, mesh: mesh, stop: stop)
            try stop.check()
            let count = atv7_load(ctx, database.path, index.directory.path, index.hash)
            guard count > 0 else { throw failure }
            context = ctx
            return Loaded(points: Int(count), rebuilt: index.rebuilt)
        }
    }

    func localize(frame: LocalizationQueryFrame, epoch: UInt64, delay: UInt64) async throws -> Observation? {
        try await perform { [self] in
            guard let context, let capture = AreaTargetSchedule.stamp(frame.timestamp) else { throw failure }
            let k = frame.intrinsics
            let pose = frame.worldFromCamera
            let world = (0..<16).map { pose[$0 % 4][$0 / 4] }
            var result = ATV7Result()
            let rc = frame.pixels.withUnsafeBytes { raw in
                atv7_process(context, raw.bindMemory(to: UInt8.self).baseAddress, raw.count,
                    Int32(frame.width), Int32(frame.height), [k.x, k.y, k.z, k.w], world,
                    max(1, capture), delay, epoch, &result)
            }
            if rc == 0 { return nil }
            let raw = withUnsafeBytes(of: result.raw) { Array($0.bindMemory(to: Float.self)) }
            let display = withUnsafeBytes(of: result.display) { Array($0.bindMemory(to: Float.self)) }
            guard rc == 1, let single = AreaTargetPose.cameraFromScan(rowMajor: raw),
                  let filtered = AreaTargetPose.cameraFromScan(rowMajor: display),
                  (0...1).contains(result.confidence), result.inliers > 0 else { throw failure }
            return Observation(raw: .init(cameraFromScan: single, confidence: result.confidence,
                matchedFeatures: Int(result.inliers)), display: filtered)
        }
    }

    func close() {
        stop.cancel()
        Self.queue.async { [self] in
            if let context {
                atv7_destroy(context)
                self.context = nil
            }
        }
    }
}
