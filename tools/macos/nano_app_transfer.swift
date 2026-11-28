#if NANO_APP_TRANSFER
import CoreBluetooth
import SwiftUI

private final class AppTransferBeacon: NSObject, ObservableObject, CBPeripheralManagerDelegate {
    private var manager: CBPeripheralManager!
    @Published private(set) var hint = "Starting Bluetooth…"

    override init() {
        super.init()
        manager = CBPeripheralManager(delegate: self, queue: nil)
    }

    func peripheralManagerDidUpdateState(_ peripheral: CBPeripheralManager) {
        switch peripheral.state {
        case .poweredOn:
            guard let address = ClassicIdentity.localAddress else {
                hint = "macOS did not provide this Mac’s Bluetooth address."
                return
            }
            hint = "On the Nano, use Find Mac or enter \(address) in Mac Address."
            peripheral.startAdvertising([CBAdvertisementDataLocalNameKey: ClassicIdentity.beaconName(for: address)])
        case .poweredOff:
            hint = "Turn on Bluetooth in System Settings."
        case .unauthorized:
            hint = "Allow Nano App Transfer to use Bluetooth in Privacy & Security."
        case .unsupported:
            hint = "Bluetooth advertising is unavailable on this Mac."
        case .resetting, .unknown:
            hint = "Waiting for Bluetooth…"
        @unknown default:
            hint = "Bluetooth is unavailable."
        }
    }

    func peripheralManagerDidStartAdvertising(_ peripheral: CBPeripheralManager, error: Error?) {
        if let error {
            hint = ClassicIdentity.localAddress.map { "On the Nano, enter \($0) in Mac Address." }
                ?? "Could not advertise. \(error.localizedDescription)"
        }
    }
}

@main
private struct NanoAppTransfer: App {
    @StateObject private var beacon = AppTransferBeacon()

    var body: some Scene {
        Window("Nano App Transfer", id: "app-transfer") {
            ClassicAppTransferView(discoveryHint: beacon.hint)
                .frame(width: 440, height: 250)
        }
        .windowResizability(.contentSize)
    }
}
#endif
