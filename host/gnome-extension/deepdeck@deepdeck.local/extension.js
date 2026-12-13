import Gio from 'gi://Gio';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const INTERFACE = `
<node>
  <interface name="org.deepdeck.Windows">
    <method name="List"><arg type="s" direction="out"/></method>
    <method name="Activate"><arg type="t" direction="in"/><arg type="b" direction="out"/></method>
    <method name="Pointer"><arg type="i" direction="out"/><arg type="i" direction="out"/></method>
  </interface>
</node>`;

export default class DeepDeckExtension {
    enable() {
        this._dbus = Gio.DBusExportedObject.wrapJSObject(INTERFACE, this);
        this._dbus.export(Gio.DBus.session, '/org/deepdeck/Windows');
    }

    disable() {
        this._dbus.unexport();
        this._dbus = null;
    }

    _windows() {
        return global.get_window_actors().map(actor => actor.meta_window);
    }

    List() {
        return JSON.stringify(this._windows().map(w => ({
            id: w.get_id(),
            title: w.get_title() ?? '',
            focused: w.has_focus(),
            app: w.get_wm_class() ?? '',
            pid: w.get_pid(),
            gtk_path: w.get_gtk_window_object_path(),
        })));
    }

    Activate(id) {
        const found = this._windows().find(w => w.get_id() === Number(id));
        if (!found)
            return false;
        Main.activateWindow(found);
        return true;
    }

    Pointer() {
        const [x, y] = global.get_pointer();
        return [Math.round(x), Math.round(y)];
    }
}
