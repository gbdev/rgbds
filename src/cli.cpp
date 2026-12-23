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
    std::forward_list<std::string> &expandedArgs,
    std::vector<char *> &optArgv,
    std::vector<char *> &positionalArgs,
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
			while (c != std::filebuf::traits_type::eof() && !isNewline(c)) {
				c = file.sbumpc();
			}
		}

		if (c == std::filebuf::traits_type::eof()) {
			return;
		} else if (isNewline(c)) {
			continue; // Start processing the next line
		}

		// Alright, now we can parse the line
		do {
			// Read one argument (until the next whitespace char).
			// We know there is one because we already have its first character in `c`.
			std::string arg;
			for (; c != std::filebuf::traits_type::eof() && !isWhitespace(c); c = file.sbumpc()) {
				arg += c;
			}

			if (!positional && arg == "--") {
				// If '--' is passed, process the remaining arg(s) as positional in this file;
				// do not collect the '--' as an argument itself
				positional = true;
			} else if (!positional && arg[0] == '@') {
				// An argument starting with an '@' is an at-file; expand its contents recursively
				expandAtFile(&arg.c_str()[1], expandedArgs, optArgv, positionalArgs, usage);
			} else {
				// Just collect ordinary arguments
				expandedArgs.push_front(std::move(arg));
				// For argument pointers, `.data()` is non-`const` and still NUL-terminated
				(positional ? positionalArgs : optArgv).push_back(expandedArgs.front().data());
			}

			// Discard blank space until the next argument (candidate)
			while (isBlankSpace(c)) {
				c = file.sbumpc();
			}
		} while (c != std::filebuf::traits_type::eof() && !isNewline(c)); // End if we reached EOL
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
	// Use a `forward_list` to prevent reallocation so `.data()` pointers stay valid
	std::forward_list<std::string> expandedArgs;

	// Stores pointers, either from `argv` or to strings' `.data()` in `expandedArgs`
	std::vector<char *> optArgv, positionalArgs;
	optArgv.reserve(argc + 1); // Reserve enough space for the arg vector terminator

	// Collect the arguments as an argv of C string pointers that `getopt` can handle,
	// expanding any at-files before a '--' argument
	bool positional = false;
	for (int i = 0; i < argc; ++i) {
		if (char *arg = argv[i]; !positional && !strcmp(arg, "--")) {
			// If '--' is passed, process the remaining arg(s) as positional;
			// do not collect the '--' as an argument itself
			positional = true;
		} else if (!positional && arg[0] == '@') {
			// An argument starting with an '@' is an at-file; expand its contents
			expandAtFile(&arg[1], expandedArgs, optArgv, positionalArgs, usage);
		} else {
			// Just collect ordinary arguments
			(positional ? positionalArgs : optArgv).push_back(arg);
		}
	}

	int optArgc = optArgv.size();
	optArgv.push_back(nullptr); // Don't forget the arg vector terminator!

	// Parse the expanded option arguments with `getopt`.
	// Request positional arguments with a leading '-'.
	for (std::string optString = "-"s + shortOpts; musl_optind < optArgc;) {
		int ch = musl_getopt_long_only(optArgc, optArgv.data(), optString.c_str(), longOpts);
		if (ch == -1) {
			break;
		}
		parseArg(ch, musl_optarg);
	}

	// Parse any remaining positional arguments from `argv`
	while (musl_optind < optArgc) {
		parseArg(1, optArgv[musl_optind++]);
	}

	// Parse the expanded positional arguments from at-files
	for (char *arg : positionalArgs) {
		parseArg(1, arg);
	}
}
