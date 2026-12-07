#pragma once
#include <string>

namespace orchard::runtime {
bool read_runtime_password(const std::string& root, std::string& password, std::string& error);
bool change_runtime_password(const std::string& root, const std::string& password, std::string& error);
// True while an interrupted change left password.pending behind.
bool runtime_password_pending(const std::string& root);
// Asks macOS which password it accepts and keeps that one (needs the runtime awake).
bool reconcile_runtime_password(const std::string& root, std::string& error);
}
