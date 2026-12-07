function reportWindow(win) {
    if (!win) {
        return;
    }
    var cls = win.resourceClass ? String(win.resourceClass) : "";
    var name = win.resourceName ? String(win.resourceName) : "";
    var caption = win.caption ? String(win.caption) : "";
    callDBus(
        "org.sidescrollmapper.Daemon",
        "/org/sidescrollmapper/Daemon",
        "org.sidescrollmapper.Daemon",
        "ActiveWindowChanged",
        cls,
        name,
        caption
    );
}

workspace.windowActivated.connect(reportWindow);
if (workspace.activeWindow) {
    reportWindow(workspace.activeWindow);
}
