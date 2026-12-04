// The natives that give the JavaScript parts of the engine (Intl, Temporal) ICU's locale data and time zone rules.
#pragma once
#include "js.h"

namespace tb::js {

JSObject* icuNatives(Vm& vm);
// The full case mapping of a language's rules ("" for Unicode Default Case Conversion: SpecialCasing.txt's mappings that
// change the length, the final sigma); false if ICU failed
bool icuChangeCase(const std::u16string& text, const char* language, bool upper, std::u16string& out);

}  // namespace tb::js
