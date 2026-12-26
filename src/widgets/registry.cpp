#include "widgets/registry.hpp"
#include "widgets/clock_widget.hpp"
#include "widgets/sysstats_widget.hpp"
#include "widgets/media_widget.hpp"
#include "widgets/calendar_widget.hpp"

namespace dw {

void register_builtin_widgets(WidgetRegistry& registry) {
    registry.register_widget<ClockWidget>();
    registry.register_widget<SystemStatsWidget>();
    registry.register_widget<MediaWidget>();
    registry.register_widget<CalendarWidget>();
}

} // namespace dw
