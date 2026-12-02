#pragma once
#include <3ds.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <unistd.h>

extern bool var_is_new3ds;
extern double var_forward_buffer_ratio;

struct TestLogger {
	void info(const std::string &, const std::string &) {}
	void warning(const std::string &, const std::string &) {}
	void error(const std::string &, const std::string &) {}
};
extern TestLogger logger;
