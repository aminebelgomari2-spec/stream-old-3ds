import Foundation

// Reglages modifiables dans ~/.stream3ds.json (cree au premier lancement).
// Les noms de touches designent des POSITIONS de clavier QWERTY :
// sur un Mac AZERTY, "w a s d" correspond donc aux touches Z Q S D.
struct Config: Codable {
    var code: Int
    var mouseSpeed: Double          // pixels/s a fond de joystick (mode souris)
    var lookSpeed: Double           // pixels/s a fond de joystick (mode manette)
    var circlePad: [String]         // haut, bas, gauche, droite (mode manette)
    var game: [String: String]      // bouton -> touche (mode manette)
    var mouse: [String: String]     // bouton -> touche (mode souris)

    static func defaults() -> Config {
        Config(
            code: Int.random(in: 1000...9999),
            mouseSpeed: 1400,
            lookSpeed: 1100,
            circlePad: ["w", "s", "a", "d"],
            game: [
                "A": "space", "B": "shift", "X": "e", "Y": "r",
                "L": "rightclick", "R": "leftclick", "ZL": "q", "ZR": "f",
                "L3": "control", "R3": "v", "START": "escape", "SELECT": "tab", "MENU": "return",
                "UP": "up", "DOWN": "down", "LEFT": "left", "RIGHT": "right",
                "MOUSE_L": "leftclick", "MOUSE_R": "rightclick",
            ],
            mouse: [
                "A": "leftclick", "B": "rightclick", "X": "return", "Y": "escape",
                "L": "rightclick", "R": "leftclick", "ZL": "rightclick", "ZR": "leftclick",
                "START": "return", "SELECT": "tab",
                "UP": "up", "DOWN": "down", "LEFT": "left", "RIGHT": "right",
                "MOUSE_L": "leftclick", "MOUSE_R": "rightclick",
                "SCROLL_UP": "scrollup", "SCROLL_DOWN": "scrolldown", "ENTER": "return",
            ])
    }

    static var url: URL {
        FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".stream3ds.json")
    }

    static func load() -> Config {
        if let data = try? Data(contentsOf: url) {
            if let c = try? JSONDecoder().decode(Config.self, from: data) { return c }
            print("Attention : \(url.path) est invalide, reglages par defaut utilises (fichier non modifie).")
            return defaults()
        }
        let c = defaults()
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try? enc.encode(c).write(to: url)
        return c
    }
}
