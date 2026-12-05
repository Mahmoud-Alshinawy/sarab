#pragma once
#include <string>
#include <vector>
struct FakeShell { std::string cwd = "/"; std::vector<std::string> files; };
std::string respondChain(FakeShell& sh, const std::string& line);
bool isHighRisk(const std::string& cmd);
bool isWeakPassword(const std::string& pass);
