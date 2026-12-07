// SPDX-License-Identifier: MIT

#ifndef RGBDS_VERBOSITY_HPP
#define RGBDS_VERBOSITY_HPP

#include <stdarg.h>
#include <stdio.h>

#include "helpers.hpp" // Procedure
#include "style.hpp"

#ifdef LCOV_COVERAGE
	// Do not report code coverage for usages of this macro
	#define verbosePrint(level, ...) checkVerbosity(level)
#else
	// This macro does not evaluate its arguments unless the condition is true.
	#define verbosePrint(level, ...) \
		do { \
			if (checkVerbosity(level)) { \
				printVerbosely(__VA_ARGS__); \
			} \
		} while (0)
#endif

enum Verbosity {
	VERB_NONE,   // 0. Default, no extra output
	VERB_CONFIG, // 1. Basic configuration, after parsing CLI options
	VERB_NOTICE, // 2. Before significant actions
	VERB_INFO,   // 3. Some intermediate action results
	VERB_DEBUG,  // 4. Internals useful for debugging
	VERB_TRACE,  // 5. Step-by-step algorithm details
	VERB_VVVVVV, // 6. What, can't I have a little fun?
};

void incrementVerbosity();
bool checkVerbosity(Verbosity level);

[[gnu::format(printf, 1, 2)]]
void printVerbosely(char const *fmt, ...);

#ifdef LCOV_COVERAGE
	// Do not report code coverage for usages of this macro
	#define verboseDo(level, ...) checkVerbosity(level)
#else
void verboseDo(Verbosity level, Procedure<> auto callback) {
	if (checkVerbosity(level)) {
		style_Set(stderr, STYLE_MAGENTA, false);
		callback();
		style_Reset(stderr);
	}
}
#endif

void printVVVVVVerbosity();

#endif // RGBDS_VERBOSITY_HPP
