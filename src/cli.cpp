// SPDX-License-Identifier: MIT

#include "cli.hpp"

#include <errno.h>
#include <fstream>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "diagnostics.hpp" // fatalx
#include "extern/getopt.hpp"
#include "usage.hpp"
#include "util.hpp" // isBlankSpace

using namespace std::literals;

static void collectArg(
    std::string &&arg, std::vector<std::string> &expanded, bool &positional, Usage usage
) {
	// If '--' is passed, process the remaining arg(s) as positional
	if (arg == "--") {
		positional = true;
	}

	// Just collect ordinary arguments
	if (positional || arg[0] != '@') {
		expanded.push_back(std::move(arg));
		return;
	}

	// An argument starting with an '@' is an at-file; read its contents
	std::filebuf file;
	if (char const *path = &arg.c_str()[1]; !file.open(path, std::ios_base::in)) {
		int errnum = errno;
		fatalx("Failed to open at-file \"%s\": %s", path, strerror(errnum));
		usage.printAndExit(1);
	}

	for (;;) {
		int c = file.sbumpc();

		// First, discard any leading blank space
		while (isBlankSpace(c)) {
			c = file.sbumpc();
		}

		// If it's a comment, discard everything until EOL
		if (c == '#') {
			c = file.sbumpc();
			while (c != EOF && !isNewline(c)) {
				c = file.sbumpc();
			}
		}

		if (c == EOF) {
			return;
		} else if (isNewline(c)) {
			continue; // Start processing the next line
		}

		// Alright, now we can parse the line
		do {
			// Read one argument (until the next whitespace char).
			// We know there is one because we already have its first character in `c`.
			std::string argBuffer;
			for (; c != EOF && !isWhitespace(c); c = file.sbumpc()) {
				argBuffer += c;
			}

			// Process the argument, allowing recursive at-file expansion
			collectArg(std::move(argBuffer), expanded, positional, usage);

			// Discard blank space until the next argument (candidate)
			while (isBlankSpace(c)) {
				c = file.sbumpc();
			}
		} while (c != EOF && !isNewline(c)); // End if we reached EOL
	}
}

void cli_ParseArgs(
    int argc,
    char *argv[],
    char const *shortOpts,
    option const *longOpts,
    void (*parseArg)(int, char *),
    Usage usage
) {
	// Collect the arguments as owned strings, expanding any at-files
	std::vector<std::string> expanded;
	expanded.reserve(argc);
	bool positional = false;
	for (int i = 0; i < argc; ++i) {
		collectArg(argv[i], expanded, positional, usage);
	}

	// Collect the arguments as an argv of C string pointers that `getopt` can handle
	std::vector<char *> expandedArgv;
	expandedArgv.reserve(expanded.size() + 1);
	for (std::string &arg : expanded) {
		expandedArgv.push_back(arg.data()); // `.data()` is non-`const` and still NUL-terminated
	}
	expandedArgv.push_back(nullptr);    // Don't forget the arg vector terminator!
	int expandedArgc = expanded.size(); // Don't count the `nullptr` arg vector terminator!

	// Parse each expanded argument
	std::string optString = "-"s + shortOpts; // Request positional arguments with a leading '-'
	for (int ch;
	     (ch =
	          musl_getopt_long_only(expandedArgc, expandedArgv.data(), optString.c_str(), longOpts))
	     != -1;) {
		parseArg(ch, musl_optarg);
	}

	// Parse any remaining arg(s) as positional
	if (musl_optind != expandedArgc) {
		assume(musl_optind < expandedArgc);
		for (int i = musl_optind; i < expandedArgc; ++i) {
			parseArg(1, expandedArgv[i]); // Positional argument
		}
	}
}
