import Foundation

struct NanoAppPackage {
    static let headerSize = 96
    static let chunkSize = 16 * 1024
    static let names = ["manifest.napp", "app.hbapp", "icon.bin"]
    static let limits = [64 * 1024, 1024 * 1024, 112 * 112 * 4 + 32]

    struct Invalid: LocalizedError {
        let message: String
        var errorDescription: String? { message }
    }

    let name: String
    let header: Data
    let bytes: Data

    static func prepare(url: URL) throws -> NanoAppPackage {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        let selected = url.resolvingSymlinksInPath()
        guard selected.pathExtension.lowercased() != "zip",
              selected.pathExtension.lowercased() != "nanoapp" else {
            return try NanoAppPackage(url: url)
        }

        let tree = selected.deletingLastPathComponent()
        let project = tree.deletingLastPathComponent()
        let target = selected.lastPathComponent
        let fm = FileManager.default
        let entry = project.appendingPathComponent("start")
        guard ["apps", "harnesses", "ports"].contains(tree.lastPathComponent),
              target.range(of: "^[a-zA-Z0-9_][a-zA-Z0-9_-]{0,19}$", options: .regularExpression) != nil,
              fm.isExecutableFile(atPath: entry.path),
              fm.fileExists(atPath: project.appendingPathComponent("sdk/hb_app.mk").path),
              fm.fileExists(atPath: selected.appendingPathComponent("Makefile").path),
              fm.fileExists(atPath: selected.appendingPathComponent("Info.plist").path) else {
            throw Invalid(message: "Choose a NanoApps source folder, a .nanoapp folder, or its ZIP.")
        }

        let temp = fm.temporaryDirectory.appendingPathComponent("nano-app-" + UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: temp, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: temp) }
        let output = temp.appendingPathComponent("app.zip")
        let logURL = temp.appendingPathComponent("build.log")
        try Data().write(to: logURL)
        let log = try FileHandle(forUpdating: logURL)
        defer { try? log.close() }
        let process = Process()
        process.executableURL = entry
        process.currentDirectoryURL = project
        process.arguments = ["package", target, "--no-install-deps", "--output", output.path]
        var environment = ProcessInfo.processInfo.environment
        let venv = project.appendingPathComponent(".venv/bin").path
        let path = environment["PATH"] ?? "/usr/bin:/bin"
        environment["PATH"] = "\(venv):/opt/homebrew/bin:/usr/local/bin:\(path)"
        process.environment = environment
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = log
        process.standardError = log
        try process.run()
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            let size = try log.seekToEnd()
            try log.seek(toOffset: size > 16_384 ? size - 16_384 : 0)
            let details = String(decoding: try log.readToEnd() ?? Data(), as: UTF8.self)
            let lines = details.split(whereSeparator: \.isNewline)
            let message = lines.first { $0.contains("error:") || $0.contains("Run ./start deps") }
                ?? lines.last
            throw Invalid(message: message.map { "Build failed. \($0.prefix(220))" }
                ?? "Build failed. Run ./start package \(target) in Terminal to see the error.")
        }

        return try NanoAppPackage(url: output)
    }

    init(url: URL) throws {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }

        let files: [Data]
        if url.pathExtension.lowercased() == "zip" {
            let listing = try Self.unzip(["-Z1", url.path], limit: 16 * 1024)
            let entries = String(decoding: listing, as: UTF8.self).split(separator: "\n")
                .filter { !$0.hasSuffix("/") && !$0.hasPrefix("__MACOSX/") }
            guard entries.count == Self.names.count,
                  let folder = entries.first?.split(separator: "/", omittingEmptySubsequences: false).first else {
                throw Invalid(message: "Choose a ZIP containing one .nanoapp folder.")
            }
            let folderName = String(folder)
            name = folderName
            try Self.checkName(folderName)
            files = try zip(Self.names, Self.limits).map { file, limit in
                let path = "\(folderName)/\(file)"
                guard entries.filter({ $0 == path }).count == 1 else {
                    throw Invalid(message: "The ZIP must contain one manifest, executable, and icon.")
                }
                let pattern = path.replacingOccurrences(of: "[", with: "\\[")
                return try Self.unzip(["-p", url.path, pattern], limit: limit)
            }
        } else {
            name = url.lastPathComponent
            try Self.checkName(name)
            files = try zip(Self.names, Self.limits).map { file, limit in
                let path = url.appendingPathComponent(file)
                let info = try path.resourceValues(forKeys: [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey])
                guard info.isRegularFile == true, info.isSymbolicLink != true,
                      let count = info.fileSize, count <= limit else {
                    throw Invalid(message: "The app contains a missing or oversized file.")
                }
                let file = try FileHandle(forReadingFrom: path)
                defer { try? file.close() }
                return try Self.read(file, limit: limit)
            }
        }

        let manifest = files[0]
        let hashes = files.map(Self.checksum)
        let magic: UInt32 = 0x504e4248
        guard manifest.count >= 88, files[1].count >= 24, files[2].count == Self.limits[2],
              Self.word(manifest, 0) == magic, Self.word(manifest, 4) == 1,
              Self.word(manifest, 20) == manifest.count - 36,
              Self.word(manifest, 24) == files[1].count,
              Self.word(manifest, 28) == hashes[1], Self.word(manifest, 32) == hashes[2],
              Self.word(manifest, 36) == 0x50414248, Self.word(files[1], 0) == 0x314c5248 else {
            throw Invalid(message: "The app’s files do not match its manifest.")
        }

        var header = Data("NAP1".utf8)
        for word in files.map({ UInt32($0.count) }) + hashes {
            var value = word.littleEndian
            withUnsafeBytes(of: &value) { header.append(contentsOf: $0) }
        }
        header.append(UInt8(name.utf8.count))
        header.append(Data(count: 3))
        header.append(contentsOf: name.utf8)
        header.append(Data(count: Self.headerSize - header.count))
        self.header = header
        self.bytes = files.reduce(into: Data()) { $0.append($1) }
    }

    private static func checkName(_ name: String) throws {
        let forbidden = CharacterSet(charactersIn: "/\\:\"<>|?*").union(.controlCharacters)
        guard name.hasSuffix(".nanoapp"), !name.hasPrefix("."),
              (9...63).contains(name.utf8.count), name.rangeOfCharacter(from: forbidden) == nil else {
            throw Invalid(message: "Choose a .nanoapp folder or its ZIP package.")
        }
    }

    private static func read(_ file: FileHandle, limit: Int) throws -> Data {
        var bytes = Data()
        while let chunk = try file.read(upToCount: min(32 * 1024, limit + 1 - bytes.count)), !chunk.isEmpty {
            bytes.append(chunk)
            guard bytes.count <= limit else {
                throw Invalid(message: "The app package exceeds the supported size.")
            }
        }
        return bytes
    }

    private static func unzip(_ args: [String], limit: Int) throws -> Data {
        let process = Process()
        let output = Pipe()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/unzip")
        process.arguments = args
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        try process.run()
        defer {
            if process.isRunning { process.terminate() }
            try? output.fileHandleForReading.close()
        }
        let bytes = try read(output.fileHandleForReading, limit: limit)
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw Invalid(message: "Could not read that ZIP package.")
        }
        return bytes
    }

    private static func word(_ data: Data, _ offset: Int) -> UInt32 {
        data.withUnsafeBytes { $0.loadUnaligned(fromByteOffset: offset, as: UInt32.self).littleEndian }
    }

    private static func checksum(_ data: Data) -> UInt32 {
        data.reduce(2_166_136_261) { ($0 ^ UInt32($1)) &* 16_777_619 }
    }
}
