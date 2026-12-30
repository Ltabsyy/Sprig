// SPDX-License-Identifier: MIT
#pragma once
#include <vector>
#include <string>
#include <cstdint>
#include <utility>
namespace sprig {
std::vector<std::string> arguments(int argc,char** argv);
std::string defaultProfile();
void startupError(const std::string& message);
std::string picturesFolder();
bool openFolder(const std::string& path);
void fileInfo(const std::string&,std::uint64_t&,std::string&,std::string&);
std::string humanSize(std::uint64_t bytes);
bool ctrlDown();
float scaleFactor();
std::pair<float,float> cursorPosition();
std::string boldFont();
int runHidden();
void windowLimits();
void setupWindow(bool (*closeRequest)());
void quit();
bool snapshot(const std::string& path);
}
