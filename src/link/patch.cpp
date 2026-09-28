// SPDX-License-Identifier: MIT

#include "link/patch.hpp"

#include <deque>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <variant>
#include <vector>

#include "diagnostics.hpp"
#include "helpers.hpp" // assume
#include "linkdefs.hpp"
#include "opmath.hpp"
#include "verbosity.hpp"

#include "link/section.hpp"
#include "link/symbol.hpp"
#include "link/warning.hpp"

static std::deque<Assertion> assertions;

struct RPNStackEntry {
	int32_t value;
	bool errorFlag; // Whether the value is a placeholder inserted for error recovery
};

static std::deque<RPNStackEntry> rpnStack;

static void pushRPN(int32_t value, bool comesFromError) {
	rpnStack.push_front({.value = value, .errorFlag = comesFromError});
}

// This flag tracks whether the RPN op that is currently being evaluated
// has popped any values with the error flag set.
static bool isError = false;

#define diagnosticAt(expr, id, ...) \
	do { \
		bool errorDiag = warnings.getWarningBehavior(id) == WarningBehavior::ERROR; \
		if (!isError || !errorDiag) { \
			warningAt(expr, id, __VA_ARGS__); \
		} \
		if (errorDiag) { \
			isError = true; \
		} \
	} while (0)

#define rpnErrorAt(...) \
	do { \
		errorAt(__VA_ARGS__); \
		isError = true; \
	} while (0)

#define firstErrorAt(...) \
	do { \
		if (!isError) { \
			rpnErrorAt(__VA_ARGS__); \
		} \
	} while (0)

static int32_t popRPN(Expression const &expr) {
	if (rpnStack.empty()) {
		fatalAt(expr, "Internal error, RPN stack empty");
	}

	RPNStackEntry entry = rpnStack.front();

	rpnStack.pop_front();
	isError |= entry.errorFlag;
	return entry.value;
}

// RPN operators

static uint32_t getRPNByte(uint8_t const *&rpnBuffer, int32_t &size, Expression const &expr) {
	if (!size--) {
		fatalAt(expr, "Internal error, RPN expression overread");
	}

	return *rpnBuffer++;
}

static Symbol const *getSymbol(std::vector<Symbol> const &symbolList, uint32_t index) {
	assume(index != UINT32_MAX);       // PC needs to be handled specially, not here
	assume(index < symbolList.size()); // This needs to be checked before calling
	Symbol const &symbol = symbolList[index];

	// If the symbol is defined elsewhere...
	if (symbol.type == SYMTYPE_IMPORT) {
		return sym_GetSymbol(symbol.name);
	}

	return &symbol;
}

// Compute an Expression's value from its RPN string.
static int32_t computeRPNExpr(Expression const &expr, std::vector<Symbol> const &fileSymbols) {
	uint8_t const *rpnBuffer = expr.rpn.data();
	int32_t size = static_cast<int32_t>(expr.rpn.size());

	rpnStack.clear();

	while (size > 0) {
		RPNCommand command = static_cast<RPNCommand>(getRPNByte(rpnBuffer, size, expr));

		isError = false;

		// Be VERY careful with two `popRPN` in the same expression.
		// C++ does not guarantee order of evaluation of operands!
		// So, if there are two `popRPN` in the same expression, make
		// sure the operation is commutative.
		int32_t value;
		switch (command) {
		case RPN_ADD:
			value = op_add(popRPN(expr), popRPN(expr));
			break;
		case RPN_SUB:
			value = popRPN(expr);
			value = op_sub(popRPN(expr), value);
			break;
		case RPN_MUL:
			value = op_mul(popRPN(expr), popRPN(expr));
			break;
		case RPN_DIV:
			value = popRPN(expr);
			if (value == 0) {
				firstErrorAt(expr, "Division by 0");
				popRPN(expr);
				value = 0;
			} else if (int32_t lval = popRPN(expr); lval == INT32_MIN && value == -1) {
				diagnosticAt(
				    expr,
				    WARNING_DIV,
				    "Division of %" PRId32 " by -1 yields %" PRId32,
				    INT32_MIN,
				    INT32_MIN
				);
				value = INT32_MIN;
			} else {
				value = op_divide(lval, value);
			}
			break;
		case RPN_MOD:
			value = popRPN(expr);
			if (value == 0) {
				firstErrorAt(expr, "Modulo by 0");
				popRPN(expr);
				value = 0;
			} else if (int32_t lval = popRPN(expr); lval == INT32_MIN && value == -1) {
				diagnosticAt(expr, WARNING_DIV, "Modulo of %" PRId32 " by -1 yields 0", INT32_MIN);
				value = 0;
			} else {
				value = op_modulo(lval, value);
			}
			break;
		case RPN_NEG:
			value = op_neg(popRPN(expr));
			break;
		case RPN_EXP:
			value = popRPN(expr);
			if (value < 0) {
				firstErrorAt(expr, "Exponent by negative value %" PRId32, value);
				popRPN(expr);
				value = 0;
			} else {
				value = op_exponent(popRPN(expr), value);
			}
			break;

		case RPN_HIGH:
			value = op_high(popRPN(expr));
			break;
		case RPN_LOW:
			value = op_low(popRPN(expr));
			break;

		case RPN_BITWIDTH:
			value = op_bitwidth(popRPN(expr));
			break;
		case RPN_TZCOUNT:
			value = op_tzcount(popRPN(expr));
			break;
		case RPN_POPCOUNT:
			value = op_popcount(popRPN(expr));
			break;

		case RPN_OR:
			value = popRPN(expr) | popRPN(expr);
			break;
		case RPN_AND:
			value = popRPN(expr) & popRPN(expr);
			break;
		case RPN_XOR:
			value = popRPN(expr) ^ popRPN(expr);
			break;
		case RPN_NOT:
			value = ~popRPN(expr);
			break;

		case RPN_LOGAND:
			value = popRPN(expr);
			value = popRPN(expr) && value;
			break;
		case RPN_LOGOR:
			value = popRPN(expr);
			value = popRPN(expr) || value;
			break;
		case RPN_LOGNOT:
			value = !popRPN(expr);
			break;

		case RPN_LOGEQ:
			value = popRPN(expr) == popRPN(expr);
			break;
		case RPN_LOGNE:
			value = popRPN(expr) != popRPN(expr);
			break;
		case RPN_LOGGT:
			value = popRPN(expr);
			value = popRPN(expr) > value;
			break;
		case RPN_LOGLT:
			value = popRPN(expr);
			value = popRPN(expr) < value;
			break;
		case RPN_LOGGE:
			value = popRPN(expr);
			value = popRPN(expr) >= value;
			break;
		case RPN_LOGLE:
			value = popRPN(expr);
			value = popRPN(expr) <= value;
			break;

		case RPN_SHL:
			value = popRPN(expr);
			if (value < 0) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting left by negative amount %" PRId32, value
				);
			}
			if (value >= 32) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting left by large amount %" PRId32, value
				);
			}
			value = op_shift_left(popRPN(expr), value);
			break;
		case RPN_SHR: {
			value = popRPN(expr);
			int32_t lval = popRPN(expr);
			if (lval < 0) {
				diagnosticAt(expr, WARNING_SHIFT, "Shifting right negative value %" PRId32, lval);
			}
			if (value < 0) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting right by negative amount %" PRId32, value
				);
			}
			if (value >= 32) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting right by large amount %" PRId32, value
				);
			}
			value = op_shift_right(lval, value);
			break;
		}
		case RPN_USHR:
			value = popRPN(expr);
			if (value < 0) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting right by negative amount %" PRId32, value
				);
			}
			if (value >= 32) {
				diagnosticAt(
				    expr, WARNING_SHIFT_AMOUNT, "Shifting right by large amount %" PRId32, value
				);
			}
			value = op_shift_right_unsigned(popRPN(expr), value);
			break;

		case RPN_BANK_SYM: {
			uint32_t symID = 0;
			for (uint8_t shift = 0; shift < sizeof(symID) * CHAR_BIT; shift += CHAR_BIT) {
				symID |= getRPNByte(rpnBuffer, size, expr) << shift;
			}

			if (symID >= fileSymbols.size()) {
				fatalAt(expr, "Requested `BANK()` of invalid symbol ID #%" PRIu32, symID);
			} else if (Symbol const *symbol = getSymbol(fileSymbols, symID); !symbol) {
				rpnErrorAt(
				    expr,
				    "Requested `BANK()` of undefined symbol `%s`",
				    fileSymbols[symID].name.c_str()
				);
				value = 1;
			} else if (std::holds_alternative<Label>(symbol->data)) {
				if (Label const &label = std::get<Label>(symbol->data); !label.section) {
					rpnErrorAt(
					    expr,
					    "Requested `BANK()` of label `%s` outside of a section",
					    fileSymbols[symID].name.c_str()
					);
					value = 0;
				} else {
					value = label.section->bank;
				}
			} else {
				rpnErrorAt(
				    expr,
				    "Requested `BANK()` of non-label symbol `%s`",
				    fileSymbols[symID].name.c_str()
				);
				value = 1;
			}
			break;
		}

		case RPN_BANK_SECT: {
			// `rpnBuffer` is not guaranteed to be '\0'-terminated. If it is not,
			// `getRPNByte` will have a fatal internal error.
			char const *name = reinterpret_cast<char const *>(rpnBuffer);
			while (getRPNByte(rpnBuffer, size, expr)) {}

			if (Section const *sect = sect_GetSection(name); !sect) {
				rpnErrorAt(expr, "Requested `BANK()` of undefined section \"%s\"", name);
				value = 1;
			} else {
				value = sect->bank;
			}
			break;
		}

		case RPN_BANK_SELF:
			if (!expr.pcSection) {
				rpnErrorAt(expr, "PC has no bank outside of a section");
				value = 1;
			} else {
				value = expr.pcSection->bank;
			}
			break;

		case RPN_SIZEOF_SECT: {
			// This has assumptions commented in the `RPN_BANK_SECT` case above.
			char const *name = reinterpret_cast<char const *>(rpnBuffer);
			while (getRPNByte(rpnBuffer, size, expr)) {}

			if (Section const *sect = sect_GetSection(name); !sect) {
				rpnErrorAt(expr, "Requested `SIZEOF()` of undefined section \"%s\"", name);
				value = 1;
			} else {
				value = sect->size;
			}
			break;
		}

		case RPN_STARTOF_SECT: {
			// This has assumptions commented in the `RPN_BANK_SECT` case above.
			char const *name = reinterpret_cast<char const *>(rpnBuffer);
			while (getRPNByte(rpnBuffer, size, expr)) {}

			if (Section const *sect = sect_GetSection(name); !sect) {
				rpnErrorAt(expr, "Requested `STARTOF()` of undefined section \"%s\"", name);
				value = 1;
			} else {
				assume(sect->offset == 0);
				value = sect->org;
			}
			break;
		}

		case RPN_SIZEOF_SECTTYPE:
			value = getRPNByte(rpnBuffer, size, expr);
			if (value < 0 || value >= SECTTYPE_INVALID) {
				rpnErrorAt(expr, "Requested `SIZEOF()` of an invalid section type");
				value = 0;
			} else {
				value = sectionTypeInfo[value].size;
			}
			break;

		case RPN_STARTOF_SECTTYPE:
			value = getRPNByte(rpnBuffer, size, expr);
			if (value < 0 || value >= SECTTYPE_INVALID) {
				rpnErrorAt(expr, "Requested `STARTOF()` of an invalid section type");
				value = 0;
			} else {
				value = sectionTypeInfo[value].startAddr;
			}
			break;

		case RPN_HRAM:
			value = popRPN(expr);
			if (value < 0xFF00 || value > 0xFFFF) {
				firstErrorAt(
				    expr,
				    "Address $%" PRIx32 " for `LDH` is not in HRAM range; use `LD` instead",
				    value
				);
				value = 0;
			}
			value &= 0xFF;
			break;

		case RPN_RST:
			value = popRPN(expr);
			// Acceptable values are 0x00, 0x08, 0x10, ..., 0x38
			if (value & ~0x38) {
				firstErrorAt(
				    expr, "Value $%" PRIx32 " is not a `RST` vector; use `CALL` instead", value
				);
				value = 0;
			}
			value |= 0xC7;
			break;

		case RPN_BIT_INDEX: {
			value = popRPN(expr);
			int32_t mask = getRPNByte(rpnBuffer, size, expr);
			// Acceptable values are 0 to 7
			if (value & ~0x07) {
				firstErrorAt(expr, "Value $%" PRIx32 " is not a bit index", value);
				value = 0;
			}
			value = mask | (value << 3);
			break;
		}

		case RPN_CONST:
			value = 0;
			for (uint8_t shift = 0; shift < sizeof(value) * CHAR_BIT; shift += CHAR_BIT) {
				value |= getRPNByte(rpnBuffer, size, expr) << shift;
			}
			break;

		case RPN_SYM: {
			uint32_t symID = 0;
			for (uint8_t shift = 0; shift < sizeof(symID) * CHAR_BIT; shift += CHAR_BIT) {
				symID |= getRPNByte(rpnBuffer, size, expr) << shift;
			}

			if (symID == UINT32_MAX) { // PC
				if (expr.pcSection) {
					value = expr.pcOffset + expr.pcSection->org;
				} else {
					rpnErrorAt(expr, "PC has no value outside of a section");
					value = 0;
				}
			} else if (symID >= fileSymbols.size()) {
				fatalAt(expr, "Invalid symbol ID #%" PRIu32, symID);
			} else if (Symbol const *symbol = getSymbol(fileSymbols, symID); !symbol) {
				rpnErrorAt(expr, "Undefined symbol `%s`", fileSymbols[symID].name.c_str());
				sym_TraceLocalAliasedSymbols(fileSymbols[symID].name);
				value = 0;
			} else if (std::holds_alternative<Label>(symbol->data)) {
				if (Label const &label = std::get<Label>(symbol->data); !label.section) {
					rpnErrorAt(
					    expr,
					    "Requested value of label `%s` outside of a section",
					    fileSymbols[symID].name.c_str()
					);
					value = 0;
				} else {
					value = static_cast<int32_t>(
					    label.section->org + static_cast<uint32_t>(label.offset)
					);
				}
			} else {
				value = std::get<int32_t>(symbol->data);
			}
			break;
		}

			// LCOV_EXCL_START
		default:
			fatalAt(expr, "Invalid RPN command $%02x", static_cast<uint32_t>(command));
			// LCOV_EXCL_STOP
		}

		pushRPN(value, isError);
	}

	if (rpnStack.size() > 1) {
		rpnErrorAt(expr, "RPN stack has %zu entries on exit, not 1", rpnStack.size());
	}

	isError = false;
	return popRPN(expr);
}

Assertion &patch_AddAssertion() {
	return assertions.emplace_front();
}

void patch_FixAssertionOffsets(Section const &section) {
	if (section.offset == 0) {
		return;
	}
	assume(section.modifier == SECTION_FRAGMENT);
	// Add the fragment's offset to the assertions within that SECTION FRAGMENT "piece"
	// (`section.offset` is computed by `sect_AddSection`)
	for (Assertion &assert : assertions) {
		if (assert.rpn.pcSection == &section) {
			assert.rpn.pcOffset += section.offset;
		}
	}
}

void patch_CheckAssertions() {
	verbosePrint(VERB_NOTICE, "Checking assertions...\n");

	for (Assertion &assert : assertions) {
		if (int32_t value = computeRPNExpr(assert.rpn, *assert.fileSymbols); !isError && !value) {
			switch (assert.type) {
			case ASSERT_FATAL:
				fatalAt(
				    assert.rpn,
				    "%s",
				    !assert.message.empty() ? assert.message.c_str() : "assert failure"
				);
			case ASSERT_ERROR:
				rpnErrorAt(
				    assert.rpn,
				    "%s",
				    !assert.message.empty() ? assert.message.c_str() : "assert failure"
				);
				break;
			case ASSERT_WARN:
				warningAt(
				    assert.rpn,
				    WARNING_ASSERT,
				    "%s",
				    !assert.message.empty() ? assert.message.c_str() : "assert failure"
				);
				break;
			}
		} else if (isError && assert.type == ASSERT_FATAL) {
			fatalAt(
			    assert.rpn,
			    "Failed to evaluate assertion%s%s",
			    !assert.message.empty() ? ": " : "",
			    assert.message.c_str()
			);
		}
	}
}

static void checkPatchSize(Expression const &expr, int32_t v, uint8_t n) {
	assume(n != 0);                         // That doesn't make sense
	assume(n < CHAR_BIT * sizeof(int) - 1); // Otherwise `1 << n` is UB

	if (v < -(1 << n) || v >= 1 << n) {
		diagnosticAt(
		    expr,
		    WARNING_TRUNCATION_1,
		    "Value $%" PRIx32 "%s is not %u-bit",
		    v,
		    v < 0 ? " (may be negative?)" : "",
		    n
		);
	} else if (v < -(1 << (n - 1))) {
		diagnosticAt(
		    expr,
		    WARNING_TRUNCATION_2,
		    "Value $%" PRIx32 "%s is not %u-bit",
		    v,
		    v < 0 ? " (may be negative?)" : "",
		    n
		);
	}
}

static void checkSignedPatchSize(Expression const &expr, int32_t v, uint8_t n) {
	assume(n != 0);                         // That doesn't make sense
	assume(n < CHAR_BIT * sizeof(int) - 1); // Otherwise `1 << n` is UB

	if (v < -(1 << (n - 1)) || v >= 1 << (n - 1)) {
		if (v < 0) {
			diagnosticAt(
			    expr, WARNING_TRUNCATION_1, "Value -$%" PRIx32 " is not signed %u-bit", -v, n
			);
		} else {
			diagnosticAt(
			    expr, WARNING_TRUNCATION_1, "Value $%" PRIx32 " is not signed %u-bit", v, n
			);
		}
	}
}

// Applies all of a section's patches to a data section
static void applyFilePatches(Section &section, Section &dataSection) {
	verbosePrint(VERB_INFO, "Patching section \"%s\"...\n", section.name.c_str());
	for (Patch &patch : section.patches) {
		int32_t value = computeRPNExpr(patch.rpn, *section.fileSymbols);
		uint32_t offset = patch.offset + section.offset;
		uint8_t typeSize = patch.typeSize();
		if (dataSection.data.size() < offset + typeSize) {
			rpnErrorAt(
			    patch.rpn,
			    "Patch would write %zu bytes past the end of section \"%s\" (%zu bytes long)",
			    offset + typeSize - dataSection.data.size(),
			    dataSection.name.c_str(),
			    dataSection.data.size()
			);
		} else if (patch.type == PATCHTYPE_JR) {
			if (!patch.rpn.pcSection) {
				rpnErrorAt(patch.rpn, "PC has no value outside of a section");
				dataSection.data[offset] = 0;
			} else {
				// A `jr` is *encoded* in ROM as a 1-byte (8-bit) offset, so here `typeSize == 1`,
				// but the object's *value* size is a 16-bit absolute address, so we pass 16 here.
				checkPatchSize(patch.rpn, value, 16);
				// Offset is relative to the byte *after* the operand
				// PC as operand to `jr` is lower than reference PC by 2
				uint16_t address = patch.rpn.pcSection->org + patch.rpn.pcOffset + 2;
				// The 16-bit truncation of `value - address` is intentional, since
				// a low ROM0 address may `jr` backwards to a high HRAM one.
				int16_t jumpOffset = static_cast<int16_t>(static_cast<uint32_t>(value) - address);

				if (jumpOffset < -128 || jumpOffset > 127) {
					firstErrorAt(
					    patch.rpn,
					    "`JR` target must be between -128 and 127 bytes away, not %" PRId16
					    "; use `JP` instead",
					    jumpOffset
					);
				}
				dataSection.data[offset] = jumpOffset & 0xFF;
			}
		} else {
			// Patch a certain number of bytes
			if (patch.type == PATCHTYPE_SIGNED_BYTE) {
				checkSignedPatchSize(patch.rpn, value, typeSize * CHAR_BIT);
			} else if (typeSize < sizeof(int)) {
				checkPatchSize(patch.rpn, value, typeSize * CHAR_BIT);
			}
			for (uint8_t i = 0; i < typeSize; ++i) {
				dataSection.data[offset + i] = value & 0xFF;
				value >>= CHAR_BIT;
			}
		}
	}
}

// Applies all of a section's patches, iterating over "pieces" of unionized sections
static void applyPatches(Section &section) {
	if (!sectTypeHasData(section.type)) {
		return;
	}

	for (Section &piece : section.pieces()) {
		applyFilePatches(piece, section);
	}
}

void patch_ApplyPatches() {
	sect_ForEach(applyPatches);
}
