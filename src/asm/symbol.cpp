// SPDX-License-Identifier: MIT

#include "asm/symbol.hpp"

#include <algorithm>
#include <errno.h>
#include <inttypes.h>
#include <memory>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <time.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

#include "backtrace.hpp"
#include "diagnostics.hpp"
#include "helpers.hpp" // assume
#include "util.hpp"
#include "version.hpp"

#include "asm/fstack.hpp"
#include "asm/intern.hpp"
#include "asm/lexer.hpp"
#include "asm/macro.hpp"
#include "asm/main.hpp"
#include "asm/output.hpp"
#include "asm/section.hpp"
#include "asm/warning.hpp"

using namespace std::literals;

static std::unordered_map<InternedStr, Symbol> symbols;
static std::unordered_set<InternedStr> purgedSymbols;

static Symbol const *globalScope = nullptr; // Current section's global label scope
static Symbol const *localScope = nullptr;  // Current section's local label scope

static Symbol *PCSymbol;
static Symbol *NARGSymbol;
static Symbol *SCOPESymbol;
static Symbol *globalScopeSymbol;
static Symbol *localScopeSymbol;
static Symbol *RSSymbol;
static Symbol *CYCLESSymbol;

static InternedStr PCName;
static InternedStr globalScopeName;
static InternedStr localScopeName;

static char savedTIME[256];
static char savedDATE[256];
static char savedTIMESTAMP_ISO8601_LOCAL[256];
static char savedTIMESTAMP_ISO8601_UTC[256];

bool sym_IsPC(Symbol const *sym) {
	return sym == PCSymbol;
}

bool sym_IsDotScope(InternedStr symName) {
	// Label scopes `.` and `..` are the only nonlocal identifiers that start with a dot.
	// Three or more dots are considered a nonsensical local label.
	return symName == globalScopeName || symName == localScopeName;
}

void sym_ForEach(void (*callback)(Symbol &)) {
	for (auto &it : symbols) {
		callback(it.second);
	}
}

static int32_t NARGCallback() {
	if (MacroArgs const *macroArgs = fstk_GetCurrentMacroArgs(); macroArgs) {
		return macroArgs->nbArgs();
	} else {
		error("`_NARG` has no value outside of a macro");
		return 0;
	}
}

static std::shared_ptr<std::string> SCOPECallback() {
	if (localScope) {
		return std::make_shared<std::string>(localScopeName.str());
	} else if (globalScope) {
		return std::make_shared<std::string>(globalScopeName.str());
	} else {
		if (!sect_GetSymbolSection()) {
			error("`__SCOPE__` has no value outside of a section");
		}
		return std::make_shared<std::string>("");
	}
}

static std::shared_ptr<std::string> globalScopeCallback() {
	if (!globalScope) {
		error("`.` has no value outside of a label scope");
		return std::make_shared<std::string>("");
	}
	return std::make_shared<std::string>(globalScope->name.str());
}

static std::shared_ptr<std::string> localScopeCallback() {
	if (!localScope) {
		error("`..` has no value outside of a local label scope");
		return std::make_shared<std::string>("");
	}
	return std::make_shared<std::string>(localScope->name.str());
}

static int32_t CYCLESCallback() {
	Section *section = sect_GetSymbolSection();
	if (!section) {
		error("`__CYCLES__` has no value outside of a section");
		return 0;
	}
	return static_cast<int32_t>(section->cyclesCounter);
}

static int32_t PCCallback() {
	return sect_GetSymbolSection()->org + sect_GetSymbolOffset();
}

int32_t Symbol::getValue() const {
	assume(std::holds_alternative<int32_t>(data) || std::holds_alternative<int32_t (*)()>(data));
	if (auto *value = std::get_if<int32_t>(&data); value) {
		return type == SYM_LABEL ? *value + getSection()->org : *value;
	}
	return getOutputValue();
}

int32_t Symbol::getOutputValue() const {
	if (auto *value = std::get_if<int32_t>(&data); value) {
		return *value;
	} else if (auto *callback = std::get_if<int32_t (*)()>(&data); callback) {
		return (*callback)();
	} else {
		return 0;
	}
}

ContentSpan const &Symbol::getMacro() const {
	assume(std::holds_alternative<ContentSpan>(data));
	return std::get<ContentSpan>(data);
}

std::shared_ptr<std::string> Symbol::getEqus() const {
	assume(
	    std::holds_alternative<std::shared_ptr<std::string>>(data)
	    || std::holds_alternative<std::shared_ptr<std::string> (*)()>(data)
	);
	if (auto *callback = std::get_if<std::shared_ptr<std::string> (*)()>(&data); callback) {
		return (*callback)();
	}
	return std::get<std::shared_ptr<std::string>>(data);
}

// Meant to be called last in an `errorNoTrace` callback
static void printBacktraces(Symbol const &sym) {
	putc('\n', stderr);
	fstk_TraceCurrent();
	fputs("    and also:\n", stderr);
	if (sym.src) {
		trace_PrintFstackNodeBacktrace(*sym.src, sym.fileLine);
	} else {
		fprintf(stderr, "    at <%s>\n", sym.isBuiltin ? "builtin" : "command-line");
	}
}

static void updateSymbolFilename(Symbol &sym) {
	std::shared_ptr<FileStackNode> oldSrc = std::move(sym.src);
	sym.src = fstk_GetFileStack();
	sym.fileLine = sym.src ? lexer_GetLineNo() : 0;

	// If the old node was registered, ensure the new one is too
	if (oldSrc && oldSrc->isReferenced()) {
		out_RegisterNode(sym.src);
	}
}

static void alreadyDefinedError(Symbol const &sym, char const *asType) {
	auto suggestion = [&]() {
		std::string s;
		if (auto const &contents = sym.type == SYM_EQUS ? sym.getEqus() : nullptr;
		    contents && isValidSymbolIdentifier(contents->c_str())) {
			s.append(" (should it be {interpolated} to define its contents \"");
			s.append(*contents);
			s.append("\"?)");
		}
		return s;
	};

	if (sym.isBuiltin) {
		if (sym_FindScopedValidSymbol(sym.name)) {
			if (std::string s = suggestion(); asType) {
				error("`%s` already defined as built-in %s%s", sym.name.c_str(), asType, s.c_str());
			} else {
				error("`%s` already defined as built-in%s", sym.name.c_str(), s.c_str());
			}
		} else {
			// `DEF()` would return false, so we should not claim the symbol is already defined,
			// nor suggest to interpolate it
			if (asType) {
				error("`%s` is reserved for a built-in %s symbol", sym.name.c_str(), asType);
			} else {
				error("`%s` is reserved for a built-in symbol", sym.name.c_str());
			}
		}
	} else {
		errorNoTrace([&]() {
			fprintf(stderr, "`%s` already defined", sym.name.c_str());
			if (asType) {
				fprintf(stderr, " as %s", asType);
			}
			fputs(suggestion().c_str(), stderr);
			printBacktraces(sym);
		});
	}
}

static void redefinedError(Symbol const &sym) {
	assume(sym.isBuiltin);
	if (sym_FindScopedValidSymbol(sym.name)) {
		error("Built-in symbol `%s` cannot be redefined", sym.name.c_str());
	} else {
		// `DEF()` would return false, so we should not imply the symbol is already defined
		error("`%s` is reserved for a built-in symbol", sym.name.c_str());
	}
}

static void assumeAlreadyExpanded(InternedStr symName) {
	// Either the symbol name is `Global.local` or entirely '.'s (for scopes `.` and `..`),
	// but cannot be unqualified `.local` or more than two '.'s
	assume(!symName.str().starts_with('.') || sym_IsDotScope(symName));
}

static Symbol &createSymbol(InternedStr symName) {
	assumeAlreadyExpanded(symName);

	static uint32_t nextDefIndex = 0;

	Symbol &sym = symbols[symName];

	sym.name = symName;
	sym.isBuiltin = false;
	sym.isExported = false;
	sym.isQuiet = false;
	sym.section = nullptr;
	sym.src = fstk_GetFileStack();
	sym.fileLine = sym.src ? lexer_GetLineNo() : 0;
	sym.ID = UINT32_MAX;
	sym.defIndex = nextDefIndex++;

	return sym;
}

static bool isAutoScoped(InternedStr symName) {
	// `globalScope` should be global if it's defined
	assume(!globalScope || globalScope->name.str().find('.') == std::string::npos);
	// `localScope` should be qualified local if it's defined
	assume(!localScope || localScope->name.str().find('.') != std::string::npos);

	size_t dotPos = symName.str().find('.');

	// If there are no dots, it's not a local label
	if (dotPos == std::string::npos) {
		return false;
	}

	// Label scopes `.` and `..` are the only nonlocal identifiers that start with a dot
	if (sym_IsDotScope(symName)) {
		return false;
	}

	// Check for nothing after the dot
	if (dotPos == symName.str().length() - 1) {
		fatal("`%s` is a nonsensical reference to an empty local label", symName.c_str());
	}

	// Check for more than one dot
	if (symName.str().find('.', dotPos + 1) != std::string::npos) {
		fatal("`%s` is a nonsensical reference to a nested local label", symName.c_str());
	}

	// Check for already-qualified local label
	if (dotPos > 0) {
		return false;
	}

	// Check for unqualifiable local label
	if (!globalScope) {
		fatal("Unqualified local label `%s` in main scope", symName.c_str());
	}

	return true;
}

static InternedStr expandedSymName(InternedStr symName) {
	return isAutoScoped(symName) ? intern(globalScope->name.str() + symName.str()) : symName;
}

Symbol *sym_FindExactSymbol(InternedStr symName) {
	assumeAlreadyExpanded(symName);

	auto search = symbols.find(symName);
	return search != symbols.end() ? &search->second : nullptr;
}

Symbol *sym_FindScopedSymbol(InternedStr symName) {
	return sym_FindExactSymbol(expandedSymName(symName));
}

Symbol *sym_FindScopedValidSymbol(InternedStr symName) {
	Symbol *sym = sym_FindScopedSymbol(symName);

	// `@` has no value outside of a section
	if (sym_IsPC(sym) && !sect_GetSymbolSection()) {
		return nullptr;
	}
	// `_NARG` has no value outside of a macro
	if (sym == NARGSymbol && !fstk_GetCurrentMacroArgs()) {
		return nullptr;
	}
	// `.` has no value outside of a global label scope
	if (sym == globalScopeSymbol && !globalScope) {
		return nullptr;
	}
	// `..` has no value outside of a local label scope
	if (sym == localScopeSymbol && !localScope) {
		return nullptr;
	}
	// `__SCOPE__` has no value outside of a section
	if (sym == SCOPESymbol && !sect_GetSymbolSection()) {
		return nullptr;
	}
	// `__CYCLES__` has no value outside of a section
	if (sym == CYCLESSymbol && !sect_GetSymbolSection()) {
		return nullptr;
	}

	return sym;
}

Symbol const *sym_GetPC() {
	return PCSymbol;
}

void sym_Purge(InternedStr symName) {
	Symbol *sym = sym_FindScopedValidSymbol(symName);

	if (!sym) {
		if (sym_IsPurgedScoped(symName)) {
			error("Undefined symbol `%s` was already purged", symName.c_str());
		} else {
			error("Undefined symbol `%s`", symName.c_str());
		}
	} else if (sym->isBuiltin) {
		error("Built-in symbol `%s` cannot be purged", symName.c_str());
	} else if (sym->isReferenced()) {
		error("Symbol `%s` is referenced and thus cannot be purged", symName.c_str());
	} else {
		if (sym->isExported) {
			warning(WARNING_PURGE_1, "Purging an exported symbol `%s`", symName.c_str());
		} else if (sym->isLabel()) {
			warning(WARNING_PURGE_2, "Purging a label `%s`", symName.c_str());
		}
		// Do not keep a reference to the label after purging it
		if (sym == globalScope) {
			globalScope = nullptr;
		}
		if (sym == localScope) {
			localScope = nullptr;
		}
		purgedSymbols.emplace(sym->name);
		symbols.erase(sym->name);
	}
}

bool sym_IsPurgedExact(InternedStr symName) {
	assumeAlreadyExpanded(symName);

	return purgedSymbols.find(symName) != purgedSymbols.end();
}

bool sym_IsPurgedScoped(InternedStr symName) {
	return sym_IsPurgedExact(expandedSymName(symName));
}

int32_t sym_GetRSValue() {
	return RSSymbol->getOutputValue();
}

void sym_SetRSValue(int32_t value) {
	updateSymbolFilename(*RSSymbol);
	RSSymbol->data = value;
}

void sym_IncrementCYCLESValue(uint32_t delta) {
	// Calling this with no active section is an assembly error,
	// but it will already have been reported
	// by the instruction emission.
	if (Section *section = sect_GetSymbolSection(); section) {
		section->cyclesCounter += delta;
	}
}

uint32_t Symbol::getConstantValue() const {
	if (isConstant()) {
		return getValue();
	}

	if (sym_IsPC(this)) {
		assume(getSection()); // There's no way to reach here from outside of a section
		error("PC does not have a constant value; the current section is not fixed");
	} else {
		error("`%s` does not have a constant value", name.c_str());
	}
	return 0;
}

std::pair<Symbol const *, Symbol const *> sym_GetCurrentLabelScopes() {
	return {globalScope, localScope};
}

void sym_SetCurrentLabelScopes(std::pair<Symbol const *, Symbol const *> newScopes) {
	globalScope = std::get<0>(newScopes);
	localScope = std::get<1>(newScopes);

	// `globalScope` should be global if it's defined
	assume(!globalScope || globalScope->name.str().find('.') == std::string::npos);
	// `localScope` should be qualified local if it's defined
	assume(!localScope || localScope->name.str().find('.') != std::string::npos);
}

void sym_ResetCurrentLabelScopes() {
	globalScope = nullptr;
	localScope = nullptr;
}

static Symbol *createNonrelocSymbol(InternedStr symName, bool numeric) {
	Symbol *sym = sym_FindExactSymbol(symName);

	if (!sym) {
		sym = &createSymbol(symName);
		purgedSymbols.erase(sym->name);
	} else if (sym->isDefined()) {
		alreadyDefinedError(*sym, nullptr);
		return nullptr; // Don't allow overriding the symbol, that'd be bad!
	} else if (!numeric) {
		// The symbol has already been referenced, but it's not allowed
		errorNoTrace([&]() {
			fprintf(stderr, "`%s` already referenced", symName.c_str());
			printBacktraces(*sym);
		});
		return nullptr; // Don't allow overriding the symbol, that'd be bad!
	}

	return sym;
}

Symbol *sym_AddEqu(InternedStr symName, int32_t value) {
	Symbol *sym = createNonrelocSymbol(symName, true);

	if (!sym) {
		return nullptr;
	}

	sym->type = SYM_EQU;
	sym->data = value;

	return sym;
}

Symbol *sym_RedefEqu(InternedStr symName, int32_t value) {
	Symbol *sym = sym_FindExactSymbol(symName);

	if (!sym) {
		return sym_AddEqu(symName, value);
	}

	if (sym->isDefined() && sym->type != SYM_EQU) {
		alreadyDefinedError(*sym, "non-`EQU`");
		return nullptr;
	} else if (sym->isBuiltin) {
		redefinedError(*sym);
		return nullptr;
	}

	updateSymbolFilename(*sym);
	sym->type = SYM_EQU;
	sym->data = value;

	return sym;
}

Symbol *sym_AddString(InternedStr symName, std::shared_ptr<std::string> str) {
	Symbol *sym = createNonrelocSymbol(symName, false);

	if (!sym) {
		return nullptr;
	}

	sym->type = SYM_EQUS;
	sym->data = str;
	return sym;
}

Symbol *sym_RedefString(InternedStr symName, std::shared_ptr<std::string> str) {
	Symbol *sym = sym_FindExactSymbol(symName);

	if (!sym) {
		return sym_AddString(symName, str);
	}

	if (sym->type != SYM_EQUS) {
		if (sym->isDefined()) {
			alreadyDefinedError(*sym, "non-`EQUS`");
		} else {
			errorNoTrace([&]() {
				fprintf(stderr, "`%s` already referenced", symName.c_str());
				printBacktraces(*sym);
			});
		}
		return nullptr;
	} else if (sym->isBuiltin) {
		redefinedError(*sym);
		return nullptr;
	}

	updateSymbolFilename(*sym);
	sym->data = str;

	return sym;
}

Symbol *sym_AddVar(InternedStr symName, int32_t value) {
	Symbol *sym = sym_FindExactSymbol(symName);

	if (!sym) {
		sym = &createSymbol(symName);
	} else if (sym->isDefined() && sym->type != SYM_VAR) {
		alreadyDefinedError(*sym, sym->type == SYM_LABEL ? "label" : "constant");
		return sym;
	} else if (sym == CYCLESSymbol) {
		if (Section *section = sect_GetSymbolSection(); section) {
			// This does not call `updateSymbolFilename` because `__CYCLES__` should stay as a
			// built-in symbol, not registered for output in the object file.
			section->cyclesCounter = static_cast<uint32_t>(value);
		} else {
			error("`__CYCLES__` has no value outside of a section");
		}
		return sym;
	} else {
		updateSymbolFilename(*sym);
	}

	sym->type = SYM_VAR;
	sym->data = value;

	return sym;
}

static Symbol *addLabel(InternedStr symName) {
	assumeAlreadyExpanded(symName);

	Section *section = sect_GetSymbolSection();
	if (!section) {
		error("Cannot define label `%s` outside of a `SECTION`", symName.c_str());
		return nullptr;
	}

	Symbol *sym = sym_FindExactSymbol(symName);

	if (!sym) {
		sym = &createSymbol(symName);
	} else if (sym->isDefined()) {
		alreadyDefinedError(*sym, nullptr);
		return nullptr;
	} else {
		updateSymbolFilename(*sym);
	}

	// If the symbol already exists as a ref, just "take over" it
	sym->type = SYM_LABEL;
	sym->data = static_cast<int32_t>(sect_GetSymbolOffset());
	// Don't export anonymous labels
	if (options.exportAll && !symName.str().starts_with('!')) {
		sym->isExported = true;
	}
	sym->section = section;

	return sym;
}

Symbol *sym_AddLocalLabel(InternedStr symName) {
	// The symbol name should be local, qualified or not
	assume(symName.str().find('.') != std::string::npos);

	Symbol *sym = addLabel(expandedSymName(symName));

	if (sym) {
		localScope = sym;
	}

	return sym;
}

Symbol *sym_AddLabel(InternedStr symName) {
	// The symbol name should be global
	assume(symName.str().find('.') == std::string::npos);

	Symbol *sym = addLabel(symName);

	if (sym) {
		globalScope = sym;
		// A new global scope resets the local scope
		localScope = nullptr;
	}

	return sym;
}

static uint32_t anonLabelID = 0;

Symbol *sym_AddAnonLabel() {
	if (anonLabelID == UINT32_MAX) {
		// LCOV_EXCL_START
		error("Only %" PRIu32 " anonymous labels can be created", anonLabelID);
		return nullptr;
		// LCOV_EXCL_STOP
	}

	InternedStr anon = sym_MakeAnonLabelName(0, true); // The direction is important!
	++anonLabelID;
	return addLabel(anon);
}

InternedStr sym_MakeAnonLabelName(uint32_t ofs, bool neg) {
	uint32_t id = 0;

	if (neg) {
		if (ofs > anonLabelID) {
			error(
			    "Reference to anonymous label %" PRIu32 " before, when only %" PRIu32
			    " ha%s been created so far",
			    ofs,
			    anonLabelID,
			    anonLabelID == 1 ? "s" : "ve"
			);
		} else {
			id = anonLabelID - ofs;
		}
	} else {
		// We're referencing symbols that haven't been created yet...
		if (--ofs > UINT32_MAX - anonLabelID) {
			// LCOV_EXCL_START
			error(
			    "Reference to anonymous label %" PRIu32 " after, when only %" PRIu32
			    " can still be created",
			    ofs + 1,
			    UINT32_MAX - anonLabelID
			);
		} else {
			// LCOV_EXCL_STOP
			id = anonLabelID + ofs;
		}
	}

	return intern("!"s + std::to_string(id));
}

void sym_Export(InternedStr symName) {
	if (symName.str().starts_with('!')) {
		// LCOV_EXCL_START
		// The parser does not accept anonymous labels for an `EXPORT` directive
		error("Cannot export anonymous label");
		return;
		// LCOV_EXCL_STOP
	}

	Symbol *sym = sym_FindScopedSymbol(symName);

	// If the symbol doesn't exist, create a ref that can be purged.
	// We allow exporting it, since that cannot result in mistakenly exporting a non-numeric symbol:
	// either it remains undefined, so it will be output as `SYMTYPE_IMPORT`, not `SYMTYPE_EXPORT`;
	// or it is later defined as a non-numeric type, which will cause an "already referenced" error,
	// preventing any output.
	if (!sym) {
		warning(WARNING_EXPORT_UNDEFINED, "Exporting an undefined symbol `%s`", symName.c_str());
		sym = sym_Ref(symName);
	}

	if (sym->isDefined() && !sym->isNumeric()) {
		error("Cannot export non-numeric symbol `%s`", symName.c_str());
		return;
	}

	sym->isExported = true;
}

Symbol *
    sym_AddMacro(InternedStr symName, int32_t defLineNo, ContentSpan const &span, bool isQuiet) {
	Symbol *sym = createNonrelocSymbol(symName, false);

	if (!sym) {
		return nullptr;
	}

	sym->type = SYM_MACRO;
	sym->data = span;
	sym->isQuiet = isQuiet;

	sym->src = fstk_GetFileStack();
	// The symbol is created at the line after the `ENDM`,
	// override this with the actual definition line
	sym->fileLine = defLineNo;

	return sym;
}

// Flag that a symbol is referenced in an RPN expression
// and create it if it doesn't exist yet
Symbol *sym_Ref(InternedStr symName) {
	Symbol *sym = sym_FindScopedSymbol(symName);

	if (!sym) {
		sym = &createSymbol(expandedSymName(symName));
		sym->type = SYM_REF;
	}

	return sym;
}

// Define the built-in symbols
void sym_Init(time_t now) {
	PCName = intern("@");
	PCSymbol = &createSymbol(PCName);
	PCSymbol->type = SYM_LABEL;
	PCSymbol->data = PCCallback;
	PCSymbol->isBuiltin = true;

	NARGSymbol = &createSymbol(intern("_NARG"));
	NARGSymbol->type = SYM_EQU;
	NARGSymbol->data = NARGCallback;
	NARGSymbol->isBuiltin = true;

	globalScopeName = intern(".");
	globalScopeSymbol = &createSymbol(globalScopeName);
	globalScopeSymbol->type = SYM_EQUS;
	globalScopeSymbol->data = globalScopeCallback;
	globalScopeSymbol->isBuiltin = true;

	localScopeName = intern("..");
	localScopeSymbol = &createSymbol(localScopeName);
	localScopeSymbol->type = SYM_EQUS;
	localScopeSymbol->data = localScopeCallback;
	localScopeSymbol->isBuiltin = true;

	SCOPESymbol = &createSymbol(intern("__SCOPE__"));
	SCOPESymbol->type = SYM_EQUS;
	SCOPESymbol->data = SCOPECallback;
	SCOPESymbol->isBuiltin = true;

	RSSymbol = sym_AddVar(intern("_RS"), 0);
	RSSymbol->isBuiltin = true;

	CYCLESSymbol = &createSymbol(intern("__CYCLES__"));
	CYCLESSymbol->type = SYM_VAR;
	CYCLESSymbol->data = CYCLESCallback;
	CYCLESSymbol->isBuiltin = true;

	sym_AddString(
	    intern("__RGBDS_VERSION__"), std::make_shared<std::string>(get_package_version_string())
	)
	    ->isBuiltin = true;
	sym_AddEqu(intern("__RGBDS_MAJOR__"), PACKAGE_VERSION_MAJOR)->isBuiltin = true;
	sym_AddEqu(intern("__RGBDS_MINOR__"), PACKAGE_VERSION_MINOR)->isBuiltin = true;
	sym_AddEqu(intern("__RGBDS_PATCH__"), PACKAGE_VERSION_PATCH)->isBuiltin = true;
#ifdef PACKAGE_VERSION_RC
	sym_AddEqu(intern("__RGBDS_RC__"), PACKAGE_VERSION_RC)->isBuiltin = true;
#endif

	// LCOV_EXCL_START
	if (now == static_cast<time_t>(-1)) {
		warnx("Failed to determine current time: %s", strerror(errno));
		// Fall back by pretending we are at the Epoch
		now = 0;
	}
	// LCOV_EXCL_STOP

	if (tm const *time_local = localtime(&now); time_local != nullptr) {
		strftime(savedTIME, sizeof(savedTIME), "\"%H:%M:%S\"", time_local);
		strftime(savedDATE, sizeof(savedDATE), "\"%d %B %Y\"", time_local);
		strftime(
		    savedTIMESTAMP_ISO8601_LOCAL,
		    sizeof(savedTIMESTAMP_ISO8601_LOCAL),
		    "\"%Y-%m-%dT%H:%M:%S%z\"",
		    time_local
		);
	}

	tm const *time_utc = gmtime(&now);
	if (time_utc != nullptr) {
		strftime(
		    savedTIMESTAMP_ISO8601_UTC,
		    sizeof(savedTIMESTAMP_ISO8601_UTC),
		    "\"%Y-%m-%dT%H:%M:%SZ\"",
		    time_utc
		);
	}

	Symbol *timeSymbol = &createSymbol(intern("__TIME__"));
	timeSymbol->type = SYM_EQUS;
	timeSymbol->data = []() {
		warning(WARNING_OBSOLETE, "`__TIME__` is deprecated; use `__ISO_8601_LOCAL__`");
		return std::make_shared<std::string>(savedTIME);
	};
	timeSymbol->isBuiltin = true;

	Symbol *dateSymbol = &createSymbol(intern("__DATE__"));
	dateSymbol->type = SYM_EQUS;
	dateSymbol->data = []() {
		warning(WARNING_OBSOLETE, "`__DATE__` is deprecated; use `__ISO_8601_LOCAL__`");
		return std::make_shared<std::string>(savedDATE);
	};
	dateSymbol->isBuiltin = true;

	sym_AddString(
	    intern("__ISO_8601_LOCAL__"), std::make_shared<std::string>(savedTIMESTAMP_ISO8601_LOCAL)
	)
	    ->isBuiltin = true;
	sym_AddString(
	    intern("__ISO_8601_UTC__"), std::make_shared<std::string>(savedTIMESTAMP_ISO8601_UTC)
	)
	    ->isBuiltin = true;

	sym_AddEqu(intern("__UTC_YEAR__"), time_utc ? time_utc->tm_year + 1900 : 0)->isBuiltin = true;
	sym_AddEqu(intern("__UTC_MONTH__"), time_utc ? time_utc->tm_mon + 1 : 0)->isBuiltin = true;
	sym_AddEqu(intern("__UTC_DAY__"), time_utc ? time_utc->tm_mday : 0)->isBuiltin = true;
	sym_AddEqu(intern("__UTC_HOUR__"), time_utc ? time_utc->tm_hour : 0)->isBuiltin = true;
	sym_AddEqu(intern("__UTC_MINUTE__"), time_utc ? time_utc->tm_min : 0)->isBuiltin = true;
	sym_AddEqu(intern("__UTC_SECOND__"), time_utc ? time_utc->tm_sec : 0)->isBuiltin = true;
}
