// SPDX-License-Identifier: MIT

#include "cli.hpp"

#include <errno.h>
#include <forward_list>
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

static void expandAtFile(
    char const *path,
    std::forward_list<std::string> &ownedArgs,
    std::vector<char *> &expandedArgv,
    Usage usage
) {
	std::filebuf file;
	if (!file.open(path, std::ios_base::in)) {
		int errnum = errno;
		fatalx("Failed to open at-file \"%s\": %s", path, strerror(errnum));
		usage.printAndExit(1);
	}

	for (bool positional = false;;) {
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
			std::string arg;
			for (; c != EOF && !isWhitespace(c); c = file.sbumpc()) {
				arg += c;
			}

			if (arg == "--") {
				// If '--' is passed, process the remaining arg(s) as positional in this file;
				// do not collect the '--' as an argument itself
				positional = true;
			} else if (!positional && arg[0] == '@') {
				// An argument starting with an '@' is an at-file; expand its contents recursively
				expandAtFile(&arg.c_str()[1], ownedArgs, expandedArgv, usage);
			} else {
				// Just collect ordinary arguments
				ownedArgs.push_front(std::move(arg));
				// For argument pointers, `.data()` is non-`const` and still NUL-terminated
				expandedArgv.push_back(ownedArgs.front().data());
			}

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
	// Use a `forward_list` to prevent reallocation so `expandedArgv` values stay valid
	std::forward_list<std::string> ownedArgs;

	// Stores pointers, either from `argv` or to strings' `.data()` in `ownedArgs`
	std::vector<char *> expandedArgv;
	expandedArgv.reserve(argc + 1);

	// Collect the arguments as an argv of C string pointers that `getopt` can handle,
	// expanding any at-files before a '--' argument
	bool positional = false;
	for (int i = 0; i < argc; ++i) {
		char *arg = argv[i];
		if (!strcmp(arg, "--")) {
			// If '--' is passed, process the remaining arg(s) as positional;
			// at the top level, the '--' is collected as an argument itself
			positional = true;
		}
		if (!positional && arg[0] == '@') {
			// An argument starting with an '@' is an at-file; expand its contents
			expandAtFile(&arg[1], ownedArgs, expandedArgv, usage);
		} else {
			// Just collect ordinary arguments
			expandedArgv.push_back(arg);
		}
	}

	int expandedArgc = expandedArgv.size();

	expandedArgv.push_back(nullptr); // Don't forget the arg vector terminator!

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
