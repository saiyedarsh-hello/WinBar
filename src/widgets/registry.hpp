#pragma once

#include "core/widget.hpp"

namespace dw {

// Single place to register built-in widgets.
// To add a new widget later, include its header in registry.cpp and add:
//   registry.register_widget<YourNewWidget>();
void register_builtin_widgets(WidgetRegistry& registry);

} // namespace dw
