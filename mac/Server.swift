import Accelerate
import Foundation

private enum Msg {
    static let discover: UInt8 = 1, hello: UInt8 = 2, input: UInt8 = 3, ack: UInt8 = 4
    static let nack: UInt8 = 5, ping: UInt8 = 6, text: UInt8 = 7, bye: UInt8 = 8
    static let info: UInt8 = 0x81, welcome: UInt8 = 0x82, denied: UInt8 = 0x83
    static let frame: UInt8 = 0x84, pong: UInt8 = 0x86
}

private let port: UInt16 = 47300
private let chunkSize = 1400 - 12
private let refineQuality = 90
// qualite JPEG minimale et maximale pour RAPIDE, EQUILIBRE, NET
private let minQuality = [35, 48, 65]
private let maxQuality = [65, 75, 88]

private func le16(_ v: Int) -> [UInt8] { [UInt8(truncatingIfNeeded: v), UInt8(truncatingIfNeeded: v >> 8)] }
private func le32(_ v: UInt32) -> [UInt8] { le16(Int(v & 0xFFFF)) + le16(Int(v >> 16)) }
private func header(_ type: UInt8) -> [UInt8] { [0x53, 0x33, type, 1] }
private func rd32(_ b: [UInt8], _ o: Int) -> UInt32 {
    UInt32(b[o]) | UInt32(b[o + 1]) << 8 | UInt32(b[o + 2]) << 16 | UInt32(b[o + 3]) << 24
}
private func rd16s(_ b: [UInt8], _ o: Int) -> Int { Int(Int16(bitPattern: UInt16(b[o]) | UInt16(b[o + 1]) << 8)) }

private struct Client {
    var address: sockaddr_in
    var token: UInt32
    var lastSeen: Date
    var quality: Int
    var zoom: Int = 0
    var refresh: UInt8
    var inputSeq: UInt32 = 0
    var textSeq: UInt32 = 0
}

// Tout s'execute sur une seule file : pas de verrous.
final class Server {
    let queue = DispatchQueue(label: "stream3ds", qos: .userInteractive)
    private let config: Config
    private let input: InputInjector
    private let aspect: Double

    private var fd: Int32 = -1
    private var client: Client?
    private var readSource: DispatchSourceRead?
    private var timer: DispatchSourceTimer?

    private var full: Picture?                           // derniere capture
    private var latest: Picture?                         // a la taille envoyee
    private var sent = Picture(width: 16, height: 16)    // ce que la 3DS est censee afficher
    private var force: [Bool] = []                       // blocs a renvoyer
    private var sentQuality: [Int] = []
    private var changed = false
    private var lastChange = Date.distantPast

    private var frameId: UInt32 = 0
    private var inFlight: (id: UInt32, blocks: [Int], at: Date)?
    private var unconfirmed: [UInt32: [Int]] = [:]
    private var jpegQuality = 55
    private var origin = (x: 0, y: 0)                    // coin de la zone zoomee
    private var lastCrop = (w: 0, h: 0)
    private var gotCommand = false
    private var lastHint = Date.distantPast
    // position du curseur, de 0 a 1 (remplacee en mode essai)
    var cursor: () -> (Double, Double) = { (0.5, 0.5) }
    var canControl: () -> Bool = { true }
    private var failures: [UInt32: (count: Int, since: Date)] = [:]
    private var lastTick = Date()
    private var lastInput = Date()

    init(config: Config, input: InputInjector, aspect: Double) {
        self.config = config
        self.input = input
        self.aspect = aspect
    }

    // taille affichee sur la 3DS (multiple de 16) et echelle selon la qualite
    func layout(_ quality: Int) -> (w: Int, h: Int, scale: Int) {
        var w = 400, h = 240
        if aspect < 400.0 / 240.0 { w = max(64, Int((240 * aspect / 16).rounded()) * 16) }
        else { h = max(64, min(240, Int((400 / aspect / 16).rounded()) * 16)) }
        return (min(w, 400), h, quality == 0 ? 2 : 1)
    }

    func captureSize(_ quality: Int) -> (Int, Int) {
        let l = layout(quality)
        return (l.w / l.scale, l.h / l.scale)
    }

    func start() {
        fd = socket(AF_INET, SOCK_DGRAM, 0)
        var one: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, socklen_t(MemoryLayout<Int32>.size))
        var buf: Int32 = 1 << 20
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, socklen_t(MemoryLayout<Int32>.size))
        var tos: Int32 = 0xB8 // priorite "temps reel" sur le Wi-Fi
        setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, socklen_t(MemoryLayout<Int32>.size))
        var a = sockaddr_in()
        a.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        a.sin_family = sa_family_t(AF_INET)
        a.sin_port = port.bigEndian
        a.sin_addr.s_addr = 0
        let ok = withUnsafePointer(to: &a) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if ok != 0 {
            print("Impossible d'ouvrir le port \(port) (un autre serveur tourne deja ?)")
            exit(1)
        }
        _ = fcntl(fd, F_SETFL, O_NONBLOCK)

        readSource = DispatchSource.makeReadSource(fileDescriptor: fd, queue: queue)
        readSource?.setEventHandler { [weak self] in self?.receive() }
        readSource?.resume()

        timer = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
        timer?.schedule(deadline: .now(), repeating: .milliseconds(8), leeway: .milliseconds(1))
        timer?.setEventHandler { [weak self] in self?.tick() }
        timer?.resume()
    }

    // nouvelle image de l'ecran (appele sur `queue`)
    func submit(_ picture: Picture) {
        full = picture
        rescale()
        pump()
    }

    // Fabrique l'image envoyee : tout l'ecran, ou une zone autour du curseur (zoom).
    // La taille envoyee ne change pas avec le zoom : la latence reste la meme.
    private func rescale() {
        guard let f = full else { return }
        changed = true
        let quality = client?.quality ?? 1, zoom = client?.zoom ?? 0
        let l = layout(quality)
        let outW = l.w / l.scale, outH = l.h / l.scale
        let base = layout(1)                       // taille "plein ecran" de reference
        // zone de l'ecran a montrer, en pixels de la capture
        var cropW = f.width, cropH = f.height
        if zoom == 1 {
            cropW = min(f.width, max(base.w, f.width / 2))
            cropH = min(f.height, max(base.h, f.height / 2))
        } else if zoom == 2 {
            cropW = min(f.width, base.w)           // 1 pixel 3DS = 1 point du Mac
            cropH = min(f.height, base.h)
        }
        // nouveau niveau de zoom : on centre sur le curseur ; ensuite la zone
        // ne bouge que lorsque le curseur approche du bord
        let c = cursor()
        if lastCrop != (cropW, cropH) {
            lastCrop = (cropW, cropH)
            origin = (max(0, min(f.width - cropW, Int(c.0 * Double(f.width)) - cropW / 2)),
                      max(0, min(f.height - cropH, Int(c.1 * Double(f.height)) - cropH / 2)))
        }
        func follow(_ old: Int, _ pos: Double, _ crop: Int, _ total: Int) -> Int {
            let p = Int(pos * Double(total)), margin = crop / 5
            var o = old
            if p < o + margin { o = p - margin }
            if p > o + crop - margin { o = p - crop + margin }
            return max(0, min(total - crop, o))
        }
        origin = (follow(origin.x, c.0, cropW, f.width), follow(origin.y, c.1, cropH, f.height))
        latest = scaled(f, x: origin.x, y: origin.y, w: cropW, h: cropH, outW: outW, outH: outH)
    }

    private func scaled(_ f: Picture, x: Int, y: Int, w: Int, h: Int, outW: Int, outH: Int) -> Picture {
        if x == 0 && y == 0 && w == f.width && h == f.height && w == outW && h == outH { return f }
        var out = Picture(width: outW, height: outH)
        f.pixels.withUnsafeBytes { src in
            out.pixels.withUnsafeMutableBytes { dst in
                let start = src.baseAddress! + (y * f.width + x) * 4
                if w == outW && h == outH {
                    for row in 0..<h {
                        memcpy(dst.baseAddress! + row * outW * 4, start + row * f.width * 4, w * 4)
                    }
                    return
                }
                var a = vImage_Buffer(data: UnsafeMutableRawPointer(mutating: start),
                                      height: vImagePixelCount(h), width: vImagePixelCount(w), rowBytes: f.width * 4)
                var b = vImage_Buffer(data: dst.baseAddress!, height: vImagePixelCount(outH),
                                      width: vImagePixelCount(outW), rowBytes: outW * 4)
                vImageScale_ARGB8888(&a, &b, nil, vImage_Flags(kvImageEdgeExtend))
            }
        }
        return out
    }

    // MARK: - reception

    private func receive() {
        var buf = [UInt8](repeating: 0, count: 2048)
        while true {
            var from = sockaddr_in()
            var len = socklen_t(MemoryLayout<sockaddr_in>.size)
            let n = withUnsafeMutablePointer(to: &from) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    recvfrom(fd, &buf, buf.count, 0, $0, &len)
                }
            }
            if n <= 0 { return }
            if n < 4 || buf[0] != 0x53 || buf[1] != 0x33 || buf[3] != 1 { continue }
            handle(Array(buf[0..<n]), from)
        }
    }

    private func send(_ data: [UInt8], _ to: sockaddr_in) {
        var a = to
        _ = withUnsafePointer(to: &a) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                sendto(fd, data, data.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
    }

    // calcule une seule fois : Host.current() peut etre lent
    private lazy var hostName: [UInt8] = {
        let name = (Host.current().localizedName ?? "Mac")
            .folding(options: .diacriticInsensitive, locale: nil)
        return Array(name.utf8.filter { $0 >= 32 && $0 < 127 }.prefix(30))
    }()

    private func handle(_ p: [UInt8], _ from: sockaddr_in) {
        let type = p[2]
        if type == Msg.discover { send(header(Msg.info) + hostName, from); return }
        if type == Msg.hello { hello(p, from); return }

        guard var c = client, p.count >= 8, rd32(p, 4) == c.token,
              from.sin_addr.s_addr == c.address.sin_addr.s_addr else { return }
        c.lastSeen = Date()
        c.address = from
        client = c

        switch type {
        case Msg.input where p.count >= 24:
            let seq = rd32(p, 8)
            // paquet en retard (un grand retour en arriere = la 3DS a redemarre)
            if seq <= c.inputSeq && c.inputSeq - seq < 100 { return }
            client?.inputSeq = seq
            func axis(_ v: Int, _ full: Double) -> Double {
                let x = max(-1, min(1, Double(v) / full))
                return abs(x) < 0.12 ? 0 : x
            }
            var s = PadState()
            s.buttons = rd32(p, 12)
            s.cx = axis(rd16s(p, 16), 145)
            s.cy = -axis(rd16s(p, 18), 145)    // le circle pad compte vers le haut
            s.sx = axis(Int(Int8(bitPattern: p[20])), 100)
            s.sy = axis(Int(Int8(bitPattern: p[21])), 100)
            s.mouseMode = p[22] != 0
            lastInput = Date()
            if s.buttons != 0 || s.sx != 0 || s.sy != 0 || s.cx != 0 || s.cy != 0 {
                if !gotCommand { gotCommand = true; print("Commandes de la 3DS bien recues.") }
                if !canControl() && Date().timeIntervalSince(lastHint) > 5 {
                    lastHint = Date()
                    print("""
                    !!! La 3DS envoie des commandes mais macOS les bloque.
                        Reglages Systeme > Confidentialite et securite > Accessibilite : active Terminal
                        (s'il est deja coche : retire-le avec -, ajoute-le avec +), puis relance.
                    """)
                }
            }
            input.apply(s)
        case Msg.ack where p.count >= 12:
            let id = rd32(p, 8)
            unconfirmed[id] = nil
            if inFlight?.id == id { inFlight = nil; pump() }
        case Msg.nack where p.count >= 12:
            lost(rd32(p, 8))
        case Msg.ping where p.count >= 12:
            send(header(Msg.pong) + Array(p[8..<12]), from)
        case Msg.text where p.count > 12:
            let seq = rd32(p, 8)
            if seq <= c.textSeq { return }
            client?.textSeq = seq
            if let s = String(bytes: p[12...].prefix(while: { $0 != 0 }), encoding: .utf8) { input.type(s) }
        case Msg.bye:
            drop("3DS deconnectee")
        default:
            break
        }
    }

    private func hello(_ p: [UInt8], _ from: sockaddr_in) {
        guard p.count >= 8 else { return }
        let ip = from.sin_addr.s_addr
        var f = failures[ip] ?? (0, Date())
        if Date().timeIntervalSince(f.since) > 60 { f = (0, Date()) }
        let code = Int(p[4]) | Int(p[5]) << 8
        if f.count >= 5 || code != config.code {
            f.count += 1
            failures[ip] = f
            if f.count == 1 { print("Code incorrect recu depuis \(String(cString: inet_ntoa(from.sin_addr)))") }
            send(header(Msg.denied) + [0], from)
            return
        }
        failures[ip] = nil
        let quality = min(2, Int(p[6] & 15))
        let zoom = min(2, Int(p[6] >> 4))
        var isNew = true
        if let c = client, c.address.sin_addr.s_addr == ip { isNew = false }
        if isNew {
            input.releaseAll()
            client = Client(address: from, token: UInt32.random(in: 1...UInt32.max), lastSeen: Date(),
                            quality: quality, zoom: zoom, refresh: p[7])
            gotCommand = false
            print("3DS connectee : \(String(cString: inet_ntoa(from.sin_addr)))")
            reset(quality)
        } else {
            client?.lastSeen = Date()
            client?.address = from
            if client?.quality != quality || client?.refresh != p[7] {
                client?.quality = quality
                client?.refresh = p[7]
                client?.zoom = zoom
                reset(quality)
            } else if client?.zoom != zoom {
                client?.zoom = zoom
                rescale()
            }
        }
        send(header(Msg.welcome) + le32(client!.token) + [canControl() ? 1 : 0] + hostName, from)
        pump()
    }

    private func reset(_ quality: Int) {
        let (w, h) = captureSize(quality)
        rescale()
        sent = Picture(width: w, height: h)
        let n = ((w + 15) / 16) * ((h + 15) / 16)
        force = [Bool](repeating: true, count: n)
        sentQuality = [Int](repeating: 0, count: n)
        inFlight = nil
        unconfirmed = [:]
        changed = true
    }

    private func drop(_ why: String) {
        print(why)
        client = nil
        inFlight = nil
        input.releaseAll()
    }

    private func lost(_ id: UInt32) {
        guard let blocks = unconfirmed.removeValue(forKey: id) else { return }
        for b in blocks where b < force.count { force[b] = true }
        jpegQuality = max(minQuality[client?.quality ?? 1], jpegQuality - 4)
        if inFlight?.id == id { inFlight = nil; pump() }
    }

    private func tick() {
        let now = Date()
        let dt = min(0.05, now.timeIntervalSince(lastTick))
        lastTick = now
        if let c = client {
            if now.timeIntervalSince(c.lastSeen) > 3 { drop("3DS perdue (plus de nouvelles)"); return }
            // securite : ne pas laisser une touche enfoncee si les paquets s'arretent
            if now.timeIntervalSince(lastInput) > 0.3 && (input.state.buttons != 0 || input.state.cx != 0
                || input.state.cy != 0 || input.state.sx != 0 || input.state.sy != 0) {
                input.releaseAll()
            }
            input.tick(dt)
        }
        if let f = inFlight, now.timeIntervalSince(f.at) > 0.12 { lost(f.id) }
        pump()
    }

    // MARK: - envoi des images

    // Une seule image en attente a la fois : on encode toujours la plus RECENTE,
    // rien ne s'accumule, donc pas de retard qui grandit.
    private func pump() {
        guard let c = client, inFlight == nil, let pic = latest,
              pic.width == sent.width, pic.height == sent.height else { return }
        let cols = (pic.width + 15) / 16, rows = (pic.height + 15) / 16
        var blocks: [Int] = []
        if changed || force.contains(true) {
            for i in 0..<(cols * rows) where force[i] || differs(pic, i % cols, i / cols) { blocks.append(i) }
            changed = false
        }
        var quality = min(maxQuality[c.quality], max(minQuality[c.quality], jpegQuality))
        if !blocks.isEmpty {
            lastChange = Date()
        } else {
            // ecran immobile : on ameliore peu a peu la nettete
            if Date().timeIntervalSince(lastChange) < 0.25 { return }
            for i in 0..<sentQuality.count where sentQuality[i] < refineQuality {
                blocks.append(i)
                if blocks.count == 48 { break }
            }
            quality = refineQuality
            if blocks.isEmpty { return }
        }

        let l = layout(c.quality)
        // deux parts des qu'il y a assez de blocs : une par coeur de la 3DS
        // (le 2e coeur n'est disponible qu'a 60 %, il en recoit donc moins)
        let first = (blocks.count * 5 + 7) / 8
        let groups: [[Int]] = blocks.count > 12
            ? [Array(blocks[0..<first]), Array(blocks[first...])]
            : [blocks]
        var body: [UInt8] = le16(l.w) + le16(l.h) + [UInt8(l.scale), UInt8(groups.count), 0, 0]
        for g in groups {
            let acols = min(16, g.count)
            guard let jpg = atlas(pic, g, acols, cols, quality) else { return }
            body += le16(g.count) + [UInt8(acols), 0] + le32(UInt32(jpg.count))
            for b in g { body += le16(b) }
            body += jpg
        }
        if body.count > 192 * 1024 { jpegQuality = minQuality[c.quality]; changed = true; return }

        frameId &+= 1
        let count = (body.count + chunkSize - 1) / chunkSize
        for i in 0..<count {
            let part = body[(i * chunkSize)..<min(body.count, (i + 1) * chunkSize)]
            send(header(Msg.frame) + le32(frameId) + le16(i) + le16(count) + part, c.address)
        }
        for b in blocks {
            copy(pic, b % cols, b / cols)
            force[b] = false
            sentQuality[b] = quality
        }
        inFlight = (frameId, blocks, Date())
        unconfirmed[frameId] = blocks
        if unconfirmed.count > 8 { unconfirmed = unconfirmed.filter { frameId &- $0.key < 8 } }

        // qualite ajustee pour garder les images petites (= rapides)
        if blocks.count > cols * rows / 3 && quality != refineQuality {
            let target = [8_000, 17_000, 34_000][c.quality]
            if body.count > target { jpegQuality = max(minQuality[c.quality], quality - 5) }
            else if body.count < target * 7 / 10 { jpegQuality = min(maxQuality[c.quality], quality + 3) }
        }
    }

    private func differs(_ pic: Picture, _ bx: Int, _ by: Int) -> Bool {
        let w = min(16, pic.width - bx * 16), h = min(16, pic.height - by * 16)
        return pic.pixels.withUnsafeBytes { a in
            sent.pixels.withUnsafeBytes { b in
                for y in 0..<h {
                    let o = ((by * 16 + y) * pic.width + bx * 16) * 4
                    if memcmp(a.baseAddress! + o, b.baseAddress! + o, w * 4) != 0 { return true }
                }
                return false
            }
        }
    }

    private func copy(_ pic: Picture, _ bx: Int, _ by: Int) {
        let w = min(16, pic.width - bx * 16), h = min(16, pic.height - by * 16)
        pic.pixels.withUnsafeBytes { a in
            sent.pixels.withUnsafeMutableBytes { b in
                for y in 0..<h {
                    let o = ((by * 16 + y) * pic.width + bx * 16) * 4
                    memcpy(b.baseAddress! + o, a.baseAddress! + o, w * 4)
                }
            }
        }
    }

    // range les blocs modifies cote a cote dans une petite image
    private func atlas(_ pic: Picture, _ blocks: [Int], _ acols: Int, _ cols: Int, _ quality: Int) -> [UInt8]? {
        let arows = (blocks.count + acols - 1) / acols
        let aw = acols * 16, ah = arows * 16
        var out = [UInt8](repeating: 0, count: aw * ah * 4)
        out.withUnsafeMutableBytes { o in
            pic.pixels.withUnsafeBytes { a in
                for (n, b) in blocks.enumerated() {
                    let bx = b % cols, by = b / cols
                    let w = min(16, pic.width - bx * 16), h = min(16, pic.height - by * 16)
                    for y in 0..<16 {
                        // les bords sont repetes pour eviter les bavures de compression
                        let sy = by * 16 + min(y, h - 1)
                        let dst = (((n / acols) * 16 + y) * aw + (n % acols) * 16) * 4
                        memcpy(o.baseAddress! + dst, a.baseAddress! + (sy * pic.width + bx * 16) * 4, w * 4)
                        if w < 16 {
                            for x in w..<16 {
                                memcpy(o.baseAddress! + dst + x * 4, o.baseAddress! + dst + (w - 1) * 4, 4)
                            }
                        }
                    }
                }
            }
        }
        return encodeJPEG(out, width: aw, height: ah, quality: quality)
    }
}
