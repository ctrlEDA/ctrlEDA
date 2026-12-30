#pragma once

#include <filesystem>

// The folder this program lies in, also when it was found through PATH or a link to it.
std::filesystem::path programFolder(const char* calledAs);
