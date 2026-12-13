"""Bluetooth link to the DeepDeck on Linux, through BlueZ.

Another system needs the same three things: start(), send() and the two
callbacks, on_message(bytes) and on_link(bool).
"""
import threading

from gi.repository import Gio, GLib

RX = "d33bdeca-0001-4a1d-9c5e-a6e27de0c0de"
TX = "d33bdeca-0002-4a1d-9c5e-a6e27de0c0de"
BLUEZ, PROPS, CHAR, DEVICE = ("org.bluez", "org.freedesktop.DBus.Properties",
                              "org.bluez.GattCharacteristic1", "org.bluez.Device1")


class Link:
    def __init__(self, on_message, on_link):
        self.on_message, self.on_link = on_message, on_link
        self.rx = self.tx = self.device = None
        self.bus = Gio.bus_get_sync(Gio.BusType.SYSTEM)

    def start(self):
        self.bus.signal_subscribe(BLUEZ, PROPS, "PropertiesChanged", None, None,
                                  Gio.DBusSignalFlags.NONE, self._changed)
        self._look()
        GLib.timeout_add_seconds(3, self._look)
        threading.Thread(target=GLib.MainLoop().run, daemon=True).start()

    def send(self, data):
        """@return False if there is no link"""
        rx = self.rx
        if rx is None:
            return False
        try:
            self._call(rx, CHAR, "WriteValue", GLib.Variant("(aya{sv})", (data, {"type": GLib.Variant("s", "request")})))
            return True
        except GLib.Error as error:
            print("send failed:", error.message)
            self._lost()
            return False

    def _call(self, path, interface, method, args=None):
        return self.bus.call_sync(BLUEZ, path, interface, method, args, None, Gio.DBusCallFlags.NONE, 5000, None)

    def _look(self):
        if self.rx is None:
            try:
                self._connect()
            except GLib.Error as error:
                print("link:", error.message)
        return True

    def _connect(self):
        objects = self._call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects").unpack()[0]
        found = {}
        for path, interfaces in objects.items():
            uuid = interfaces.get(CHAR, {}).get("UUID")
            if uuid in (RX, TX):
                found[uuid] = path
        if len(found) < 2:
            return
        device = found[RX].split("/service")[0]
        if not objects[device][DEVICE]["Connected"] or not objects[device][DEVICE]["ServicesResolved"]:
            return
        self.tx, self.device = found[TX], device
        self._call(self.tx, CHAR, "StartNotify")
        self.rx = found[RX]
        self.on_link(True)

    def _lost(self):
        if self.rx is not None:
            self.rx = None
            self.on_link(False)

    def _changed(self, _bus, _sender, path, _interface, _signal, args):
        interface, values, _ = args.unpack()
        if path == self.tx and interface == CHAR:
            if "Value" in values:
                self.on_message(bytes(values["Value"]))
            if values.get("Notifying") is False:
                self._lost()
        elif path == self.device and interface == DEVICE and values.get("Connected") is False:
            self._lost()
