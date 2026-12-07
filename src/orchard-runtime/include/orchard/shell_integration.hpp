#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace orchard::runtime {

// Extracts the highest-resolution PNG chunk (ic10/ic09/ic08/ic07) from an Apple .icns file
// and writes a valid Windows .ico file (PNG-in-ICO format supported since Windows Vista).
bool convert_icns_to_ico(const std::string& icns_path, const std::string& ico_out_path);

// Adds an installed Mac app to the Start menu (top level) and the Desktop with its own icon and
// taskbar identity. The shortcuts run orchardlaunch.exe <bundle_id>, which wakes the runtime if needed.
bool create_app_start_menu_shortcut(const std::string& app_name,
                                    const std::string& bundle_id,
                                    const std::string& ico_path,
                                    std::string& out_lnk_path);

// Registers HKCU\Software\Classes file associations for .dmg, .pkg, and .app
// so double-clicking them in Windows Explorer invokes `orchard.exe open "%1"` (no admin required).
// Removes the Start menu and Desktop shortcuts of an app.
void remove_app_shortcuts(const std::string& app_name, const std::string& bundle_id);

bool register_windows_shell_associations(const std::string& orchard_exe_path, std::string& err);

// Uninstall: deletes the .lnk files directly in dirs that start `launcher` (any app) and returns
// how many. Shortcuts of other programs, or of another Orchard copy, are left alone.
int remove_launcher_shortcuts_in(const std::vector<std::filesystem::path>& dirs, const std::wstring& launcher);

// Uninstall: removes what this installation (the orchardlaunch.exe next to the running program) added
// to Windows: every Mac app's Start menu and Desktop shortcut, the .dmg/.pkg/.app associations and
// the start-at-sign-in entry. Entries another program or Orchard copy has taken over since stay.
void remove_windows_shell_integration();

// Before the rename Orchard's programs were wsmlaunch.exe, WsmManager.exe, wsm.exe and wsmd.exe,
// installed in %LOCALAPPDATA%\Programs\WSM by default. Shortcuts that still point there (the Mac
// apps' own in `dirs`: Start menu, Desktop, pinned to the taskbar) are pointed at this
// installation in `root`, with their icons; old_roots are the folders it may have been in. Only a
// shortcut whose target no longer exists changes. Returns how many did.
int migrate_wsm_shortcuts_in(const std::vector<std::filesystem::path>& dirs, const std::filesystem::path& root,
                             const std::vector<std::filesystem::path>& old_roots);
// The same for the user's Start menu, Desktop and taskbar, and the start-at-sign-in entry under
// its old name "WSM" goes (orchardd writes its own). At every start of orchardd: cheap when done.
void migrate_from_wsm(const std::filesystem::path& root);

} // namespace orchard::runtime
