import ApplicationServices
import Foundation

setvbuf(stdout, nil, _IOLBF, 0)
let arguments = CommandLine.arguments
let testMode = arguments.contains("--test")   // image d'essai, aucune touche envoyee

var config = Config.load()
if let i = arguments.firstIndex(of: "--code"), i + 1 < arguments.count, let c = Int(arguments[i + 1]) {
    config.code = c
}

let injector = InputInjector(config: config, dryRun: testMode)
let aspect = testMode ? 1.6 : ScreenCapture.displayAspect()
let server = Server(config: config, input: injector, aspect: aspect)
if !testMode {
    server.canControl = { AXIsProcessTrusted() }
    server.cursor = {
        let b = CGDisplayBounds(CGMainDisplayID())
        let p = CGEvent(source: nil)?.location ?? CGPoint(x: b.midX, y: b.midY)
        return (min(1, max(0, Double((p.x - b.minX) / b.width))), min(1, max(0, Double((p.y - b.minY) / b.height))))
    }
}

// Mire : quatre quarts de couleur + un carre blanc qui se deplace
func testPicture(_ w: Int, _ h: Int, _ step: Int) -> Picture {
    var p = Picture(width: w, height: h)
    let colors: [[UInt8]] = [[0, 0, 200, 255], [0, 200, 0, 255], [200, 0, 0, 255], [128, 128, 128, 255]] // BGRA
    for y in 0..<h {
        for x in 0..<w {
            var c = colors[(y >= h / 2 ? 2 : 0) + (x >= w / 2 ? 1 : 0)]
            let sx = (step * 4) % (w - 16)
            if x >= w / 2 && x < w / 2 + 40 && y >= h / 2 && y < h / 2 + 40 { c = [0, 255, 255, 255] }
            if x >= sx && x < sx + 16 && y >= 8 && y < 24 { c = [255, 255, 255, 255] }
            for k in 0..<4 { p.pixels[(y * w + x) * 4 + k] = c[k] }
        }
    }
    return p
}

var testTimer: DispatchSourceTimer?
var capture: ScreenCapture?

func localAddresses() -> [String] {
    var list: [String] = []
    var first: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&first) == 0 else { return list }
    var p = first
    while let i = p {
        let name = String(cString: i.pointee.ifa_name)
        if let a = i.pointee.ifa_addr, a.pointee.sa_family == sa_family_t(AF_INET), name.hasPrefix("en") {
            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            if getnameinfo(a, socklen_t(a.pointee.sa_len), &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST) == 0 {
                list.append(String(cString: host))
            }
        }
        p = i.pointee.ifa_next
    }
    freeifaddrs(first)
    return list
}

// Ctrl+C : relacher les touches avant de quitter
signal(SIGINT, SIG_IGN)
let interrupt = DispatchSource.makeSignalSource(signal: SIGINT, queue: server.queue)
interrupt.setEventHandler { injector.releaseAll(); exit(0) }
interrupt.resume()

if testMode {
    let size = (1440, 900)
    var step = 0
    server.start()
    testTimer = DispatchSource.makeTimerSource(queue: server.queue)
    testTimer?.schedule(deadline: .now(), repeating: .milliseconds(33))
    testTimer?.setEventHandler {
        step += 1
        server.submit(testPicture(size.0, size.1, min(step, 60)))
    }
    testTimer?.resume()
    print("Mode essai, code \(config.code)")
} else {
    let screenOK = CGPreflightScreenCaptureAccess() || CGRequestScreenCaptureAccess()
    let prompt = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
    let controlOK = AXIsProcessTrustedWithOptions(prompt)
    if !controlOK {
        print("""
        ATTENTION : la souris et le clavier ne marcheront pas encore.
        Reglages Systeme > Confidentialite et securite > Accessibilite : active Terminal, puis relance.
        """)
    }
    if !screenOK {
        print("""
        Il manque l'autorisation de voir l'ecran.
        Reglages Systeme > Confidentialite et securite > Enregistrement de l'ecran : active Terminal,
        quitte Terminal completement (Cmd+Q) puis relance.
        """)
        exit(1)
    }
    let cap = ScreenCapture(queue: server.queue) { server.submit($0) }
    capture = cap
    // capture en "points" : necessaire pour zoomer en restant net
    let bounds = CGDisplayBounds(CGMainDisplayID())
    let size = (Int(bounds.width), Int(bounds.height))
    Task {
        do {
            try await cap.start(width: size.0, height: size.1)
        } catch {
            print("Capture impossible : \(error.localizedDescription)")
            exit(1)
        }
        server.queue.async { server.start() }
    }
    let addresses = localAddresses()
    print("""

    ===== Stream3DS =====
    Code a saisir sur la 3DS : \(String(format: "%04d", config.code))
    Adresse du Mac           : \(addresses.isEmpty ? "(pas de reseau)" : addresses.joined(separator: ", "))
    Reglages des touches     : \(Config.url.path)
    Laisse cette fenetre ouverte. Ctrl+C pour arreter.

    """)
}

// empeche le Mac de mettre le serveur au ralenti
let activity = ProcessInfo.processInfo.beginActivity(
    options: [.userInitiated, .latencyCritical, .idleDisplaySleepDisabled], reason: "Stream3DS")
dispatchMain()
