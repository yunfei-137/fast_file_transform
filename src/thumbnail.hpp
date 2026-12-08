#pragma once

#include <filesystem>
#include <optional>
#include <string>

std::optional<std::string> thumbnail(const std::filesystem::path& path);
