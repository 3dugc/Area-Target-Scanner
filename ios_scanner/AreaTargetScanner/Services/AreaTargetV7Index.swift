import AreaTargetV7
import CryptoKit
import Foundation
import ImageIO
import SceneKit

/// A disposable index in Library/Caches. The downloaded asset and the capture
/// directory remain immutable. No image is stored in the index or report.
enum AreaTargetV7Index {
    private static let format = "xfeat640fp32-w09a-v1"
    private static let limits: [String: Int64] = [
        "xfeat.bin": 16 + 128 * 896 * 272,
        "reference.orb": 64 + 200_000 * 48,
        "corrections.bin": 76 + 8_192 * 120
    ]
    private static let invalid = AreaTargetOfflineError.invalidDatabase
    private struct Manifest: Equatable, Codable {
        let version, source, database: String
        let files: [String: String]
    }

    static func location(cache: URL, source: String, database: String) -> URL {
        let key = SHA256.hash(data: Data("\(format)/\(source)/\(database)".utf8))
        return cache.appendingPathComponent(key.map { String(format: "%02x", $0) }.joined(), isDirectory: true)
    }

    private static func snapshot(_ directory: URL, source: String, database: String) throws -> Manifest {
        guard ScanSourceFingerprint.valid(source), AreaTargetFileSafety.isLowerHex64(database),
              try directory.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink != true else { throw invalid }
        var hashes = [String: String]()
        for (name, maximum) in limits {
            let url = try AreaTargetFileSafety.safeFile(name, in: directory)
            hashes[name] = try AreaTargetFileSafety.digest(url, maximum: maximum).sha256
        }
        return Manifest(version: format, source: source, database: database, files: hashes)
    }

    static func seal(_ directory: URL, source: String, database: String) throws {
        let content = try snapshot(directory, source: source, database: database)
        try JSONEncoder().encode(content).write(to: directory.appendingPathComponent("index.json"), options: .atomic)
    }

    static func validate(_ directory: URL, source: String, database: String) throws -> String {
        let url = try AreaTargetFileSafety.safeFile("index.json", in: directory)
        let manifest = try JSONDecoder().decode(Manifest.self, from: AreaTargetFileSafety.smallData(url, maximum: 4096))
        guard manifest == (try snapshot(directory, source: source, database: database)),
              let sha = manifest.files["xfeat.bin"] else { throw invalid }
        return sha
    }

    struct Ready {
        let directory: URL
        let hash: String
        let rebuilt: Bool
    }

    static func prepare(context: OpaquePointer, cache: URL, database: URL, source: String,
                        directory: URL?, mesh: SCNNode?, stop: AreaTargetV7Stop) throws -> Ready {
        guard ScanSourceFingerprint.valid(source) else { throw invalid }
        let fm = FileManager.default
        let digest = try AreaTargetFileSafety.digest(database, maximum: 512 << 20, isCancelled: { stop.cancelled }).sha256
        try stop.check()
        let target = location(cache: cache, source: source, database: digest)
        if let hash = try? validate(target, source: source, database: digest) {
            return Ready(directory: target, hash: hash, rebuilt: false)
        }
        guard let directory, let mesh else { throw invalid }
        try fm.createDirectory(at: cache, withIntermediateDirectories: true)
        let scratch = cache.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: scratch, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: scratch) }

        // The session only supplies a mesh from its verified source. Check the
        // snapshot again after extracting views, before publishing the index.
        let poses = try writeORB(database: database, directory: scratch, stop: stop)
        guard let last = poses.last else { throw invalid }
        let views = try references(directory: directory, poses: poses)
        try extract(context: context, mesh: mesh, views: views, maxID: Int(last.id),
                    output: scratch, stop: stop)
        try stop.check()
        guard try ScanSourceFingerprint.compute(directory: directory, isCancelled: { stop.cancelled }) == source,
              try AreaTargetFileSafety.digest(database, maximum: 512 << 20,
                                               isCancelled: { stop.cancelled }).sha256 == digest else { throw invalid }
        try seal(scratch, source: source, database: digest)
        try stop.check()
        // All builds use one serial worker. Never truncate a file that may
        // still be mapped by an older session.
        if fm.fileExists(atPath: target.path) { try fm.removeItem(at: target) }
        try fm.moveItem(at: scratch, to: target)
        let hash = try validate(target, source: source, database: digest)
        prune(cache: cache, keeping: target)
        return Ready(directory: target, hash: hash, rebuilt: true)
    }

    private static func prune(cache: URL, keeping target: URL) {
        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(at: cache, includingPropertiesForKeys: [.creationDateKey]) else { return }
        let others = entries.filter {
            $0.lastPathComponent != target.lastPathComponent && AreaTargetFileSafety.isLowerHex64($0.lastPathComponent)
        }.sorted { a,b in
            let da = try? a.resourceValues(forKeys: [.creationDateKey]).creationDate
            let db = try? b.resourceValues(forKeys: [.creationDateKey]).creationDate
            return (da ?? .distantPast) > (db ?? .distantPast)
        }
        for old in others.dropFirst(3) { try? fm.removeItem(at: old) }
    }

    private typealias Key = (id: Int32, pose: [Float])
    /// Use the same strict schema, rigid pose and feature budgets as the legacy
    /// loader. Release that working set before building the ray index.
    private static func writeORB(database: URL, directory: URL, stop: AreaTargetV7Stop) throws -> [Key] {
        let db = try AreaTargetFeatureDatabase.load(url: database)
        guard let last = db.keyframes.last, last.id < 8192 else { throw invalid }
        let count = db.keyframes.reduce(0) { $0 + $1.orb.count }
        let file = directory.appendingPathComponent("reference.orb")
        try Data(count: 64).write(to: file, options: .withoutOverwriting)
        let handle = try FileHandle(forWritingTo: file)
        defer { try? handle.close() }
        try handle.seek(toOffset: 64)
        var hash = SHA256()
        func append(_ bytes: Data) throws {
            try stop.check()
            try handle.write(contentsOf: bytes)
            hash.update(data: bytes)
        }
        for k in db.keyframes { try append(Array(repeating: k.id, count: k.orb.count).withUnsafeBytes { Data($0) }) }
        for k in db.keyframes { try append(k.orb.points3D.withUnsafeBytes { Data($0) }) }
        for k in db.keyframes { try append(k.orb.descriptors) }
        var header = Data("ATGO1LE\0".utf8)
        [UInt32(count), 32].withUnsafeBytes { header.append(contentsOf: $0) }
        header.append(Data(count: 16))
        header.append(contentsOf: hash.finalize())
        try handle.seek(toOffset: 0)
        try handle.write(contentsOf: header)
        return db.keyframes.map { ($0.id, $0.pose) }
    }

    private struct View {
        let id: Int32
        let pose, intrinsics: [Double]
        let width, height: Int
        let image: URL
    }

    /// The upload pipeline may select and renumber frames. Require the stored
    /// reference pose to agree with the original, even when IDs agree.
    private static func references(directory: URL, poses: [Key]) throws -> [View] {
        func json(_ name: String) throws -> [String: Any] {
            let file = try AreaTargetFileSafety.safeFile(name, in: directory)
            let data = try AreaTargetFileSafety.smallData(file, maximum: 16 << 20)
            guard let object = try JSONSerialization.jsonObject(with: data) as? [String: Any] else { throw invalid }
            return object
        }
        let modern = FileManager.default.fileExists(atPath: directory.appendingPathComponent("manifest.json").path)
        let document = try json(modern ? "manifest.json" : "poses.json")
        let fallback = modern ? nil : try json("intrinsics.json")
        guard let frames = document["frames"] as? [[String: Any]], (1...10_000).contains(frames.count) else { throw invalid }
        var originals = [View]()
        for f in frames {
            guard let index = f["index"] as? Int32, index >= 0,
                  let values = f["transform"] as? [Double], values.count == 16,
                  let path = f["imageFile"] as? String, path.hasPrefix("images/"),
                  let k = f["intrinsics"] as? [String: Any] ?? fallback,
                  let size = f["image"] as? [String: Any] ?? fallback,
                  let width = size["width"] as? Int, let height = size["height"] as? Int,
                  (320...4096).contains(width), (240...3072).contains(height), width * 3 == height * 4 else { throw invalid }
            let intrinsics = ["fx","fy","cx","cy"].compactMap { k[$0] as? Double }
            guard intrinsics.count == 4 else { throw invalid }
            let pose = (0..<16).map { values[($0 % 4) * 4 + $0 / 4] }
            originals.append(View(id: index, pose: pose, intrinsics: intrinsics, width: width, height: height,
                                  image: try AreaTargetFileSafety.safeFile(path, in: directory)))
        }
        var selected = [View]()
        let count = min(128, poses.count)
        for j in 0..<count {
            let key = poses[j * (poses.count - 1) / max(1, count - 1)]
            func matches(_ view: View) -> Bool {
                for k in 0..<16 where abs(Double(key.pose[k]) - view.pose[k]) > 0.00002 { return false }
                return true
            }
            var view = originals.first { $0.id == key.id && matches($0) }
            if view == nil {
                let alternatives = originals.filter(matches)
                guard alternatives.count == 1 else { throw invalid }
                view = alternatives[0]
            }
            guard let item = view else { throw invalid }
            selected.append(View(id: key.id, pose: item.pose, intrinsics: item.intrinsics, width: item.width,
                                height: item.height, image: item.image))
        }
        return selected
    }

    private static func extract(context: OpaquePointer, mesh: SCNNode, views: [View],
                                maxID: Int, output: URL, stop: AreaTargetV7Stop) throws {
        guard let geometry = mesh.geometry, let vertices = geometry.sources(for: .vertex).first,
              vertices.usesFloatComponents, vertices.componentsPerVector == 3, vertices.bytesPerComponent == 4,
              vertices.dataOffset == 0, vertices.dataStride == 16, vertices.vectorCount <= 4_000_000,
              let faces = geometry.elements.first, faces.primitiveType == .triangles,
              faces.bytesPerIndex == 4, faces.primitiveCount <= 2_000_000 else { throw invalid }
        try vertices.data.withUnsafeBytes { (v: UnsafeRawBufferPointer) in
            try faces.data.withUnsafeBytes { (f: UnsafeRawBufferPointer) in
                try stop.check()
                guard v.count == vertices.vectorCount * 16, f.count == faces.primitiveCount * 12,
                      let builder = atv7_builder_create(context, v.baseAddress, vertices.vectorCount, f.baseAddress,
                            faces.primitiveCount, Int32(views.count), Int32(maxID + 1)) else { throw invalid }
                defer { atv7_builder_destroy(builder) }
                for view in views {
                    try stop.check()
                    try autoreleasepool {
                        let pixels = try grayscale(view)
                        let n = pixels.withUnsafeBytes { buffer in
                            atv7_add_view(builder, view.id, buffer.bindMemory(to: UInt8.self).baseAddress,
                                          buffer.count, Int32(view.width), Int32(view.height), view.intrinsics, view.pose)
                        }
                        guard n >= 0 else { throw invalid }
                    }
                }
                let result = atv7_builder_write(builder, output.path, { raw in
                    guard let raw else { return 1 }
                    return Unmanaged<AreaTargetV7Stop>.fromOpaque(raw).takeUnretainedValue().cancelled ? 1 : 0
                }, Unmanaged.passUnretained(stop).toOpaque())
                try stop.check()
                guard result > 0 else { throw invalid }
            }
        }
    }

    private static func grayscale(_ view: View) throws -> Data {
        let options = [kCGImageSourceShouldCache: false] as CFDictionary
        guard let src = CGImageSourceCreateWithURL(view.image as CFURL, options),
              let properties = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
              properties[kCGImagePropertyPixelWidth] as? Int == view.width,
              properties[kCGImagePropertyPixelHeight] as? Int == view.height,
              let image = CGImageSourceCreateImageAtIndex(src, 0, options) else { throw invalid }
        var data = Data(count: view.width * view.height)
        try data.withUnsafeMutableBytes { buffer in
            guard let context = CGContext(data: buffer.baseAddress, width: view.width, height: view.height,
                bitsPerComponent: 8, bytesPerRow: view.width, space: CGColorSpaceCreateDeviceGray(),
                bitmapInfo: CGImageAlphaInfo.none.rawValue) else { throw invalid }
            context.draw(image, in: CGRect(x: 0, y: 0, width: view.width, height: view.height))
        }
        return data
    }
}
