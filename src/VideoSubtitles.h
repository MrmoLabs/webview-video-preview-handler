#pragma once

#include <filesystem>
#include <string>

std::filesystem::path FindVideoSubtitle(const std::filesystem::path& video);
std::wstring ReadVideoSubtitle(const std::filesystem::path& subtitle);
